// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J SM8550 modem/IPA board kernel glue.  Started only with boot argument
// sheng-cellular=1 (default off): the existing iPadOS path is untouched when
// the argument is absent.  This file owns the kernel mechanisms behind
// Nx729jCellularOps and Nx729jIpaModemOps: MMIO mappings, DMA allocation,
// cache maintenance, the SCM/PAS call wrapper, firmware reads through
// AdspFirmware.c, the ipa_fws PAS 0x0f loader and the shared IPCC/RSC interrupt
// hook.  Hardware behavior is UNQUALIFIED until a real modem boot is performed;
// PAS IDs 4/0x26 and firmware names modem/modem_dtb come from Linux SM8550
// qcom,sm8550-mpss-pas match data (the vendor kalama-modem-pas DTS node has no
// qcom,pas-id) and can still be overridden with sheng-cellular-mpss-pas/dtb-pas.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/thread.h>
#include <mach/kmod.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSData.h>
#include <sys/errno.h>
#include <pexpert/pexpert.h>

extern "C" kmod_info_t g_kernel_kmod_info;

extern "C" {
#include "Nx729jCellular.h"
#include "Nx729jCellularKernel.h"
#include "Nx729jIpaModem.h"
#include "Nx729jIpaFirmware.h"
#include "QcomScm.h"
#include "Nx729jIpaPower.h"
#include "Nx729jRmtfs.h"
#include "Nx729jIpaData.h"
#include "QcomTftpQrtr.h"
int sheng_fw_open(const char *path, void **handle, uint64_t *size);
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void sheng_fw_close(void *handle);
int sheng_fw_read_file(const char *name, uint8_t **out, uint32_t *length);
void sheng_fw_free_file(uint8_t *data);
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks) __attribute__((weak_import));
int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst) __attribute__((weak_import));
void nx729j_qcom_baseband_static_init(void) __asm__("__GLOBAL__sub_I_coachz_baseband.cpp") __attribute__((weak_import));
void coachz_pdp_ims_state(unsigned slot, unsigned families, const uint8_t *ipv4, const uint8_t *ipv6,
                          const uint8_t *gateway4, const uint8_t *mask4, uint8_t prefix6, unsigned mtu);
}

#include "Nx729jImsDcm.h"
#include "ShengScm.h"
extern "C" void boot_log_checkpoint(const char *) __attribute__((weak_import));
static char gCellStage[96] = "boot";
static volatile uint32_t gCellStageSeq;
static volatile uint32_t gCellMonitorPings;
static inline void cellCk(const char *stage)
{
    if (stage) {
        size_t i = 0;
        for (; i + 1 < sizeof gCellStage && stage[i]; ++i) gCellStage[i] = stage[i];
        gCellStage[i] = 0;
        __atomic_fetch_add(&gCellStageSeq, 1u, __ATOMIC_RELEASE);
    }
    if (&boot_log_checkpoint) boot_log_checkpoint(stage);
}
#include "SmmuBypass.h"
#include "AppsSmmuLock.h"

namespace {

constexpr unsigned kDmaSlots = 12;
constexpr uint32_t kCellIpaWindows = NxIpaWindowCount;

struct DmaSlot {
    IOBufferMemoryDescriptor *descriptor;
    uint8_t *base;
    uint8_t *virt;
    uint64_t phys;
    uint32_t size;
    bool used;
};

struct KernelContext {
    IOMemoryMap *cellMap[NxCellWindowCount];
    volatile uint8_t *cellWindow[NxCellWindowCount];
    IOMemoryMap *ipaMap[NxIpaWindowCount];
    IOMemoryMap *ipaFwMap;
    DmaSlot dma[kDmaSlots];
    IOLock *dmaLock;
};

KernelContext gCtx;
/* Fixed DRAM window below 4 GiB for modem PAS metadata (Fuxi low-metadata window, SM8550 kalama):
 * sits in the unused gap after the xbl ramdump / cpusys_vm regions and before xbl_dt_log. XNU's
 * allocator runs above 4 GiB and ignores 32-bit physical masks on arm64; the modem's secure world
 * refuses PAS INIT_IMAGE metadata above 4 GiB (0xFFCFFFBB). DTB slot: 0x0000/0x1000, modem image:
 * 0x1000/0x2000. IPA firmware metadata stays on the normal DMA path (it authenticated at high DRAM). */
constexpr uint64_t kCellLowMetaBase = 0x9cc00000ull;   /* cdsp_region tail: 0x9c900000..0x9e900000; rmtfs uses 0x9c900000..0x9cb80000 */
constexpr uint64_t kCellCdspRegionBase = 0x9c900000ull;
constexpr uint64_t kCellCdspRegionSize = 0x02000000ull;
constexpr uint32_t kCellLowMetaSpan = 0x4000u;         /* two 8 KiB page-aligned slots */
struct CellLowMetaSlot { uint64_t offset; uint32_t span; bool used; };
CellLowMetaSlot gCellLowMeta[2] = {{0x0000u, 0x2000u, false}, {0x2000u, 0x2000u, false}};
IOMemoryMap *gCellLowMetaMap;
volatile uint8_t *gCellLowMetaVA;
/* Fixed low DRAM fallback for IPA/GI DMA when XNU's allocator returns an address outside the requested mask
 * (arm64 ignores 32-bit masks); sits in the unused tail of the same CDSP carveout after rmtfs and metadata. */
constexpr uint64_t kCellLowDmaBase = 0x9cd00000ull;
constexpr uint32_t kCellLowDmaSpan = 0x800000u;        /* 8 MiB low DMA pool */
constexpr uint32_t kCellLowDmaPage = 0x1000u;
constexpr uint32_t kCellLowDmaPages = kCellLowDmaSpan / kCellLowDmaPage;
IOMemoryMap *gCellLowDmaMap;
volatile uint8_t *gCellLowDmaVA;
uint8_t gCellLowDmaUsed[kCellLowDmaPages];
uint32_t gCellDmaMaskRejects, gCellLowDmaAllocs;
int64_t gCellDsmAssignResult;
int64_t gCellRmtfsAssignResult;

Nx729jCellular gCell;
Nx729jIpaModem gIpa;
Nx729jIpaFirmware gIpaFw;
Nx729jIpaPower gIpaPower;
Nx729jRmtfs gRmtfs;
Nx729jIpaData gIpaData;
Nx729jIpaRx gIpaDataRx;
Nx729jImsDcm gImsDcm;
QcomTftpServer gModemTftp;
bool gModemTftpInit, gModemLocatorAdded;
bool gModemTftpServers[6];
uint32_t gModemTftpServices, gModemLocatorRequests, gModemLocatorAnswers;
bool gImsDcmEnabled, gImsDcmRegistered;
void (*gModemDataReceiver)(uint32_t, const uint8_t *, uint32_t, uint32_t);
uint8_t *gRmtfsPartData[NX729J_RMTFS_MAX_PARTITIONS];
uint32_t gRmtfsPartBytes[NX729J_RMTFS_MAX_PARTITIONS];
IOBufferMemoryDescriptor *gRmtfsSharedDesc;
uint8_t *gRmtfsShared;
uint64_t gRmtfsSharedPhys;
uint32_t gRmtfsSharedBytes = 0x280000u;   /* vendor qcom,rmtfs_sharedmem size 0x280000 */
bool gIpaFwLoaded, gIpaConfigured, gRmtfsReady, gRmtfsServiceAdded;
bool gIpaDataReady;
volatile uint32_t gPending;
void *gMpssHandle;
void *gDtbHandle;
void *gIpaFwHandle;
uint64_t gMpssSize, gDtbSize, gIpaFwSize;
uint8_t *gCmdDb;

uint64_t nowMs(void)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ull;
}

void wakeCellular(void)
{
    __atomic_fetch_or(&gPending, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gPending);
}

uint32_t waitCellular(uint32_t ms)
{
    uint32_t bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) return bits;
    assert_wait_timeout((event_t)&gPending, THREAD_UNINT, ms, kMillisecondScale);
    bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        return bits;
    }
    thread_block(THREAD_CONTINUE_NULL);
    return __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
}

void cleanToPoc(const void *start, size_t length)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1);
         a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

void kernelDelayUs(uint32_t microseconds)
{
    if (microseconds >= 1000u) {
        IOSleep(microseconds / 1000u);
        microseconds %= 1000u;
    }
    if (microseconds) IODelay(microseconds);
}

/* ---- DMA allocations (physically contiguous, optionally aligned, tracked for free) ---- */
static bool dmaPhysFitsMask(uint64_t phys, uint64_t bytes, uint64_t mask)
{
    if (!bytes || phys > mask || (phys & ~mask) != 0) return false;
    if (phys > UINT64_MAX - (bytes - 1)) return false;
    const uint64_t last = phys + bytes - 1;
    const uint64_t maxLast = (mask & 0xfffull) == 0 ? (mask | 0xfffull) : mask;
    return last <= maxLast;
}

static uint8_t *cellLowDmaAlloc(uint32_t size, uint32_t alignment, uint64_t *physical, bool *newMapping)
{
    *newMapping = false;
    if (!size || !physical || size > kCellLowDmaSpan) return nullptr;
    if (!gCellLowDmaVA) {
        IODeviceMemory *memory = IODeviceMemory::withRange(kCellLowDmaBase, kCellLowDmaSpan);
        IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapCopybackCache) : nullptr;
        if (memory) memory->release();
        uint8_t *va = map ? reinterpret_cast<uint8_t *>(map->getVirtualAddress()) : nullptr;
        if (!map || !va) {
            if (map) map->release();
            printf("[cellular] low DMA pool 0x%llx/%u map failed\n",
                   (unsigned long long)kCellLowDmaBase, kCellLowDmaSpan);
            return nullptr;
        }
        gCellLowDmaMap = map;
        gCellLowDmaVA = va;
        *newMapping = true;
    }
    const uint32_t pages = (size + kCellLowDmaPage - 1u) / kCellLowDmaPage;
    const uint32_t step = alignment > kCellLowDmaPage ? alignment / kCellLowDmaPage : 1u;
    for (uint32_t start = 0; start + pages <= kCellLowDmaPages; start += step) {
        bool free = true;
        for (uint32_t j = 0; j < pages; ++j)
            if (gCellLowDmaUsed[start + j]) { free = false; break; }
        if (!free) continue;
        for (uint32_t j = 0; j < pages; ++j) gCellLowDmaUsed[start + j] = 1;
        uint8_t *va = const_cast<uint8_t *>(gCellLowDmaVA) + (size_t)start * kCellLowDmaPage;
        memset(va, 0, size);
        *physical = kCellLowDmaBase + (uint64_t)start * kCellLowDmaPage;
        gCellLowDmaAllocs++;
        return va;
    }
    return nullptr;
}

static void cellLowDmaRelease(uint64_t physical, uint32_t size)
{
    if (!gCellLowDmaVA || physical < kCellLowDmaBase || physical >= kCellLowDmaBase + kCellLowDmaSpan) return;
    const uint32_t start = (uint32_t)((physical - kCellLowDmaBase) / kCellLowDmaPage);
    const uint32_t pages = (size + kCellLowDmaPage - 1u) / kCellLowDmaPage;
    for (uint32_t j = 0; j < pages && start + j < kCellLowDmaPages; ++j) gCellLowDmaUsed[start + j] = 0;
}

static bool dmaTrack(IOBufferMemoryDescriptor *descriptor, uint8_t *base, uint8_t *virt, uint64_t phys, uint32_t size)
{
    bool inserted = false;
    if (gCtx.dmaLock) IOLockLock(gCtx.dmaLock);
    for (unsigned i = 0; i < kDmaSlots; ++i) {
        if (gCtx.dma[i].used) continue;
        gCtx.dma[i].descriptor = descriptor;
        gCtx.dma[i].base = base;
        gCtx.dma[i].virt = virt;
        gCtx.dma[i].phys = phys;
        gCtx.dma[i].size = size;
        gCtx.dma[i].used = true;
        inserted = true;
        break;
    }
    if (gCtx.dmaLock) IOLockUnlock(gCtx.dmaLock);
    return inserted;
}

int kernDmaAllocMasked(uint32_t size, uint32_t alignment, uint64_t physMask, uint64_t *physical, uint8_t **virtualAddress)
{
    if (!size || !physical || !virtualAddress) return -1;
    if (alignment < 0x1000u) alignment = 0x1000u;
    if (alignment & (alignment - 1u)) return -1;
    if (alignment > 0x10000u) alignment = 0x10000u;
    if (size > UINT32_MAX - alignment) return -1;
    const uint32_t request = size + alignment;
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        IOBufferMemoryDescriptor *mem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
            request, physMask);
        if (!mem || mem->prepare() != kIOReturnSuccess) {
            if (mem) mem->release();
            break;
        }
        uint8_t *base = static_cast<uint8_t *>(mem->getBytesNoCopy());
        const uint64_t physBase = mem->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
        if (!base || !physBase) {
            mem->complete(kIODirectionInOut);
            mem->release();
            break;
        }
        const uint64_t offset = (alignment - (physBase & (alignment - 1u))) & (alignment - 1u);
        uint8_t *aligned = base + offset;
        const uint64_t alignedPhys = physBase + offset;
        if (!dmaPhysFitsMask(alignedPhys, size, physMask)) {
            gCellDmaMaskRejects++;
            mem->complete(kIODirectionInOut);
            mem->release();
            continue;
        }
        if (!dmaTrack(mem, base, aligned, alignedPhys, size)) {
            mem->complete(kIODirectionInOut);
            mem->release();
            return -1;
        }
        memset(aligned, 0, size);
        *physical = alignedPhys;
        *virtualAddress = aligned;
        return 0;
    }
    /* XNU's general allocator sits above 4 GiB on this board and ignores low masks. Fall back to the fixed
     * low DRAM pool only when its whole range satisfies the requested mask. */
    if (dmaPhysFitsMask(kCellLowDmaBase, kCellLowDmaSpan, physMask)) {
        bool mapped = false;
        uint64_t phys = 0;
        uint8_t *va = cellLowDmaAlloc(size, alignment, &phys, &mapped);
        if (va) {
            if (!dmaTrack(nullptr, va, va, phys, size)) {
                cellLowDmaRelease(phys, size);
                return -1;
            }
            *physical = phys;
            *virtualAddress = va;
            return 0;
        }
    }
    if (gCellDmaMaskRejects)
        printf("[cellular] DMA alloc %u mask 0x%llx failed after %u mask rejects (low pool unavailable)\n",
               size, (unsigned long long)physMask, gCellDmaMaskRejects);
    return -1;
}

void kernDmaFree(uint64_t physical, uint8_t *virtualAddress, uint32_t size)
{
    (void)size;
    if (!virtualAddress && !physical) return;
    IOBufferMemoryDescriptor *descriptor = nullptr;
    bool fallback = false;
    uint64_t fallbackPhys = 0;
    uint32_t fallbackSize = 0;
    if (gCtx.dmaLock) IOLockLock(gCtx.dmaLock);
    for (unsigned i = 0; i < kDmaSlots; ++i) {
        DmaSlot &slot = gCtx.dma[i];
        if (!slot.used) continue;
        if ((physical && slot.phys == physical) || (virtualAddress && slot.virt == virtualAddress)) {
            descriptor = slot.descriptor;
            fallback = slot.descriptor == nullptr;
            fallbackPhys = slot.phys;
            fallbackSize = slot.size;
            slot = {};
            break;
        }
    }
    if (gCtx.dmaLock) IOLockUnlock(gCtx.dmaLock);
    if (descriptor) {
        descriptor->complete(kIODirectionInOut);
        descriptor->release();
    } else if (fallback) {
        cellLowDmaRelease(fallbackPhys, fallbackSize);
    }
}

/* ---- cellular ops (Nx729jCellularOps) ---- */
int cellMapWindow(void *, unsigned window, uint64_t base, uint64_t size, int cache, volatile uint8_t **mapped)
{
    if (window >= NxCellWindowCount || !mapped) return -1;
    if (gCtx.cellMap[window]) return -1;
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    const IOOptionBits option = cache == NX_CELL_MAP_COPYBACK ? kIOMapCopybackCache : kIOMapInhibitCache;
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | option) : nullptr;
    if (memory) memory->release();
    if (!map) return -1;
    gCtx.cellMap[window] = map;
    gCtx.cellWindow[window] = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    *mapped = gCtx.cellWindow[window];
    return *mapped ? 0 : -1;
}

void cellUnmapWindow(void *, unsigned window)
{
    if (window >= NxCellWindowCount) return;
    if (gCtx.cellMap[window]) {
        gCtx.cellMap[window]->release();
        gCtx.cellMap[window] = nullptr;
    }
    gCtx.cellWindow[window] = nullptr;
}

uint32_t registerRead32(unsigned, const volatile uint8_t *base, uint64_t offset)
{
    __asm__ volatile("dmb sy" ::: "memory");
    return *reinterpret_cast<const volatile uint32_t *>(base + offset);
}

void registerWrite32(unsigned, volatile uint8_t *base, uint64_t offset, uint32_t value)
{
    *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t cellRead32(void *, unsigned window, const volatile uint8_t *base, uint64_t offset)
{
    (void)window;
    if (!base) return 0;
    return registerRead32(window, base, offset);
}

void cellWrite32(void *, unsigned window, volatile uint8_t *base, uint64_t offset, uint32_t value)
{
    if (!base) return;
    registerWrite32(window, base, offset, value);
}

int regionWindowAndSize(unsigned region, unsigned *window, uint64_t *regionSize)
{
    if (region == NxCellRegionDtb) {
        *window = NxCellWindowDtb;
        *regionSize = NX729J_CELLULAR_MPSS_DTB_SIZE;
        return 0;
    }
    if (region == NxCellRegionMpss) {
        *window = NxCellWindowMpss;
        *regionSize = NX729J_CELLULAR_MPSS_SIZE;
        return 0;
    }
    return -1;
}

int cellMemoryWrite(void *, unsigned region, uint64_t offset, const void *source, uint32_t length)
{
    unsigned window = 0;
    uint64_t regionSize = 0;
    if (!source || regionWindowAndSize(region, &window, &regionSize)) return -1;
    if (offset > regionSize || length > regionSize - offset) return -1;
    volatile uint8_t *base = gCtx.cellWindow[window];
    if (!base) return -1;
    memcpy(const_cast<uint8_t *>(base + offset), source, length);
    return 0;
}

int cellMemoryZero(void *, unsigned region, uint64_t offset, uint32_t length)
{
    unsigned window = 0;
    uint64_t regionSize = 0;
    if (regionWindowAndSize(region, &window, &regionSize)) return -1;
    if (offset > regionSize || length > regionSize - offset) return -1;
    volatile uint8_t *base = gCtx.cellWindow[window];
    if (!base) return -1;
    memset(const_cast<uint8_t *>(base + offset), 0, length);
    return 0;
}

void cellMemoryClean(void *, unsigned region, uint64_t offset, uint32_t length)
{
    unsigned window = 0;
    uint64_t regionSize = 0;
    if (regionWindowAndSize(region, &window, &regionSize)) return;
    if (offset > regionSize || length > regionSize - offset) return;
    volatile uint8_t *base = gCtx.cellWindow[window];
    if (!base || !length) return;
    cleanToPoc(const_cast<const uint8_t *>(base + offset), length);
}

static bool cellLowMetaOverlaps(uint64_t base, uint64_t size, uint64_t other, uint64_t otherSize)
{
    return base < other + otherSize && other < base + size;
}

bool cellMapLowMeta(void)
{
    if (gCellLowMetaVA) return true;
    /* The window must stay inside the reserved CDSP carveout (not managed DRAM) and clear of every other
     * firmware/modem window this adapter reaches. Raising the check to a hard failure keeps a wrong address
     * from being handed to the secure world or colliding with a live carveout. */
    static const struct { const char *name; uint64_t base, size; } regions[] = {
        {"mpss", NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE},
        {"mpss-dtb", NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE},
        {"ipa-fw", NX729J_CELLULAR_IPA_FW_BASE, NX729J_CELLULAR_IPA_FW_SIZE},
        {"mpss-dsm", NX729J_CELLULAR_MPSS_DSM_BASE, NX729J_CELLULAR_MPSS_DSM_SIZE},
        {"smem", NX729J_CELLULAR_SMEM_BASE, NX729J_CELLULAR_SMEM_SIZE},
        {"cmd-db", NX729J_CELLULAR_CMD_DB_BASE, NX729J_CELLULAR_CMD_DB_SIZE},
        {"rmtfs", 0x9c900000ull, 0x280000u},
    };
    if (kCellLowMetaBase < kCellCdspRegionBase ||
        kCellLowMetaBase + kCellLowMetaSpan > kCellCdspRegionBase + kCellCdspRegionSize) {
        printf("[cellular] low metadata window 0x%llx/0x%x outside the reserved cdsp carveout\n",
               (unsigned long long)kCellLowMetaBase, kCellLowMetaSpan);
        return false;
    }
    for (unsigned i = 0; i < sizeof regions / sizeof regions[0]; ++i) {
        if (cellLowMetaOverlaps(kCellLowMetaBase, kCellLowMetaSpan, regions[i].base, regions[i].size)) {
            printf("[cellular] low metadata window 0x%llx/0x%x overlaps %s 0x%llx/0x%llx\n",
                   (unsigned long long)kCellLowMetaBase, kCellLowMetaSpan, regions[i].name,
                   (unsigned long long)regions[i].base, (unsigned long long)regions[i].size);
            return false;
        }
    }
    IODeviceMemory *memory = IODeviceMemory::withRange(kCellLowMetaBase, kCellLowMetaSpan);
    /* Normal copyback mapping: metadata is built from the MDT and cleaned to PoC before PAS INIT_IMAGE.
     * Write-combine/Device mappings fault on XNU's bulk memset/memcpy (unaligned data abort). */
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapCopybackCache) : nullptr;
    if (memory) memory->release();
    uint8_t *va = map ? reinterpret_cast<uint8_t *>(map->getVirtualAddress()) : nullptr;
    if (!map || !va) {
        if (map) map->release();
        printf("[cellular] low metadata window 0x%llx/0x%x map failed\n",
               (unsigned long long)kCellLowMetaBase, kCellLowMetaSpan);
        return false;
    }
    gCellLowMetaMap = map;
    gCellLowMetaVA = va;
    memset(va, 0, kCellLowMetaSpan);
    cleanToPoc(va, kCellLowMetaSpan);
    __asm__ volatile("dsb sy" ::: "memory");
    return true;
}

int cellDmaAlloc(void *, uint32_t size, uint64_t *physical, uint8_t **virtualAddress)
{
    if (!size || !physical || !virtualAddress) return -1;
    /* The modem's SCM metadata must be physically contiguous, page aligned and below 4 GiB; an allocation above
     * 4 GiB is refused by the secure world (0xFFCFFFBB), so never fall back to an unconstrained DMA allocation. */
    if (!cellMapLowMeta()) {
        printf("[cellular] low metadata window unavailable for %u-byte modem metadata\n", size);
        return -1;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (gCellLowMeta[i].used || size > gCellLowMeta[i].span) continue;
        gCellLowMeta[i].used = true;
        uint8_t *va = const_cast<uint8_t *>(gCellLowMetaVA + gCellLowMeta[i].offset);
        memset(va, 0, size);
        *physical = kCellLowMetaBase + gCellLowMeta[i].offset;
        *virtualAddress = va;
        return 0;
    }
    printf("[cellular] low metadata slots full/too small for %u bytes\n", size);
    return -1;
}

void cellDmaFree(void *, uint64_t physical, uint8_t *virtualAddress, uint32_t size)
{
    if (gCellLowMetaVA && physical >= kCellLowMetaBase && physical < kCellLowMetaBase + kCellLowMetaSpan) {
        for (unsigned i = 0; i < 2; ++i)
            if (kCellLowMetaBase + gCellLowMeta[i].offset == physical) gCellLowMeta[i].used = false;
        cleanToPoc(virtualAddress, size);
        return;
    }
    kernDmaFree(physical, virtualAddress, size);
}

void cellCacheClean(void *, void *address, uint32_t size)
{
    if (address && size) cleanToPoc(address, size);
}

/* SCM/PAS call wrapper with the same interrupted-resume and busy-retry semantics as AdspProbe.cpp. */
int cellScm(void *, uint32_t service, uint32_t command, uint32_t argumentInfo, uint64_t a, uint64_t b, uint64_t c,
            uint64_t *x0Out, uint64_t *x1Out)
{
    struct Result { int64_t x0; uint64_t x1; };
    Result result = {-1, 0};
    for (unsigned busy = 0; busy < 20; ++busy) {
        uint64_t function = qcom_scm_fn(service, command), session = 0;
        unsigned resumes = 0;
        sheng_scm_lock();
        for (;;) {
            register uint64_t x0 __asm__("x0") = function, x1 __asm__("x1") = argumentInfo,
                              x2 __asm__("x2") = a, x3 __asm__("x3") = b,
                              x4 __asm__("x4") = c, x5 __asm__("x5") = 0,
                              x6 __asm__("x6") = session, x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                             :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            result = {(int64_t)x0, x1};
            if ((int64_t)x0 != QCOM_SCM_INTERRUPTED || ++resumes > 100000) break;
            function = QCOM_SCM_INTERRUPTED;
            session = x6;
        }
        sheng_scm_unlock();
        if (result.x0 != QCOM_SCM_V2_EBUSY) break;
        IOSleep(30);
    }
    if (x0Out) *x0Out = (uint64_t)result.x0;
    if (x1Out) *x1Out = result.x1;
    return 0;
}

int cellAttachIrq(void *, uint32_t irq, uint32_t, void (*handler)(void *), void *argument)
{
    if (irq == NX729J_CELLULAR_IPCC_SPI || irq == NX729J_CELLULAR_RSC_SPI) {
        return sheng_adsp_shared_irq_ready() ? 0 : -EAGAIN;
    }
    if (irq == NX729J_CELLULAR_MODEM_WDOG_SPI) {
        if (!armcpu_spi_attach || !handler) return -ENXIO;
        return armcpu_spi_attach(32u + irq, false, handler, argument, nullptr, nullptr);
    }
    return -EINVAL;
}

void cellDelayUs(void *, uint32_t microseconds) { kernelDelayUs(microseconds); }

void cellTrace(void *, int state, int error)
{
    if (error)
        printf("[cellular] modem state %s error %s (%d)\n", nx729j_cellular_state_name(state),
               nx729j_cellular_error_name(error), error);
    else
        printf("[cellular] modem state %s\n", nx729j_cellular_state_name(state));
}

Nx729jCellularOps cellOps(void)
{
    Nx729jCellularOps ops = {};
    ops.context = &gCtx;
    ops.map_window = cellMapWindow;
    ops.unmap_window = cellUnmapWindow;
    ops.read32 = cellRead32;
    ops.write32 = cellWrite32;
    ops.memory_write = cellMemoryWrite;
    ops.memory_zero = cellMemoryZero;
    ops.memory_clean = cellMemoryClean;
    ops.dma_alloc = cellDmaAlloc;
    ops.dma_free = cellDmaFree;
    ops.cache_clean = cellCacheClean;
    ops.scm = cellScm;
    ops.attach_irq = cellAttachIrq;
    ops.delay_us = cellDelayUs;
    ops.trace = cellTrace;
    return ops;
}

/* ---- IPA bridge ops (Nx729jIpaModemOps) ---- */
int ipaMapWindow(void *, unsigned window, uint64_t base, uint64_t size, volatile uint8_t **mapped)
{
    if (window >= kCellIpaWindows || !mapped) return -1;
    if (gCtx.ipaMap[window]) return -1;
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    if (!map) return -1;
    gCtx.ipaMap[window] = map;
    *mapped = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    return *mapped ? 0 : -1;
}

void ipaUnmapWindow(void *, unsigned window)
{
    if (window >= kCellIpaWindows) return;
    if (gCtx.ipaMap[window]) {
        gCtx.ipaMap[window]->release();
        gCtx.ipaMap[window] = nullptr;
    }
}

uint32_t ipaRead32(void *, unsigned window, const volatile uint8_t *base, uint64_t offset)
{
    if (!base) return 0;
    return registerRead32(window, base, offset);
}

void ipaWrite32(void *, unsigned window, volatile uint8_t *base, uint64_t offset, uint32_t value)
{
    if (!base) return;
    registerWrite32(window, base, offset, value);
}

int ipaDmaAlloc(void *, uint32_t size, uint32_t alignment, uint64_t *physical, uint8_t **virtualAddress)
{
    /* GSI TRE/event low-32 pointer arithmetic in Nx729jIpaCore and the physical
     * (SMMU bypass) stream addresses require IPA DMA below 4 GiB. */
    return kernDmaAllocMasked(size, alignment, 0xfffffff000ull, physical, virtualAddress);
}

void ipaDmaFree(void *, uint64_t physical, uint8_t *virtualAddress, uint32_t size)
{
    kernDmaFree(physical, virtualAddress, size);
}

void ipaCacheClean(void *, void *address, uint32_t size)
{
    if (address && size) cleanToPoc(address, size);
}

void ipaDelayUs(void *, uint32_t microseconds) { kernelDelayUs(microseconds); }

int ipaAttachIrq(void *, uint32_t spi, void (*handler)(void *), void *argument)
{
    if (!armcpu_spi_attach || !handler) return -ENXIO;
    return armcpu_spi_attach(32u + spi, false, handler, argument, nullptr, nullptr);
}

void ipaWake(void *) { wakeCellular(); }

void ipaTrace(void *, int state, int error)
{
    if (error)
        printf("[cellular] ipa state %s error %s (%d)\n", nx729j_ipa_modem_state_name(state),
               nx729j_ipa_modem_error_name(error), error);
    else
        printf("[cellular] ipa state %s\n", nx729j_ipa_modem_state_name(state));
}

Nx729jIpaModemOps ipaOps(void)
{
    Nx729jIpaModemOps ops = {};
    ops.context = &gCtx;
    ops.map_window = ipaMapWindow;
    ops.unmap_window = ipaUnmapWindow;
    ops.read32 = ipaRead32;
    ops.write32 = ipaWrite32;
    ops.dma_alloc = ipaDmaAlloc;
    ops.dma_free = ipaDmaFree;
    ops.cache_clean = ipaCacheClean;
    ops.delay_us = ipaDelayUs;
    ops.attach_irq = ipaAttachIrq;
    ops.wake = ipaWake;
    ops.trace = ipaTrace;
    return ops;
}

/* ---- ipa_fws PAS firmware loader ops (owned board adaptation) ---- */
int ipaFwMap(void *, uint64_t base, uint64_t size, volatile uint8_t **mapped)
{
    cellCk("cellular: ipafw map enter");
    if (!mapped || gCtx.ipaFwMap || !base || !size) { cellCk("cellular: ipafw map no-arg"); return -1; }
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    /* Reserved firmware DRAM is outside managed DRAM; Normal copyback + cleanToPoc is safe for CPU loads (ENTRY86 mapping). */
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapCopybackCache) : nullptr;
    if (memory) memory->release();
    if (!map) { cellCk("cellular: ipafw map failed"); return -1; }
    uint8_t *va = reinterpret_cast<uint8_t *>(map->getVirtualAddress());
    if (!va) {
        map->release();
        cellCk("cellular: ipafw map no-va");
        return -1;
    }
    gCtx.ipaFwMap = map;
    *mapped = va;
    cellCk("cellular: ipafw map ok");
    return 0;
}

void ipaFwUnmap(void *, uint64_t, uint64_t)
{
    cellCk("cellular: ipafw unmap");
    if (gCtx.ipaFwMap) {
        gCtx.ipaFwMap->release();
        gCtx.ipaFwMap = nullptr;
    }
}

int ipaFwDmaAlloc(void *, uint32_t size, uint64_t *physical, uint8_t **virtualAddress)
{
    cellCk("cellular: ipafw dma enter");
    const int rc = kernDmaAllocMasked(size, 0x1000u, 0xfffffff000ull, physical, virtualAddress);
    cellCk(rc ? "cellular: ipafw dma failed" : "cellular: ipafw dma ok");
    return rc;
}

void ipaFwDmaFree(void *, uint64_t physical, uint8_t *virtualAddress, uint32_t size)
{
    cellCk("cellular: ipafw dma free");
    kernDmaFree(physical, virtualAddress, size);
}

void ipaFwCacheClean(void *, const void *address, uint32_t size)
{
    cellCk("cellular: ipafw cache clean");
    if (address && size) cleanToPoc(address, size);
}

int ipaFwScm(void *context, uint32_t service, uint32_t command, uint32_t argumentInfo, uint64_t a, uint64_t b,
             uint64_t c, uint64_t *x0Out, uint64_t *x1Out)
{
    if (command == QCOM_SCM_PAS_INIT_IMAGE) cellCk("cellular: scm init enter");
    else if (command == QCOM_SCM_PAS_MEM_SETUP) cellCk("cellular: scm memsetup enter");
    else if (command == QCOM_SCM_PAS_AUTH_AND_RESET) cellCk("cellular: scm auth enter");
    else if (command == QCOM_SCM_PAS_SHUTDOWN) cellCk("cellular: scm shutdown enter");
    else cellCk("cellular: scm other enter");
    const int rc = cellScm(context, service, command, argumentInfo, a, b, c, x0Out, x1Out);
    const uint64_t x0 = x0Out ? *x0Out : ~0ull, x1 = x1Out ? *x1Out : ~0ull;
    if (rc == 0 && x0 == 0 && x1 == 0) cellCk("cellular: scm ok");
    else cellCk("cellular: scm error");
    return rc;
}

void ipaFwTrace(void *, int stage, int error)
{
    if (error)
        printf("[cellular] ipa firmware stage %d error %s (%d)\n", stage,
               nx729j_ipa_firmware_error_name(error), error);
    else
        printf("[cellular] ipa firmware stage %d\n", stage);
}

Nx729jIpaFirmwareOps ipaFwOps(void)
{
    Nx729jIpaFirmwareOps ops = {};
    ops.context = &gCtx;
    ops.map_region = ipaFwMap;
    ops.unmap_region = ipaFwUnmap;
    ops.dma_alloc = ipaFwDmaAlloc;
    ops.dma_free = ipaFwDmaFree;
    ops.cache_clean = ipaFwCacheClean;
    ops.scm = ipaFwScm;
    ops.trace = ipaFwTrace;
    return ops;
}

/* ---- shared IPCC/RSC interrupt hook from AdspProbe.cpp ---- */
void sharedIpcc(void *, uint32_t client, uint32_t signal)
{
    nx729j_cellular_doorbell(&gCell, client, signal);
    wakeCellular();
}

void sharedRsc(void *) { wakeCellular(); }

/* ---- QRTR callbacks used by Nx729jCellular ---- */
void ipaModemNewServer(void *context, uint32_t service, uint32_t instance, uint32_t node, uint32_t port)
{
    nx729j_ipa_modem_new_server(context, service, instance, node, port);
}

void ipaModemQmi(void *context, uint32_t dst_port, uint32_t src_node, uint32_t src_port,
                 const uint8_t *body, uint32_t size)
{
    nx729j_ipa_modem_qmi(context, dst_port, src_node, src_port, body, size);
}

void cellularIpaDataMuxDeliver(void *, uint32_t mux, const uint8_t *ip, uint32_t length, uint32_t version)
{
    if (gModemDataReceiver) gModemDataReceiver(mux, ip, length, version);
}

void ipaModemStarted(void *)
{
    if (gIpaDataReady) return;
    uint64_t rxPhys = 0, txPhys = 0;
    uint8_t *rxVirt = nullptr, *txVirt = nullptr;
    const uint32_t rxBytes = 0x200000u;   /* 256 x 8 KiB RX buffers: 248 queued (tre_max 248) */
    const uint32_t txBytes = 0x100000u;   /* 512 x 2 KiB TX bounce slots: 488 usable (tre_max 488) */
    int rc;
    rc = gIpa.ops.dma_alloc(gIpa.ops.context, rxBytes, 0x1000u, &rxPhys, &rxVirt);
    if (rc || !rxVirt || !rxPhys) {
        printf("[cellular] IPA v5.5 data path: RX DMA alloc failed (%d phys 0x%llx)\n", rc, (unsigned long long)rxPhys);
        return;
    }
    rc = gIpa.ops.dma_alloc(gIpa.ops.context, txBytes, 0x1000u, &txPhys, &txVirt);
    if (rc || !txVirt || !txPhys) {
        printf("[cellular] IPA v5.5 data path: TX DMA alloc failed (%d phys 0x%llx)\n", rc, (unsigned long long)txPhys);
        if (gIpa.ops.dma_free) gIpa.ops.dma_free(gIpa.ops.context, rxPhys, rxVirt, rxBytes);
        return;
    }
    rc = nx729j_ipa_data_rx_init(&gIpaDataRx, &gIpa.ipa, &gIpa.gsi, CIPA_EP_AP_MODEM_RX, rxVirt, rxPhys, rxBytes);
    if (rc) {
        printf("[cellular] IPA v5.5 data path: RX init failed (%d)\n", rc);
        if (gIpa.ops.dma_free) {
            gIpa.ops.dma_free(gIpa.ops.context, txPhys, txVirt, txBytes);
            gIpa.ops.dma_free(gIpa.ops.context, rxPhys, rxVirt, rxBytes);
        }
        return;
    }
    rc = nx729j_ipa_data_init(&gIpaData, &gIpa.ipa, &gIpa.gsi, &gIpaDataRx, txVirt, txPhys, txBytes);
    if (rc) {
        printf("[cellular] IPA v5.5 data path: TX init failed (%d)\n", rc);
        if (gIpa.ops.dma_free) {
            gIpa.ops.dma_free(gIpa.ops.context, txPhys, txVirt, txBytes);
            gIpa.ops.dma_free(gIpa.ops.context, rxPhys, rxVirt, rxBytes);
        }
        return;
    }
    gIpaData.mux_deliver = cellularIpaDataMuxDeliver;
    gIpaData.mux_context = nullptr;
    for (uint32_t mux = NX_IPA_DATA_DEFAULT_MUX_FIRST; mux <= NX_IPA_DATA_DEFAULT_MUX_LAST; ++mux)
        (void)nx729j_ipa_data_mux_add(&gIpaData, mux);
    if (gImsDcmEnabled) {
        /* Owner IMSDCM WDS sessions use dedicated mux 5 (slot 1) and 6 (slot 2); the bridge exposes them as pdp_ip4/5. */
        (void)nx729j_ipa_data_mux_add(&gIpaData, NX729J_IMSDCM_MUX_BASE);
        (void)nx729j_ipa_data_mux_add(&gIpaData, NX729J_IMSDCM_MUX_BASE + 1u);
    }
    rc = nx729j_ipa_data_start(&gIpaData);
    if (!rc) rc = nx729j_ipa_data_open(&gIpaData);
    if (rc) {
        printf("[cellular] IPA v5.5 data path: start/open failed (%d); TX ch %u outstanding %u, RX outstanding %u\n",
               rc, gIpaData.tx_channel, gIpaData.tx_outstanding, gIpaDataRx.outstanding);
        return;
    }
    gIpaDataReady = true;
    printf("[cellular] IPA v5.5 AP_MODEM data path up: TX ep %u ch %u (%u slots, cap %u) RX ep %u ch %u evt %u (%u buffers, cap %u) format 0x%x; "
           "pdp mux %u..%u ready (QMAPv4)\n",
           NX_IPA_AP_MODEM_TX_ENDPOINT, gIpaData.tx_channel, gIpaData.slots, gIpaData.tx_capacity,
           NX_IPA_AP_MODEM_RX_ENDPOINT, gIpaDataRx.channel, gIpaDataRx.evt_ring, gIpaDataRx.buffers,
           gIpaDataRx.capacity, gIpaData.data_format, NX_IPA_DATA_DEFAULT_MUX_FIRST, NX_IPA_DATA_DEFAULT_MUX_LAST);
}

/* ---- firmware files through AdspFirmware.c (device firmware partition in place) ---- */
int cellFirmwareRead(void *context, uint64_t offset, void *to, size_t length)
{
    return sheng_fw_read(context, offset, to, length);
}

int openModemPair(const char *source, char *path, size_t pathSize)
{
    const bool modem = !strcmp(source, "modem:");
    void *dtb = nullptr, *mpss = nullptr;
    uint64_t dtbSize = 0, mpssSize = 0;
    snprintf(path, pathSize, modem ? "%smodem_dtb" : "%s/modem_dtb.mbn", source);
    int rc = sheng_fw_open(path, &dtb, &dtbSize);
    if (rc) return rc;
    snprintf(path, pathSize, modem ? "%smodem" : "%s/modem.mbn", source);
    rc = sheng_fw_open(path, &mpss, &mpssSize);
    if (rc) {
        sheng_fw_close(dtb);
        return rc;
    }
    gDtbHandle = dtb;
    gDtbSize = dtbSize;
    gMpssHandle = mpss;
    gMpssSize = mpssSize;
    return 0;
}

int openFirmware(char *path, size_t pathSize, const char *chosen)
{
    static const uint32_t pauses[] = {1, 2, 4, 8, 16, 30, 30, 30};
    const char *source = chosen && chosen[0] ? chosen : "modem:";
    int rc = 0;
    for (unsigned i = 0;; ++i) {
        rc = openModemPair(source, path, pathSize);
        if (!rc) return 0;
        if (rc != ENOENT && rc != ENXIO && rc != EIO) return rc;
        if (i == sizeof pauses / sizeof pauses[0]) return rc;
        IOSleep(pauses[i] * 1000u);
    }
}

int openIpaFirmware(char *path, size_t pathSize, const char *source)
{
    const bool modem = !strcmp(source, "modem:");
    snprintf(path, pathSize, modem ? "%s" NX729J_CELLULAR_IPA_FWS_FIRMWARE
                                   : "%s/" NX729J_CELLULAR_IPA_FWS_FIRMWARE ".mbn", source);
    void *handle = nullptr;
    uint64_t size = 0;
    const int rc = sheng_fw_open(path, &handle, &size);
    if (rc) return rc;
    gIpaFwHandle = handle;
    gIpaFwSize = size;
    return 0;
}

void closeFirmware(void)
{
    if (gDtbHandle) sheng_fw_close(gDtbHandle);
    if (gMpssHandle) sheng_fw_close(gMpssHandle);
    gDtbHandle = gMpssHandle = nullptr;
    gDtbSize = gMpssSize = 0;
}

/* ---- RPMh sender for Nx729jIpaPower (active-only commands through the apps RSC TCS shared with the modem rails) ---- */
int cellularIpaRpmhSend(void *, const uint32_t *addresses, const uint32_t *values, unsigned count)
{
    const volatile uint8_t *rsc = gCtx.cellWindow[NxCellWindowRsc];
    if (!rsc || !count || count > 4) return -1;
    const QcomRscLayout layout = qcom_rsc_layout(registerRead32(0, rsc, 0));
    if (!layout.tcs_stride || !layout.control) return -1;
    AppsSmmuLock tcsOwner;
    if (!tcsOwner.ready()) return -1;
    QcomRpmhWrite writes[32];
    const unsigned tcs = NX729J_CELLULAR_RSC_TCS_MODEM;
    const unsigned n = qcom_rpmh_active_request(&layout, tcs, addresses, values, count, writes,
                                                (unsigned)(sizeof writes / sizeof writes[0]));
    if (!n) return -1;
    for (unsigned i = 0; i < n; ++i)
        registerWrite32(0, const_cast<volatile uint8_t *>(rsc), NX729J_CELLULAR_RSC_TCS + writes[i].offset, writes[i].value);
    /* The apps RSC done interrupt is not visible to this owner thread (WifiProbe uses the same fixed wait before finish). */
    IOSleep(2);
    const unsigned m = qcom_rpmh_finish(&layout, tcs, writes, (unsigned)(sizeof writes / sizeof writes[0]));
    for (unsigned i = 0; i < m; ++i)
        registerWrite32(0, const_cast<volatile uint8_t *>(rsc), NX729J_CELLULAR_RSC_TCS + writes[i].offset, writes[i].value);
    return 0;
}

uint32_t cellularSmmuRead(void *context, unsigned offset)
{
    return registerRead32(0, static_cast<const volatile uint8_t *>(context), offset);
}
void cellularSmmuWrite(void *context, unsigned offset, uint32_t value)
{
    registerWrite32(0, static_cast<volatile uint8_t *>(context), offset, value);
}

/* Pass-through mapping for the two IPA apps-SMMU streams (0x4a0 IPA endpoints and 0x4a2 IPA uC), using the existing
 * Sheng shared bypass bank (SmmuBypass.h / sm8550_apps_smmu_lock) rather than programming a translating context. */
void cellularSetupIpaSmmu(void)
{
    static IOMemoryMap *gSmmuMap;
    if (!gSmmuMap) {
        IODeviceMemory *memory = IODeviceMemory::withRange(0x15000000ull, 0xd0000ull);
        gSmmuMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
    }
    if (!gSmmuMap) {
        printf("[cellular] IPA SMMU window map failed; streams 0x4a0/0x4a2 left untouched\n");
        return;
    }
    AppsSmmuLock guard;
    if (!guard.ready()) {
        printf("[cellular] IPA SMMU lock busy; streams 0x4a0/0x4a2 left untouched\n");
        return;
    }
    struct smmu_io io = {reinterpret_cast<void *>(gSmmuMap->getVirtualAddress()), cellularSmmuRead, cellularSmmuWrite};
    static const uint16_t streams[] = {NX729J_CELLULAR_IPA_SMMU_AP, NX729J_CELLULAR_IPA_SMMU_UC};
    for (unsigned i = 0; i < sizeof streams / sizeof streams[0]; ++i) {
        struct smmu_plan plan = smmu_plan_bypass(&io, streams[i], 0, 1ull << 36);
        const char *e = plan.error ? plan.error : smmu_configure_bypass(&io, &plan, streams[i]);
        printf("[cellular] IPA SMMU stream 0x%x bypass %s\n", (unsigned)streams[i], e ? e : "ok");
    }
}

int cellularRmtfsSend(void *, uint32_t node, uint32_t port, const void *data, uint32_t length)
{
    if (!gCell.qrtr_initialized || !data || !length) return -1;
    __asm__ volatile("dsb sy" ::: "memory");
    return qcom_qrtr_send_data(&gCell.qrtr, NX729J_RMTFS_LOCAL_PORT, node, port,
                               static_cast<const uint8_t *>(data), length) ? -1 : 0;
}

void cellularRmtfsTrace(void *, const char *event, uint32_t a, uint32_t b)
{
    if (!event || !strcmp(event, "rw")) return;   /* RW_IOVEC is the hot path */
    printf("[cellular] rmtfs %s %u %u\n", event, a, b);
}

bool cellularLoadPartition(unsigned index, const char *path, const char *partition)
{
    gRmtfsPartData[index] = nullptr;
    gRmtfsPartBytes[index] = 0;
    uint32_t lun = 0;
    uint64_t first = 0, blocks = 0;
    if (native_ufs_part_find && native_ufs_part_read &&
        native_ufs_part_find(partition, &lun, &first, &blocks) && blocks && blocks <= 0x400) {
        const uint64_t bytes = blocks * 4096ull;
        uint8_t *buffer = static_cast<uint8_t *>(IOMallocData((size_t)bytes));
        if (buffer && native_ufs_part_read(lun, first, (uint32_t)blocks, buffer)) {
            gRmtfsPartData[index] = buffer;
            gRmtfsPartBytes[index] = (uint32_t)bytes;
            printf("[cellular] rmtfs %s <- UFS %s lun %u lba 0x%llx %llu bytes\n", path, partition, lun,
                   (unsigned long long)first, (unsigned long long)bytes);
            return true;
        }
        if (buffer) IOFreeData(buffer, (size_t)bytes);
        printf("[cellular] rmtfs %s read of %s failed; using a zeroed %u-byte image\n", path, partition, gRmtfsSharedBytes);
    } else {
        printf("[cellular] rmtfs partition %s not found (or too large); using a zeroed image\n", partition);
    }
    /* Blank fallback keeps the modem's OPEN/READ/WRITE path alive, as Coachz's blank 2 MiB EFS images do; identity/calibration are
     * absent until the real partitions are readable. */
    const uint32_t fallback = 0x200000u;
    uint8_t *zero = static_cast<uint8_t *>(IOMallocData(fallback));
    if (!zero) return false;
    memset(zero, 0, fallback);
    gRmtfsPartData[index] = zero;
    gRmtfsPartBytes[index] = fallback;
    return true;
}

/* Standard (yielding) SMC64 SIP call in the same resume/busy form as cellScm. */
int64_t cellularSmcStd(uint64_t function, uint64_t arguments, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t *result)
{
    uint64_t r0 = 0, r1 = 0;
    for (unsigned busy = 0; busy < 20; ++busy) {
        uint64_t first = function, session = 0;
        unsigned rounds = 0;
        sheng_scm_lock();
        do {
            register uint64_t x0 __asm__("x0") = first, x1 __asm__("x1") = arguments,
                              x2 __asm__("x2") = a2, x3 __asm__("x3") = a3,
                              x4 __asm__("x4") = a4, x5 __asm__("x5") = a5,
                              x6 __asm__("x6") = session, x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                             :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            r0 = x0;
            r1 = x1;
            session = x6;
            first = QCOM_SCM_INTERRUPTED;
        } while ((int64_t)r0 == QCOM_SCM_INTERRUPTED && ++rounds < 100000);
        sheng_scm_unlock();
        if ((int64_t)r0 != QCOM_SCM_V2_EBUSY) break;
        kernelDelayUs(30000u);
    }
    if (result) *result = r1;
    return (int64_t)r0;
}

/* qcom_scm_assign_mem for one region: source VMID, region address/size and up to two
 * destinations (VMID + permission each) in one 4 KiB page as Linux lays them out
 * (each list 64-byte aligned), argument types 0x1117, extra descriptor pointers in x5.
 * Coachz verified VMID 3 (HLOS) and 15 (MSS_MSA), permissions 0x6 read-write.  The call is
 * best-effort here: a platform that refuses it logs the status and leaves the buffer as-is. */
int64_t cellularScmAssignMem(uint64_t address, uint64_t size, uint32_t from_vmid, const uint32_t *to_vmids,
                             const uint32_t *rights, unsigned nto)
{
    if (!to_vmids || !rights || !nto || nto > 2 || !size) return -QCOM_SCM_V2_EBUSY;
    IOBufferMemoryDescriptor *page = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, 0x1000u, 0xfffffff000ull);
    if (!page || page->prepare() != kIOReturnSuccess) {
        if (page) page->release();
        printf("[cellular] SCM assign_mem page alloc failed\n");
        return -1;
    }
    uint8_t *virt = static_cast<uint8_t *>(page->getBytesNoCopy());
    const uint64_t phys = page->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    if (!virt || !phys || (phys & 0xfffull)) {
        page->complete(kIODirectionInOut);
        page->release();
        printf("[cellular] SCM assign_mem page unusable (phys 0x%llx)\n", (unsigned long long)phys);
        return -1;
    }
    memset(virt, 0, 0x1000u);
    *(volatile uint32_t *)(virt + 0) = from_vmid;
    *(volatile uint64_t *)(virt + 64) = address;
    *(volatile uint64_t *)(virt + 72) = (size + 0xfffull) & ~0xfffull;
    for (unsigned i = 0; i < nto; ++i) {
        *(volatile uint32_t *)(virt + 128 + 24 * i) = to_vmids[i];
        *(volatile uint32_t *)(virt + 132 + 24 * i) = rights[i];
    }
    volatile uint64_t *extra = (volatile uint64_t *)(virt + 192);
    extra[0] = 4u;
    extra[1] = phys + 128u;
    extra[2] = 24u * nto;
    extra[3] = 0;
    cleanToPoc(virt, 0x1000u);
    uint64_t result = 0;
    const int64_t status = cellularSmcStd(qcom_scm_fn(QCOM_SCM_SVC_MP, QCOM_SCM_MP_ASSIGN), 0x1117u, phys + 64u, 16u,
                                          phys, phys + 192u, &result);
    page->complete(kIODirectionInOut);
    page->release();
    if (status || result)
        printf("[cellular] SCM assign_mem 0x%llx/0x%llx status %lld result %lld\n", (unsigned long long)address,
               (unsigned long long)size, (long long)status, (long long)result);
    return status ? status : (int64_t)result;
}

void cellularRmtfsInit(void)
{
    if (gRmtfsReady) return;
    static const struct { const char *path, *partition; } specs[NX729J_RMTFS_MAX_PARTITIONS] = {
        {"/boot/modem_fs1", "modemst1"}, {"/boot/modem_fs2", "modemst2"},
        {"/boot/modem_fsc", "fsc"}, {"/boot/modem_fsg", "fsg"},
    };
    for (unsigned i = 0; i < NX729J_RMTFS_MAX_PARTITIONS; ++i)
        cellularLoadPartition(i, specs[i].path, specs[i].partition);
    cellCk("cellular: rmtfs partitions loaded");

    /* Low (<4 GiB) fixed shared window for rmtfs ALLOC_BUFF/RW_IOVEC: the modem's RMTFS requests carry
     * 32-bit physical addresses, and XNU's allocator (above 4 GiB, ignoring 32-bit masks on arm64) cannot
     * supply one. Use the first 0x280000 of the compute DSP's reserved cdsp_region@9c900000, as the Fuxi
     * SM8550 port does; map write-combine (uncached hangs the modem thread). */
    {
        static const uint64_t kRmtfsSharedPhys = 0x9c900000ull;
        IODeviceMemory *memory = IODeviceMemory::withRange(kRmtfsSharedPhys, gRmtfsSharedBytes);
        IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
        if (memory) memory->release();
        uint8_t *va = map ? reinterpret_cast<uint8_t *>(map->getVirtualAddress()) : nullptr;
        if (!map || !va) {
            if (map) map->release();
            printf("[cellular] rmtfs shared window 0x%llx/%u map failed; rmtfs disabled\n",
                   (unsigned long long)kRmtfsSharedPhys, gRmtfsSharedBytes);
            cellCk("cellular: rmtfs shared failed");
            return;
        }
        gRmtfsSharedDesc = nullptr;
        gRmtfsShared = va;
        gRmtfsSharedPhys = kRmtfsSharedPhys;
    }
    cellCk("cellular: rmtfs shared ok");
    {
        volatile uint8_t *z = gRmtfsShared;
        for (uint32_t i = 0; i < gRmtfsSharedBytes; ++i) z[i] = 0;
    }
    __asm__ volatile("dsb sy" ::: "memory");

    /* Share the low physically contiguous window with the modem (HLOS|MSS_MSA read-write) before rmtfs hands its physical
     * address out on ALLOC_BUFF; Coachz had to assign rmtfs_mem this way for the modem to reach it.  Non-fatal: log the result. */
    {
        const uint32_t to[2] = {3u, 15u};
        const uint32_t rights[2] = {0x6u, 0x6u};
        const int64_t shared = cellularScmAssignMem(gRmtfsSharedPhys, gRmtfsSharedBytes, 3u, to, rights, 2);
        gCellRmtfsAssignResult = shared;
        cellCk("cellular: rmtfs scm done");
        if (!shared)
            printf("[cellular] rmtfs shared buffer shared with modem: ok (SCM assign_mem VMID 3+15 rw, phys 0x%llx)\n",
                   (unsigned long long)gRmtfsSharedPhys);
        else
            printf("[cellular] rmtfs shared buffer SCM assign_mem failed (%lld); modem access unqualified\n", (long long)shared);
    }

    Nx729jRmtfsConfig rcfg = {};
    for (unsigned i = 0; i < NX729J_RMTFS_MAX_PARTITIONS; ++i) {
        rcfg.part[i].path = specs[i].path;
        rcfg.part[i].data = gRmtfsPartData[i];
        rcfg.part[i].bytes = gRmtfsPartBytes[i];
    }
    rcfg.part_count = NX729J_RMTFS_MAX_PARTITIONS;
    rcfg.shared_virt = gRmtfsShared;
    rcfg.shared_phys = gRmtfsSharedPhys;
    rcfg.shared_bytes = gRmtfsSharedBytes;
    rcfg.send = cellularRmtfsSend;
    rcfg.send_context = nullptr;
    rcfg.trace = cellularRmtfsTrace;
    rcfg.trace_context = nullptr;
    if (nx729j_rmtfs_init(&gRmtfs, &rcfg)) {
        printf("[cellular] rmtfs init rejected its configuration\n");
        return;
    }
    gRmtfsReady = true;
    printf("[cellular] rmtfs ready: shared phys 0x%llx %u bytes\n", (unsigned long long)gRmtfsSharedPhys, gRmtfsSharedBytes);
}

void cellularRmtfsQrtrReceive(void *, QcomQrtr *, uint32_t port, uint32_t node, uint32_t from_port,
                              const uint8_t *data, uint32_t length)
{
    if (port != NX729J_RMTFS_LOCAL_PORT) return;
    __asm__ volatile("dsb sy" ::: "memory");
    (void)nx729j_rmtfs_receive(&gRmtfs, node, from_port, data, length);
    __asm__ volatile("dsb sy" ::: "memory");
}

int chosenWord(const char *name)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!chosen) return 0;
    uint32_t word = 0;
    OSObject *property = chosen->getProperty(name);
    OSData *value = OSDynamicCast(OSData, property);
    if (value && value->getLength() == sizeof word) memcpy(&word, value->getBytesNoCopy(), sizeof word);
    chosen->release();
    return (int)word;
}

void cellularImsDcmLink(void *, const Nx729jImsDcmLink *link)
{
    if (!link) return;
    const unsigned families = link->up ? (link->family == 6u ? 2u : 1u) : 0u;
    coachz_pdp_ims_state(link->slot, families,
                         link->up ? link->ipv4 : nullptr,
                         link->up ? link->ipv6 : nullptr,
                         link->up ? link->gateway4 : nullptr,
                         link->up ? link->mask4 : nullptr,
                         link->prefix6, link->mtu);
    printf("[cellular] IMSDCM slot %u pdp_ip%u %s family %u mtu %u\n",
           link->slot + 1u, 4u + link->slot, link->up ? "up" : "down", link->family, link->mtu);
}

void cellularImsDcmTrace(void *, const char *event, unsigned slot, unsigned a, unsigned b, unsigned c)
{
    printf("[cellular] %s slot=%u a=%u b=%u c=%u\n", event ? event : "imsdcm", slot, a, b, c);
}

void cellularImsDcmRegister(Nx729jCellular *cell)
{
    if (!cell || gImsDcmRegistered) return;
    if (!chosenWord("xigua-imsdcm-pdp")) return;
    nx729j_imsdcm_init(&gImsDcm, cellularImsDcmLink, nullptr, cellularImsDcmTrace, nullptr);
    if (!nx729j_imsdcm_register(&gImsDcm, &cell->qrtr)) {
        gImsDcmEnabled = true;
        gImsDcmRegistered = true;
        printf("[cellular] IMSDCM QRTR service 0x302/1 port 0x%x announced; WDS client ports 0x%x/0x%x for mux 5/6\n",
               (unsigned)NX729J_IMSDCM_SERVICE_PORT, (unsigned)NX729J_IMSDCM_WDS_PORT_BASE,
               (unsigned)(NX729J_IMSDCM_WDS_PORT_BASE + 1u));
    } else {
        printf("[cellular] IMSDCM QRTR service registration failed\n");
    }
}

/* ---- modem carrier-configuration TFTP (service 4096) and service locator (service 64) over the modem QRTR link ----
 * The modem reads modem_pr/mcfg_sw.mbn (and modem_pr/so/name.mbn) with TFTP-over-QRTR to become operational. Files come
 * read-only from /image of the firmware volume through AdspFirmware.c; writes are acknowledged and discarded. */
static int modemTftpRead(void *, const char *req_path, uint8_t **out_buf, uint32_t *out_len)
{
    if (!req_path || !out_buf || !out_len) return -1;
    uint8_t *data = nullptr;
    uint32_t bytes = 0;
    const int rc = sheng_fw_read_file(req_path, &data, &bytes);
    if (rc) {
        printf("[cellular] tftp read %s failed: %d\n", req_path, rc);
        return -1;
    }
    *out_buf = data;
    *out_len = bytes;
    return 0;
}

static void modemTftpFree(void *, uint8_t *buf)
{
    sheng_fw_free_file(buf);
}

static void modemTftpTrace(void *, const char *op, const char *path, uint32_t a, uint32_t b)
{
    printf("[cellular] tftp %s %s a=%u b=%u\n", op ? op : "?", path ? path : "?", a, b);
}

static void cellularModemTftpRx(void *, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from_port,
                                const uint8_t *data, uint32_t length)
{
    (void)q;
    if (gModemTftpInit) qcom_tftp_on_packet(&gModemTftp, port, node, from_port, data, length);
}

/* SM8550 protection-domain table the modem's locator client expects for tms/servreg and its service names. Instances are
 * the qmi_instance_id values read from the vendor *.jsn tables (modem/root_pd 0x02 = 180). */
static const char *const kModemAudioServices[] = {"avs/audio", nullptr};
static const char *const kModemGpsServices[] = {"gps/gps_service", nullptr};
static const QcomPdDomain kModemPdDomains[] = {
    {"msm/adsp/audio_pd", 74u, kModemAudioServices},
    {"msm/adsp/root_pd", 74u, nullptr},
    {"msm/adsp/charger_pd", 74u, nullptr},
    {"msm/adsp/sensor_pd", 74u, nullptr},
    {"msm/cdsp/root_pd", 76u, nullptr},
    {"msm/modem/root_pd", 180u, kModemGpsServices},
};

static void cellularModemLocatorRx(void *, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from_port,
                                   const uint8_t *data, uint32_t length)
{
    uint8_t answer[480];
    gModemLocatorRequests++;
    const uint32_t n = qcom_servloc_answer(kModemPdDomains, (unsigned)(sizeof kModemPdDomains / sizeof kModemPdDomains[0]),
                                           data, length, answer, sizeof answer);
    if (n && !qcom_qrtr_send_data(q, port, node, from_port, answer, n)) gModemLocatorAnswers++;
}

void cellularQrtrUp(void *, void *cellRaw)
{
    Nx729jCellular *cell = static_cast<Nx729jCellular *>(cellRaw);
    if (!cell) return;
    if (gRmtfsReady && !gRmtfsServiceAdded) {
        if (!qcom_qrtr_add_service(&cell->qrtr, NX729J_RMTFS_SERVICE, NX729J_RMTFS_INSTANCE, NX729J_RMTFS_LOCAL_PORT,
                                   cellularRmtfsQrtrReceive, nullptr)) {
            gRmtfsServiceAdded = true;
            printf("[cellular] rmtfs QRTR service 14/1 port 0x%x announced\n", (unsigned)NX729J_RMTFS_LOCAL_PORT);
        } else {
            printf("[cellular] rmtfs QRTR service registration failed\n");
        }
    }
    if (!gModemTftpInit) {
        qcom_tftp_init(&gModemTftp, &cell->qrtr, modemTftpRead, modemTftpFree, modemTftpTrace, nullptr);
        qcom_tftp_set_write_cb(&gModemTftp, nullptr);   /* read-only: writes are acknowledged and discarded */
        qcom_qrtr_set_data_hook(&cell->qrtr, cellularModemTftpRx, nullptr);
        gModemTftpInit = true;
    }
    static const struct {uint32_t service, instance, port;} tftp_ports[] = {
        {QCOM_TFTP_SVC_ID, 0x0001u, QCOM_TFTP_LISTEN_PORT0}, /* MPSS instance 0, version 1 */
        {QCOM_TFTP_SVC_ID, 0x0101u, QCOM_TFTP_LISTEN_PORT1},
        {QCOM_TFTP_SVC_ID, 0x0201u, QCOM_TFTP_LISTEN_PORT2},
        {QCOM_TFTP_SVC_ID, 0x0301u, QCOM_TFTP_LISTEN_PORT3},
        {QCOM_TFTP_SVC_ID, 0x0000u, QCOM_TFTP_LISTEN_PORT0 + 1u},
        {QCOM_TFTP_SVC_ID, 0x0002u, QCOM_TFTP_LISTEN_PORT2 + 1u},
    };
    for (unsigned i = 0; i < sizeof tftp_ports / sizeof tftp_ports[0]; ++i) {
        if (!gModemTftpServers[i] &&
            !qcom_qrtr_add_service(&cell->qrtr, tftp_ports[i].service, tftp_ports[i].instance, tftp_ports[i].port,
                                   cellularModemTftpRx, nullptr)) {
            gModemTftpServers[i] = true;
            gModemTftpServices++;
        }
    }
    if (!gModemTftpServices)
        printf("[cellular] tftp QRTR service registration failed\n");
    if (!gModemLocatorAdded) {
        if (!qcom_qrtr_add_service(&cell->qrtr, QCOM_SERVLOC_SERVICE, QCOM_SERVLOC_INSTANCE, 0x4014u,
                                   cellularModemLocatorRx, nullptr)) {
            gModemLocatorAdded = true;
            printf("[cellular] servloc QRTR service 64/0x101 port 0x4014 announced\n");
        } else {
            printf("[cellular] servloc QRTR service registration failed\n");
        }
    }
    cellularImsDcmRegister(cell);
}

/* Load and authenticate ipa_fws (PAS 0x0f). Called from cellularWindowsMapped after the IPA apps-SMMU bypass streams,
 * IPA interconnect/clock votes and cmd-db are in place, matching vendor ipa3_pre_init() -> ipa3_enable_clks() ->
 * ipa3_load_ipa_fw() ordering. Failure is logged and leaves the modem/QRTR path running without the IPA data path. */
static bool cellularLoadIpaFirmware(void)
{
    char fwDir[96] = "", path[128];
    const bool chosenFw = PE_parse_boot_argn("sheng-cellular-fw", fwDir, sizeof fwDir) && fwDir[0];
    const char *fwSource = chosenFw ? fwDir : "modem:";
    cellCk("cellular: ipafw open enter");
    const int open_rc = openIpaFirmware(path, sizeof path, fwSource);
    if (open_rc) {
        printf("[cellular] ipa_fws open failed for %s: %d; continuing without IPA firmware\n", path, open_rc);
        cellCk("cellular: ipafw open missing");
        return false;
    }
    cellCk("cellular: ipafw open ok");
    Nx729jIpaFirmwareConfig fcfg;
    nx729j_ipa_firmware_config_defaults(&fcfg);
    unsigned arg = 0;
    if (PE_parse_boot_argn("sheng-cellular-ipa-fw-pas", &arg, sizeof arg) && arg) fcfg.pas_id = arg;
    arg = 0;
    if (PE_parse_boot_argn("sheng-cellular-ipa-fw-base", &arg, sizeof arg) && arg) fcfg.region_base = arg;
    arg = 0;
    if (PE_parse_boot_argn("sheng-cellular-ipa-fw-size", &arg, sizeof arg) && arg) fcfg.region_bytes = arg;
    printf("[cellular] ipa_fws opened: %llu bytes, region 0x%llx size 0x%llx pas 0x%x (overrides: ipa-fw-pas/base/size)\n",
           (unsigned long long)gIpaFwSize, (unsigned long long)fcfg.region_base,
           (unsigned long long)fcfg.region_bytes, fcfg.pas_id);
    const Nx729jIpaFirmwareImage fwImage = {cellFirmwareRead, gIpaFwHandle, gIpaFwSize};
    QcomMdtImage fwMdt;
    uint64_t fwSpan = 0;
    uint32_t fwSegments = 0;
    int rc = nx729j_ipa_firmware_validate(&fwImage, &fcfg, &fwMdt, &fwSpan, &fwSegments);
    bool loaded = false;
    if (rc) {
        printf("[cellular] ipa_fws validation failed: %s (%d)\n", nx729j_ipa_firmware_error_name(rc), rc);
        cellCk("cellular: ipafw validate failed");
    } else {
        printf("[cellular] ipa_fws validated: %u segments span 0x%llx\n", fwSegments, (unsigned long long)fwSpan);
        cellCk("cellular: ipafw validate ok");
        const Nx729jIpaFirmwareOps fwOps = ipaFwOps();
        cellCk("cellular: ipafw load enter");
        rc = nx729j_ipa_firmware_load(&gIpaFw, &fcfg, &fwOps, &fwImage);
        if (rc) {
            printf("[cellular] ipa_fws load failed: %s (%d)\n", nx729j_ipa_firmware_error_name(rc), rc);
            cellCk("cellular: ipafw load failed");
        } else {
            loaded = true;
            cellCk("cellular: ipafw load ok");
            printf("[cellular] ipa_fws authenticated; %llu bytes written\n", (unsigned long long)gIpaFw.written);
        }
    }
    sheng_fw_close(gIpaFwHandle);
    gIpaFwHandle = nullptr;
    gIpaFwSize = 0;
    return loaded;
}

/* Invoked from the modem state machine right after the hardware windows are mapped and before any modem start:
 * copy cmd-db, set up the IPA apps-SMMU bypass streams, vote IPA power (BCM paths + RPMH_IPA_CLK), then configure IPA. */
int cellularWindowsMapped(void *, void *)
{
    cellCk("cellular: windows mapped");
    const volatile uint8_t *dbWindow = gCell.window[NxCellWindowCmdDb];
    if (!dbWindow || !gCmdDb) return 0;
    for (uint32_t offset = 0; offset < NX729J_CELLULAR_CMD_DB_SIZE; offset += 4) {
        const uint32_t word = registerRead32(0, dbWindow, offset);
        gCmdDb[offset] = (uint8_t)word;
        gCmdDb[offset + 1] = (uint8_t)(word >> 8);
        gCmdDb[offset + 2] = (uint8_t)(word >> 16);
        gCmdDb[offset + 3] = (uint8_t)(word >> 24);
    }
    /* Linux sm8550_mpss_resource region_assign: hand the modem DSM carveout from HLOS to MSS_MSA (0xf)
     * before rails and any modem PAS call (Fuxi stepAssign, SM8550 kalama). */
    {
        static const uint32_t to[1] = {15u}, rights[1] = {0x6u};
        const int64_t dsm = cellularScmAssignMem(NX729J_CELLULAR_MPSS_DSM_BASE, NX729J_CELLULAR_MPSS_DSM_SIZE,
                                                 3u, to, rights, 1);
        gCellDsmAssignResult = dsm;
        printf("[cellular] modem DSM assign 0x%llx/0x%x HLOS->MSS_MSA: %s (%lld)\n",
               (unsigned long long)NX729J_CELLULAR_MPSS_DSM_BASE, NX729J_CELLULAR_MPSS_DSM_SIZE,
               dsm ? "failed" : "ok", (long long)dsm);
        cellCk(dsm ? "cellular: dsm assign failed" : "cellular: dsm assign ok");
    }
    cellularSetupIpaSmmu();
    cellCk("cellular: smmu done");
    Nx729jIpaPowerOps pops = {};
    pops.send = cellularIpaRpmhSend;
    const int prc = nx729j_ipa_power_enable(&gIpaPower, gCmdDb, NX729J_CELLULAR_CMD_DB_SIZE, &pops);
    if (prc == NxIpaPowerOk)
        printf("[cellular] IPA power voted: %u BCMs in %u batches, IP0 0x%x state %u (unit %u); clock on\n",
               gIpaPower.bcm_count, gIpaPower.batches, gIpaPower.clock_address, gIpaPower.clock_state, gIpaPower.clock_unit);
    else
        printf("[cellular] IPA power vote failed: %d (bcms %u skipped %u, clock 0x%x)\n", prc, gIpaPower.bcm_count,
               gIpaPower.bcm_skipped, gIpaPower.clock_address);
    cellCk("cellular: ipa power done");
    gIpaFwLoaded = false;
    if (prc == NxIpaPowerOk) gIpaFwLoaded = cellularLoadIpaFirmware();
    if (gIpaFwLoaded && prc == NxIpaPowerOk) {
        const int irc = nx729j_ipa_modem_configure(&gIpa);
        if (irc) printf("[cellular] IPA configure did not complete: %s (%d)\n", nx729j_ipa_modem_error_name(irc), irc);
        else gIpaConfigured = true;
    } else {
        printf("[cellular] IPA configure skipped: %s\n", gIpaFwLoaded ? "IPA power vote failed" : "ipa_fws was not loaded");
    }
    cellCk("cellular: ipa configure done");
    cellCk("cellular: rmtfs enter");
    cellularRmtfsInit();
    cellCk("cellular: rmtfs done");
    return 0;
}

/* ---- optional upstream QcomBaseband publication ---- */
void publishChosenBaseband(void)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!chosen) {
        printf("[cellular] /chosen node unavailable; upstream baseband publication skipped\n");
        return;
    }
    const uint32_t one = 1;
    static const char *const properties[] = {"coachz-baseband", "xigua-modem-owned-voice-status", "xigua-imsdcm-pdp"};
    for (unsigned i = 0; i < sizeof(properties) / sizeof(properties[0]); ++i) {
        OSData *value = OSData::withBytes(&one, sizeof one);
        if (value) {
            chosen->setProperty(properties[i], value);
            value->release();
            printf("[cellular] /chosen/%s set\n", properties[i]);
            if (!strcmp(properties[i], "xigua-imsdcm-pdp")) gImsDcmEnabled = true;
        }
    }
    chosen->release();
}

void registerUpstreamBasebandMeta(void)
{
    if (!nx729j_qcom_baseband_static_init) {
        printf("[cellular] QcomBaseband meta initializer not linked; skipping baseband publication\n");
        return;
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        printf("[cellular] OSMetaClass preModLoad failed for QcomBaseband\n");
        return;
    }
    nx729j_qcom_baseband_static_init();
    if (OSMetaClass::postModLoad(handle))
        printf("[cellular] QcomMetaClass postModLoad failed for QcomBaseband\n");
    else
        publishChosenBaseband();
}

void cellularMonitorThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "nx729j-cellmon");
    uint32_t lastSeq = 0;
    for (;;) {
        IOSleep(2000);
        const int cs = gCell.state;
        const int is = gIpa.state;
        const uint32_t seq = __atomic_load_n(&gCellStageSeq, __ATOMIC_ACQUIRE);
        char ck[420];
        snprintf(ck, sizeof ck,
                 "cellmon: stage=%s step=%u ms=%s(%d) ipa=%s(%d) cfg=%d fw=%d rmtfs=%d svc=%d data=%d dcm=%d qrtr=%d ctrl=%d err=%d fail=%d ph=%d "
                 "x0=%lld x1=%llx mp=%llx/%llx dsm=%lld ra=%lld rp=%llx ops=%u sec=%u tf=%u/%u/%u loc=%u/%u bb=%u rem=%u ping=%u",
                 gCellStage, seq - lastSeq, nx729j_cellular_state_name(cs), cs,
                 nx729j_ipa_modem_state_name(is), is, gIpaConfigured ? 1 : 0, gIpaFwLoaded ? 1 : 0,
                 gRmtfsReady ? 1 : 0, gRmtfsServiceAdded ? 1 : 0, gIpaDataReady ? 1 : 0,
                 gImsDcmRegistered ? 1 : 0, gCell.qrtr_services_added ? 1 : 0,
                 gCell.ipa_clock_answered ? 1 : 0, gCell.last_error, gCell.failed_state, gCell.phase,
                 (long long)gCell.scm_last_x0, (unsigned long long)gCell.scm_last_x1,
                 (unsigned long long)gCell.meta_phys[NxCellRegionDtb],
                 (unsigned long long)gCell.meta_phys[NxCellRegionMpss],
                 (long long)gCellDsmAssignResult, (long long)gCellRmtfsAssignResult,
                 (unsigned long long)gRmtfsSharedPhys,
                 gRmtfs.ops, gRmtfs.sectors, gModemTftp.rrq_count, gModemTftp.served_count,
                 gModemTftp.enoent_count, gModemLocatorRequests, gModemLocatorAnswers,
                 gCell.baseband_new_servers, gCell.qrtr.remote_count,
                 __atomic_add_fetch(&gCellMonitorPings, 1u, __ATOMIC_RELAXED));
        lastSeq = seq;
        if (&boot_log_checkpoint) boot_log_checkpoint(ck);
    }
}

void cellularThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "nx729j-cellular");
    printf("[cellular] starting (sheng-cellular=1); modem firmware and IPA are UNQUALIFIED\n");
    cellCk("cellular: thread enter");

    for (unsigned waited = 0; waited < 30000u; waited += 100u) {
        if (sheng_adsp_shared_irq_ready()) break;
        IOSleep(100);
    }
    if (!sheng_adsp_shared_irq_ready()) {
        printf("[cellular] shared ADSP IPCC/RSC handlers are not attached (requires sheng-adsp=2); stopping\n");
        cellCk("cellular: adsp NOT ready");
        return;
    }
    cellCk("cellular: adsp ready");

    char fwDir[96] = "";
    const bool chosenFw = PE_parse_boot_argn("sheng-cellular-fw", fwDir, sizeof fwDir) && fwDir[0];
    char path[128];
    int rc = openFirmware(path, sizeof path, chosenFw ? fwDir : nullptr);
    if (rc) {
        printf("[cellular] firmware open failed for %s: %d\n", path, rc);
        cellCk("cellular: fw open failed");
        return;
    }
    cellCk("cellular: fw open ok");
    const Nx729jCellularFirmware mpssFw = {cellFirmwareRead, gMpssHandle, gMpssSize};
    const Nx729jCellularFirmware dtbFw = {cellFirmwareRead, gDtbHandle, gDtbSize};
    QcomMdtImage image;
    uint64_t span = 0;
    uint32_t segments = 0;
    rc = nx729j_cellular_firmware_validate(&mpssFw, NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE,
                                           &image, &span, &segments);
    if (rc) {
        printf("[cellular] modem firmware validation failed: %s (%d)\n", nx729j_cellular_error_name(rc), rc);
        cellCk("cellular: mpss validate failed");
        closeFirmware();
        return;
    }
    cellCk("cellular: mpss validate ok");
    rc = nx729j_cellular_firmware_validate(&dtbFw, NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE,
                                           &image, &span, &segments);
    if (rc) {
        printf("[cellular] modem dtb validation failed: %s (%d)\n", nx729j_cellular_error_name(rc), rc);
        cellCk("cellular: dtb validate failed");
        closeFirmware();
        return;
    }
    cellCk("cellular: dtb validate ok");
    printf("[cellular] firmware opened: modem %llu bytes, dtb %llu bytes\n",
           (unsigned long long)gMpssSize, (unsigned long long)gDtbSize);


    gCmdDb = static_cast<uint8_t *>(IOMallocData(NX729J_CELLULAR_CMD_DB_SIZE));
    if (!gCmdDb) {
        printf("[cellular] no memory for cmd-db copy\n");
        cellCk("cellular: cmddb failed");
        if (gIpaFwLoaded) (void)nx729j_ipa_firmware_shutdown(&gIpaFw);
        closeFirmware();
        return;
    }

    Nx729jCellularConfig ccfg;
    nx729j_cellular_config_default(&ccfg);
    unsigned pas = 0;
    ccfg.mpss_pas_id = (PE_parse_boot_argn("sheng-cellular-mpss-pas", &pas, sizeof pas) && pas)
                           ? pas : NX729J_CELLULAR_CANDIDATE_MPSS_PAS_ID;
    pas = 0;
    ccfg.dtb_pas_id = (PE_parse_boot_argn("sheng-cellular-dtb-pas", &pas, sizeof pas) && pas)
                          ? pas : NX729J_CELLULAR_CANDIDATE_DTB_PAS_ID;
    ccfg.cmd_db_buffer = gCmdDb;
    ccfg.cmd_db_buffer_size = NX729J_CELLULAR_CMD_DB_SIZE;
    ccfg.modem.new_server = ipaModemNewServer;
    ccfg.modem.qmi = ipaModemQmi;
    ccfg.modem.context = &gIpa;
    ccfg.on_qrtr_up = cellularQrtrUp;
    ccfg.qrtr_context = nullptr;
    ccfg.on_windows_mapped = cellularWindowsMapped;
    ccfg.windows_context = nullptr;

    cellCk("cellular: cmddb ok");
    Nx729jIpaModemConfig bcfg;
    nx729j_ipa_modem_config_defaults(&bcfg);
    bcfg.on_modem_started = ipaModemStarted;
    bcfg.callback_context = nullptr;
    const Nx729jIpaModemOps bops = ipaOps();
    cellCk("cellular: ipa bridge enter");
    rc = nx729j_ipa_modem_init(&gIpa, &bcfg, &bops, &gCell);
    if (rc) {
        printf("[cellular] IPA bridge init failed: %s (%d)\n", nx729j_ipa_modem_error_name(rc), rc);
        cellCk("cellular: ipa bridge failed");
        if (gIpaFwLoaded) (void)nx729j_ipa_firmware_shutdown(&gIpaFw);
        IOFreeData(gCmdDb, NX729J_CELLULAR_CMD_DB_SIZE);
        gCmdDb = nullptr;
        closeFirmware();
        return;
    }
    cellCk("cellular: ipa bridge ok");
    const Nx729jCellularOps cops = cellOps();
    cellCk("cellular: modem init enter");
    rc = nx729j_cellular_init(&gCell, &ccfg, &cops, &mpssFw, &dtbFw);
    if (rc) {
        printf("[cellular] modem init failed: %s (%d)\n", nx729j_cellular_error_name(rc), rc);
        cellCk("cellular: modem init failed");
        if (gIpaFwLoaded) (void)nx729j_ipa_firmware_shutdown(&gIpaFw);
        IOFreeData(gCmdDb, NX729J_CELLULAR_CMD_DB_SIZE);
        gCmdDb = nullptr;
        closeFirmware();
        return;
    }
    printf("[cellular] PAS ids: mpss %u dtb %u (override with sheng-cellular-mpss-pas/dtb-pas)\n",
           ccfg.mpss_pas_id, ccfg.dtb_pas_id);

    bool fwClosed = false;
    int lastModemState = -2, lastIpaState = -2;
    for (;;) {
        const uint64_t now = nowMs();
        const int cs = nx729j_cellular_step(&gCell, now);
        if (cs != lastModemState) {
            printf("[cellular] modem now %s (%d)\n", nx729j_cellular_state_name(cs), cs);
            lastModemState = cs;
        }
        const int is = nx729j_ipa_modem_step(&gIpa, now);
        if (is != lastIpaState) {
            printf("[cellular] ipa now %s (%d)\n", nx729j_ipa_modem_state_name(is), is);
            lastIpaState = is;
        }
        if (gIpaDataReady && gIpaData.open) {
            nx729j_ipa_data_poll(&gIpaData);
            static uint64_t lastDataLog;
            if ((gIpaData.tx_packets || gIpaData.rx_packets || gIpaData.rx_dropped || gIpaData.tx_dropped || gIpaData.tx_busy) &&
                now >= lastDataLog + 5000ull) {
                lastDataLog = now;
                printf("[cellular] ipa data: tx %llu (%llu B) rx %llu frames/%llu pkts (%llu B) txdrop %llu rxdrop %llu "
                       "busy %llu bad %llu/%llu\n", gIpaData.tx_packets, gIpaData.tx_bytes, gIpaData.rx_frames,
                       gIpaData.rx_packets, gIpaData.rx_bytes, gIpaData.tx_dropped, gIpaData.rx_dropped,
                       gIpaData.tx_busy, gIpaData.tx_bad_events, gIpaDataRx.bad_events);
            }
        }
        if (gImsDcmRegistered) nx729j_imsdcm_poll(&gImsDcm, now);
        {
            static uint64_t lastStatusCk;
            if (now >= lastStatusCk + 2000ull) {
                lastStatusCk = now;
                char ck[192];
                snprintf(ck, sizeof ck,
                         "cellular: ms=%s(%d) ipa=%s(%d) fw=%d rmtfs=%d svc=%d data=%d dcm=%d qrtr=%d ctrl=%d err=%d ops=%u sec=%u",
                         nx729j_cellular_state_name(cs), cs, nx729j_ipa_modem_state_name(is), is,
                         gIpaFwLoaded ? 1 : 0, gRmtfsReady ? 1 : 0, gRmtfsServiceAdded ? 1 : 0,
                         gIpaDataReady ? 1 : 0, gImsDcmRegistered ? 1 : 0, gCell.qrtr_services_added ? 1 : 0,
                         gCell.ipa_clock_answered ? 1 : 0, gCell.last_error, gRmtfs.ops, gRmtfs.sectors);
                cellCk(ck);
            }
        }
        if (!fwClosed && (cs == NxCellStateReady || cs == NxCellStateQrtrUp || cs == NxCellStateBasebandUp ||
                          cs == NxCellStateFailed)) {
            closeFirmware();
            fwClosed = true;
        }
        if (cs == NxCellStateFailed) break;
        waitCellular(200);
    }

    nx729j_ipa_modem_teardown(&gIpa);
    if (gIpaFwLoaded) {
        rc = nx729j_ipa_firmware_shutdown(&gIpaFw);
        if (rc) printf("[cellular] ipa_fws shutdown failed: %s (%d)\n", nx729j_ipa_firmware_error_name(rc), rc);
    }
    if (!fwClosed) closeFirmware();
    if (gCmdDb) {
        IOFreeData(gCmdDb, NX729J_CELLULAR_CMD_DB_SIZE);
        gCmdDb = nullptr;
    }
    printf("[cellular] thread stopped after modem failure: %s (%d) [ipa configured %d, rmtfs ops %u sectors %u]\n",
           nx729j_cellular_error_name(gCell.last_error), gCell.last_error, gIpaConfigured ? 1 : 0,
           gRmtfs.ops, gRmtfs.sectors);
}

}  // namespace

/* Upstream QcomBaseband board data hooks: the NX729J IPA v5.5 AP_MODEM/QMAP
 * MAPv4 path initialized at the IPA QMI modem-start stage.  Until it is open
 * the upstream PDP layer still gets ENETDOWN. */

/* AP-IMS voice call state published by the QcomBaseband bridge (VOICE All Call Status).
 * The audio driver consumes the lock-free revisioned table to select the voice PCM route;
 * no call identifiers or numbers are logged. */
volatile uint32_t gNxVoiceCalls[49];
volatile uint32_t gNxVoiceRevision;
volatile uint32_t gNxVoiceState;

extern "C" void xigua_audio_modem_call_list(const uint32_t *calls, uint32_t count)
{
    if (count > 16u || (count && !calls)) return;
    const uint32_t odd = __atomic_load_n(&gNxVoiceRevision, __ATOMIC_RELAXED) | 1u;
    __atomic_store_n(&gNxVoiceRevision, odd, __ATOMIC_RELEASE);
    gNxVoiceCalls[0] = count;
    for (uint32_t i = 0; i < count * 3u; ++i) gNxVoiceCalls[1 + i] = calls[i];
    const uint32_t previous = __atomic_load_n(&gNxVoiceState, __ATOMIC_RELAXED);
    __atomic_store_n(&gNxVoiceRevision, odd + 1u, __ATOMIC_RELEASE);
    if (count != previous) {
        __atomic_store_n(&gNxVoiceState, count, __ATOMIC_RELAXED);
        printf("[cellular] AP-IMS voice call list: %u active call(s)\n", count);
    }
}

extern "C" void xigua_audio_modem_call_state(uint32_t state)
{
    __atomic_store_n(&gNxVoiceState, state, __ATOMIC_RELAXED);
}

extern "C" int coachz_modem_data_send(uint32_t mux, const uint8_t *ip, uint32_t length)
{
    if (!gIpaDataReady || !gIpaData.open) return ENETDOWN;
    const int result = nx729j_ipa_data_xmit(&gIpaData, mux, ip, length);
    return result < 0 ? -result : result;
}

extern "C" void coachz_modem_data_receiver(void (*receiver)(uint32_t, const uint8_t *, uint32_t, uint32_t))
{
    gModemDataReceiver = receiver;
    if (receiver) printf("[cellular] IPA data receiver installed by QcomBaseband PDP layer\n");
}

/* Upstream PDP start notification: wake the cellular worker so it polls the IPA data rings promptly. */
extern "C" void coachz_modem_data_kick(void)
{
    wakeCellular();
}

extern "C" void nx729j_cellular_probe(void)
{
    unsigned mode = 0;
    if (!PE_parse_boot_argn("sheng-cellular", &mode, sizeof mode) || !mode) return;
    if (gCell.state != NxCellStateIdle || gCtx.dmaLock) return;   /* one instance only */
    cellCk("cellular: probe enter");

    gCtx.dmaLock = IOLockAlloc();
    if (!gCtx.dmaLock) {
        printf("[cellular] no lock; cellular stays off\n");
        return;
    }
    ShengSharedIrqOps hooks = {sharedIpcc, sharedRsc, &gCtx};
    if (sheng_adsp_shared_irq_register(&hooks)) {
        printf("[cellular] shared IRQ registration failed; cellular stays off\n");
        cellCk("cellular: irq hooks failed");
        return;
    }
    cellCk("cellular: irq hooks ok");
    /* sheng-cellular bit 1 (value 2) selects the upstream QcomBaseband bridge too: compact "sheng-cellular=3" fits the
     * 1000-byte iOS command line; sheng-cellular-baseband=1 remains supported. */
    unsigned baseband = 0;
    if ((mode & 2u) || (PE_parse_boot_argn("sheng-cellular-baseband", &baseband, sizeof baseband) && baseband))
        registerUpstreamBasebandMeta();
    cellCk("cellular: baseband meta done");

    thread_t monitor = nullptr;
    if (kernel_thread_start(cellularMonitorThread, nullptr, &monitor) == KERN_SUCCESS) {
        thread_deallocate(monitor);
    } else {
        printf("[cellular] monitor thread start failed\n");
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(cellularThread, nullptr, &thread) != KERN_SUCCESS) {
        printf("[cellular] thread start failed\n");
        cellCk("cellular: thread start failed");
        return;
    }
    thread_deallocate(thread);
    cellCk("cellular: thread spawned");
}
