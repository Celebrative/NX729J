// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J SM8550 board adapter for upstream UniXNU/QcomSdx70Baseband.
//
// The upstream worker owns the MPSS PAS cold boot (PAS 0x26 DTB, PAS 4 MPSS,
// PAS 0x0f IPA firmware), DSM/RMTFS SCM assignment, RPMh RSC votes, AOP QMP,
// SMP2P, GLINK/QRTR, ServReg/RMTFS/TFTP, IPA v5.5 + GSI 3.0 WAN, UIM/NAS,
// IMS DCM, voice and the CommCenter bridge.  This board supplies only the
// NX729J hardware access: the modem firmware FAT range reader, the in-RAM
// modemst/fsc/fsg images and shared RMTFS window, carrier-file storage,
// APPS SMMU serialization, shared ADSP IPCC/RSC interrupt forwarding, the
// Mav24 identity and persistent boot/radio/network diagnostics.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/thread.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern "C" {
#include "Nx729jCellularKernel.h"
#include "QcomScm.h"
#include "QcomSmem.h"

int sheng_fw_open(const char *path, void **handle, uint64_t *size);
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void sheng_fw_close(void *handle);
int sheng_fw_read_file(const char *name, uint8_t **out, uint32_t *length);
void sheng_fw_free_file(uint8_t *data);
int sheng_fw_read_image(const char *name, uint64_t offset, void *to, size_t length, uint64_t *size_out);
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks) __attribute__((weak_import));
int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst) __attribute__((weak_import));
void fuxi_modem_ipcc_id(uint32_t id);
void coachz_baseband_report(unsigned second);
void boot_log_checkpoint(const char *) __attribute__((weak_import));
}

#include "QcomSdx70Baseband.h"
#include "QcomTftp.h"
#include "QcomRmtfs.h"
#include "AppsSmmuLock.h"
#include "MarbleCellularService.h"
extern "C" void marble_cell_config_snapshot(MarbleCellConfig *);

extern "C" {
volatile uint32_t gNxVoiceCalls[49];
volatile uint32_t gNxVoiceRevision;
volatile uint32_t gNxVoiceState;

/* Legacy flat call-table exports retained for AudioProbe's table reader. */
void xigua_audio_modem_call_list(const uint32_t *calls, uint32_t count)
{
    if (count > 16u || (count && !calls)) return;
    const uint32_t odd = __atomic_load_n(&gNxVoiceRevision, __ATOMIC_RELAXED) | 1u;
    __atomic_store_n(&gNxVoiceRevision, odd, __ATOMIC_RELEASE);
    gNxVoiceCalls[0] = count;
    for (uint32_t i = 0; i < count * 3u; ++i) gNxVoiceCalls[1u + i] = calls[i];
    __atomic_store_n(&gNxVoiceRevision, odd + 1u, __ATOMIC_RELEASE);
}

void xigua_audio_modem_call_state(uint32_t state)
{
    __atomic_store_n(&gNxVoiceState, state, __ATOMIC_RELEASE);
}
}

namespace {

constexpr uint64_t kNxRmtfsSharedPhys = 0x9c900000ull;
constexpr uint32_t kNxRmtfsSharedBytes = 0x00280000u;
constexpr uint64_t kNxSmemBase = 0x81d00000ull;
constexpr uint32_t kNxSmemSize = 0x00200000u;
constexpr uint32_t kNxModemCrashItem = 421u;
constexpr uint32_t kNxModemWatchdogSpi = 264u;
constexpr uint32_t kNxMav24ChipId = 0x002AF0E1u;

constexpr unsigned kRmtfsParts = 4u;
constexpr uint32_t kRmtfsMaxBlocks = 0x1000u;
struct RmtfsPartition {
    const char *path;
    const char *partition;
    uint8_t *data;
    uint32_t bytes;
};
RmtfsPartition gRmtfsParts[kRmtfsParts] = {
    {"/boot/modem_fs1", "modemst1", nullptr, 0},
    {"/boot/modem_fs2", "modemst2", nullptr, 0},
    {"/boot/modem_fsc", "fsc", nullptr, 0},
    {"/boot/modem_fsg", "fsg", nullptr, 0},
};
uint8_t *gRmtfsShared;
uint64_t gRmtfsSharedPhys = kNxRmtfsSharedPhys;
uint32_t gRmtfsSharedBytes = kNxRmtfsSharedBytes;
IOMemoryMap *gRmtfsSharedMap;
bool gRmtfsReady;
uint32_t gRmtfsLoadedBytes[kRmtfsParts];

/* Small read-through cache of carrier files requested over upstream TFTP. */
struct TftpCacheEntry {
    char path[192];
    uint8_t *data;
    uint32_t size;
    bool used;
};
constexpr unsigned kTftpCacheSlots = 8;
TftpCacheEntry gTftpCache[kTftpCacheSlots];
unsigned gTftpNext;

// As on Fuxi, the MPSS worker owns an eight-slot, RAM-only RFS overlay.
constexpr uint32_t kTftpOverlayBytes = 1024u * 1024u;
struct TftpOverlayFile {
    char name[192];
    uint8_t *data;
    uint32_t size;
};
TftpOverlayFile gTftpOverlay[8];

IOMemoryMap *gCrashMap;
QcomSmem gCrashSmem;
bool gCrashMapTried;
char gLastCrash[128];

volatile bool gProbeStarted;
volatile bool gWorkerStarted;
volatile int gWorkerStartRc = -EINPROGRESS;
volatile uint32_t gMonitorPings;
volatile uint32_t gWdogIrqs;
volatile uint32_t gIpccIrqs;
volatile uint32_t gRscIrqs;
volatile uint32_t gVoiceEvents;
char gCellStage[96] = "boot";
volatile uint32_t gCellStageSeq;

inline void cellCk(const char *stage)
{
    if (stage) {
        size_t i = 0;
        for (; i + 1u < sizeof gCellStage && stage[i]; ++i) gCellStage[i] = stage[i];
        gCellStage[i] = 0;
        __atomic_fetch_add(&gCellStageSeq, 1u, __ATOMIC_RELEASE);
    }
    if (&boot_log_checkpoint) boot_log_checkpoint(stage);
}

uint64_t nowMs(void)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ull;
}

void cleanToPoc(const void *start, size_t length)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1u);
         a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

/* ---- RMTFS: UFS partition images stay in RAM; writes never touch flash ---- */
bool loadRmtfsPartition(RmtfsPartition &p)
{
    p.data = nullptr;
    p.bytes = 0;
    uint32_t lun = 0;
    uint64_t first = 0, blocks = 0;
    if (native_ufs_part_find && native_ufs_part_read &&
        native_ufs_part_find(p.partition, &lun, &first, &blocks) && blocks && blocks <= kRmtfsMaxBlocks) {
        const uint64_t bytes = blocks * 4096ull;
        uint8_t *buffer = static_cast<uint8_t *>(IOMallocData((size_t)bytes));
        if (buffer && native_ufs_part_read(lun, first, (uint32_t)blocks, buffer)) {
            p.data = buffer;
            p.bytes = (uint32_t)bytes;
            printf("[cellular] rmtfs %s <- UFS %s lun %u lba 0x%llx %llu bytes\n", p.path, p.partition, lun,
                   (unsigned long long)first, (unsigned long long)bytes);
            return true;
        }
        if (buffer) IOFreeData(buffer, (size_t)bytes);
        printf("[cellular] rmtfs %s read failed\n", p.partition);
    } else {
        printf("[cellular] rmtfs partition %s missing or outside preload bounds: %llu blocks\n",
               p.partition, (unsigned long long)blocks);
    }
    return false;
}

void releaseRmtfsPartitions()
{
    for (auto &part : gRmtfsParts) {
        if (part.data) IOFreeData(part.data, part.bytes);
        part.data = nullptr;
        part.bytes = 0;
    }
}

bool prepareRmtfs(void)
{
    if (gRmtfsReady) return true;
    for (auto &part : gRmtfsParts) {
        if (loadRmtfsPartition(part)) continue;
        releaseRmtfsPartitions();
        return false;
    }
    cellCk("cellular: rmtfs partitions loaded");

    IODeviceMemory *memory = IODeviceMemory::withRange(kNxRmtfsSharedPhys, kNxRmtfsSharedBytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
    if (memory) memory->release();
    uint8_t *va = map ? reinterpret_cast<uint8_t *>(map->getVirtualAddress()) : nullptr;
    if (!map || !va) {
        if (map) map->release();
        printf("[cellular] rmtfs shared window 0x%llx/%u map failed; rmtfs unavailable\n",
               (unsigned long long)kNxRmtfsSharedPhys, kNxRmtfsSharedBytes);
        cellCk("cellular: rmtfs shared failed");
        return false;
    }
    gRmtfsSharedMap = map;
    gRmtfsShared = va;
    /* The window is write-combine: avoid XNU bulk memset/ZVA, clear bytewise. */
    volatile uint8_t *z = gRmtfsShared;
    for (uint32_t i = 0; i < kNxRmtfsSharedBytes; ++i) z[i] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    gRmtfsReady = true;
    for (unsigned i = 0; i < kRmtfsParts; ++i)
        __atomic_store_n(&gRmtfsLoadedBytes[i], gRmtfsParts[i].bytes, __ATOMIC_RELAXED);
    cellCk("cellular: rmtfs shared ok");
    printf("[cellular] rmtfs board storage ready: shared phys 0x%llx %u bytes (RAM writes only)\n",
           (unsigned long long)kNxRmtfsSharedPhys, kNxRmtfsSharedBytes);
    return true;
}

int boardRmtfsOpen(void *, const char *path, uint32_t *file_id, uint32_t *sectors)
{
    if (!path || !file_id || !sectors) return -1;
    for (unsigned i = 0; i < kRmtfsParts; ++i) {
        const RmtfsPartition &p = gRmtfsParts[i];
        if (!strcmp(path, p.path) && p.data && p.bytes) {
            *file_id = i + 1u;
            *sectors = p.bytes / QCOM_RMTFS_SECTOR_SIZE;
            return 0;
        }
    }
    return -1;
}

void *rmtfsBufferFor(uint64_t phys, void *virt, uint64_t bytes)
{
    if (!gRmtfsShared || phys < gRmtfsSharedPhys) return nullptr;
    const uint64_t off = phys - gRmtfsSharedPhys;
    if (off >= gRmtfsSharedBytes || bytes > gRmtfsSharedBytes - off) return nullptr;
    void *expected = gRmtfsShared + off;
    return !virt || virt == expected ? expected : nullptr;
}

/* Write-combine shared memory: copy with volatile byte accesses. */
void rmtfsSharedWrite(void *dst, const void *src, size_t bytes)
{
    volatile uint8_t *d = static_cast<volatile uint8_t *>(dst);
    const uint8_t *s = static_cast<const uint8_t *>(src);
    for (size_t i = 0; i < bytes; ++i) d[i] = s[i];
}

void rmtfsSharedRead(void *dst, const void *src, size_t bytes)
{
    uint8_t *d = static_cast<uint8_t *>(dst);
    const volatile uint8_t *s = static_cast<const volatile uint8_t *>(src);
    for (size_t i = 0; i < bytes; ++i) d[i] = s[i];
}

int boardRmtfsRead(void *, uint32_t file_id, uint32_t sector, uint32_t count, uint64_t dst_phys, void *dst_virt)
{
    if (!file_id || file_id > kRmtfsParts) return -1;
    const RmtfsPartition &p = gRmtfsParts[file_id - 1u];
    const uint64_t offset = (uint64_t)sector * QCOM_RMTFS_SECTOR_SIZE;
    const uint64_t bytes = (uint64_t)count * QCOM_RMTFS_SECTOR_SIZE;
    if (!p.data || offset > p.bytes || bytes > (uint64_t)p.bytes - offset) return -1;
    void *dst = rmtfsBufferFor(dst_phys, dst_virt, bytes);
    if (!dst) return -1;
    rmtfsSharedWrite(dst, p.data + offset, (size_t)bytes);
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

int boardRmtfsWrite(void *, uint32_t file_id, uint32_t sector, uint32_t count, uint64_t src_phys, const void *src_virt)
{
    if (!file_id || file_id > kRmtfsParts) return -1;
    RmtfsPartition &p = gRmtfsParts[file_id - 1u];
    const uint64_t offset = (uint64_t)sector * QCOM_RMTFS_SECTOR_SIZE;
    const uint64_t bytes = (uint64_t)count * QCOM_RMTFS_SECTOR_SIZE;
    if (!p.data || offset > p.bytes || bytes > (uint64_t)p.bytes - offset) return -1;
    const void *src = rmtfsBufferFor(src_phys, const_cast<void *>(src_virt), bytes);
    if (!src) return -1;
    /* Writes update only the RAM copy: modemst1/2/fsc/fsg on UFS are never modified. */
    rmtfsSharedRead(p.data + offset, src, (size_t)bytes);
    return 0;
}

void boardRmtfsClose(void *, uint32_t) {}

/* ---- firmware reader: .mdt metadata headers and .bNN pieces from the on-device FAT ----
 * The NX729J modem_a image carries both NAME.mdt (ELF headers + hash metadata, up to
 * 16 KiB) and the split NAME.bNN pieces.  The upstream PAS loader needs the complete
 * .mdt metadata blob (qcom_mdt_metadata_size) for the low-metadata window, so never
 * substitute the much smaller .b00 piece for the .mdt header. */
int firmwarePieceName(const char *name, char *out, size_t cap)
{
    if (!name || !name[0] || !out || !cap) return -1;
    const size_t n = strlen(name);
    if (n >= cap) return -1;
    memcpy(out, name, n + 1u);
    return 0;
}

int boardFwReadFile(void *, const char *name, void *dst, size_t maxBytes, size_t *outBytes)
{
    if (!dst || !maxBytes || !outBytes) return -1;
    char piece[128];
    if (firmwarePieceName(name, piece, sizeof piece)) return -1;
    uint64_t size = 0;
    if (sheng_fw_read_image(piece, 0, nullptr, 0, &size) != 0) return -1;
    const size_t want = size < maxBytes ? (size_t)size : maxBytes;
    if (!want || sheng_fw_read_image(piece, 0, dst, want, nullptr) != 0) return -1;
    *outBytes = want;
    return 0;
}

int boardFwStatFile(void *, const char *name, uint64_t *size_out)
{
    if (!size_out) return -1;
    char piece[128];
    if (firmwarePieceName(name, piece, sizeof piece)) return -1;
    if (sheng_fw_read_image(piece, 0, nullptr, 0, size_out) != 0) return -1;
    return 0;
}

int boardFwReadRange(void *, const char *name, uint64_t offset, void *dst, size_t length)
{
    if (!dst || !length) return -1;
    char piece[128];
    if (firmwarePieceName(name, piece, sizeof piece)) return -1;
    return sheng_fw_read_image(piece, offset, dst, length, nullptr) == 0 ? 0 : -1;
}

/* ---- TFTP: read-only FAT firmware plus transient writes ---- */
TftpOverlayFile *findTftpOverlay(const char *rel)
{
    if (!rel || !*rel) return nullptr;
    for (auto &file : gTftpOverlay) {
        if (file.data && !strcmp(file.name, rel)) return &file;
    }
    return nullptr;
}

int tftpLoadFile(const char *rel, uint8_t **out, uint32_t *size)
{
    if (!rel || !rel[0] || !out || !size) return -1;
    for (unsigned i = 0; i < kTftpCacheSlots; ++i) {
        if (gTftpCache[i].used && !strcmp(gTftpCache[i].path, rel)) {
            *out = gTftpCache[i].data;
            *size = gTftpCache[i].size;
            return 0;
        }
    }
    if (strlen(rel) >= sizeof(gTftpCache[0].path)) return -ENAMETOOLONG;
    const char *candidates[6];
    unsigned count = 0;
    candidates[count++] = rel;
    const char *name = rel;
    static const char *const prefixes[] = {
        "firmware/image/", "vendor/firmware_mnt/image/", "vendor/firmware/", "firmware/",
    };
    for (const char *prefix : prefixes) {
        const size_t length = strlen(prefix);
        if (strncmp(rel, prefix, length)) continue;
        name = rel + length;
        break;
    }
    char imagePath[256];
    if (*name && strncmp(name, "image/", 6) && strncmp(name, "IMAGE/", 6)) {
        snprintf(imagePath, sizeof(imagePath), "image/%s", name);
        candidates[count++] = imagePath;
    }
    if (!strncmp(rel, "firmware/", 9)) candidates[count++] = rel + 9;
    if (!strncmp(rel, "readonly/firmware/", 18)) candidates[count++] = rel + 18;
    if (!strncmp(rel, "readonly/", 9)) candidates[count++] = rel + 9;
    if (!strncmp(rel, "image/", 6)) candidates[count++] = rel + 6;
    uint8_t *data = nullptr;
    uint32_t bytes = 0;
    int rc = -1;
    for (unsigned i = 0; i < count; ++i) {
        rc = sheng_fw_read_file(candidates[i], &data, &bytes);
        if (!rc) break;
    }
    if (rc) {
        printf("[cellular] tftp read %s failed: %d\n", rel, rc);
        return -1;
    }
    const unsigned slot = gTftpNext++ % kTftpCacheSlots;
    if (gTftpCache[slot].used && gTftpCache[slot].data) sheng_fw_free_file(gTftpCache[slot].data);
    gTftpCache[slot].used = true;
    gTftpCache[slot].data = data;
    gTftpCache[slot].size = bytes;
    strlcpy(gTftpCache[slot].path, rel, sizeof gTftpCache[slot].path);
    printf("[cellular] tftp %s -> %u bytes\n", rel, (unsigned)bytes);
    *out = data;
    *size = bytes;
    return 0;
}

int boardTftpStat(void *, const char *rel_path, uint32_t *size_out)
{
    if (!size_out) return -1;
    if (auto *file = findTftpOverlay(rel_path)) {
        *size_out = file->size;
        return 0;
    }
    uint8_t *data = nullptr;
    uint32_t bytes = 0;
    if (tftpLoadFile(rel_path, &data, &bytes)) return -1;
    *size_out = bytes;
    return 0;
}

int boardTftpRead(void *, const char *rel_path, uint32_t offset, void *dst, uint32_t length, uint32_t *read_out)
{
    if (!dst || !read_out) return -1;
    uint8_t *data = nullptr;
    uint32_t bytes = 0;
    if (auto *file = findTftpOverlay(rel_path)) {
        data = file->data;
        bytes = file->size;
    } else if (tftpLoadFile(rel_path, &data, &bytes)) {
        return -ENOENT;
    }
    *read_out = 0;
    if (offset >= bytes) return 0;
    const uint32_t n = (bytes - offset) < length ? (bytes - offset) : length;
    memcpy(dst, data + offset, n);
    *read_out = n;
    return 0;
}

int boardTftpWrite(void *, const char *path, uint32_t offset, const void *src, uint32_t length)
{
    if (!path || !*path || (!src && length)) return -EINVAL;
    if (strlen(path) >= sizeof(gTftpOverlay[0].name)) return -ENAMETOOLONG;
    if (offset > kTftpOverlayBytes || length > kTftpOverlayBytes - offset) return -EFBIG;
    auto *file = findTftpOverlay(path);
    if (!file) {
        for (auto &slot : gTftpOverlay) {
            if (slot.data) continue;
            slot.data = static_cast<uint8_t *>(IOMallocData(kTftpOverlayBytes));
            if (!slot.data) return -ENOMEM;
            strlcpy(slot.name, path, sizeof(slot.name));
            file = &slot;
            break;
        }
    }
    if (!file) return -ENOSPC;
    if (!offset) file->size = 0;
    if (offset > file->size) memset(file->data + file->size, 0, offset - file->size);
    if (length) memcpy(file->data + offset, src, length);
    if (offset + length > file->size) file->size = offset + length;
    return 0;
}

int boardTftpUnlink(void *, const char *path)
{
    auto *file = findTftpOverlay(path);
    if (!file) return -ENOENT;
    IOFreeData(file->data, kTftpOverlayBytes);
    *file = {};
    return 0;
}

/* ---- APPS SMMU serialization shared with GPU, audio, camera and Wi-Fi ---- */
bool boardSmmuLock(void *)
{
    return sm8550_apps_smmu_lock ? sm8550_apps_smmu_lock() : true;
}

void boardSmmuUnlock(void *)
{
    if (sm8550_apps_smmu_unlock) sm8550_apps_smmu_unlock();
}

/* ---- ADSP-shared IPCC/RSC forwarding and the MPSS watchdog line ---- */
void sharedIpcc(void *, uint32_t client, uint32_t signal)
{
    gIpccIrqs++;
    fuxi_modem_ipcc_id((client << 16) | (signal & 0xffffu));
}

void sharedRsc(void *)
{
    gRscIrqs++;
}

void modemWatchdog(void *)
{
    gWdogIrqs++;
    printf("[cellular] modem watchdog interrupt (%u)\n", (unsigned)gWdogIrqs);
}

/* ---- crash reason SMEM item 421 (global partition) ---- */
const char *modemCrashReason(void)
{
    if (!gCrashMapTried) {
        gCrashMapTried = true;
        IODeviceMemory *memory = IODeviceMemory::withRange(kNxSmemBase, kNxSmemSize);
        gCrashMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        if (gCrashMap)
            gCrashSmem = {(volatile uint8_t *)gCrashMap->getVirtualAddress(), kNxSmemSize};
    }
    if (!gCrashMap || !gCrashSmem.base) return gLastCrash;
    QcomSmemPartition global = {};
    uint32_t at = 0, size = 0;
    if (qcom_smem_partition(&gCrashSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) != QcomSmemOk ||
        qcom_smem_find(&gCrashSmem, &global, kNxModemCrashItem, &at, &size) != QcomSmemOk || !size)
        return gLastCrash;
    char text[sizeof gLastCrash];
    size_t n = 0;
    for (; n + 1u < sizeof text && n < size; ++n) {
        const uint8_t c = gCrashSmem.base[at + n];
        if (!c) break;
        text[n] = (c >= 0x20u && c < 0x7fu) ? (char)c : '.';
    }
    text[n] = 0;
    if (n) strlcpy(gLastCrash, text, sizeof gLastCrash);
    return gLastCrash;
}

/* ---- /chosen baseband property for CommCenter and launchd ---- */
void publishChosenBaseband(void)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!chosen) {
        printf("[cellular] /chosen node unavailable; upstream baseband publication skipped\n");
        return;
    }
    const uint32_t one = 1;
    static const char *const properties[] = {"coachz-baseband", "xigua-modem-owned-voice-status", "xigua-imsdcm-pdp"};
    for (unsigned i = 0; i < sizeof properties / sizeof properties[0]; ++i) {
        OSData *value = OSData::withBytes(&one, sizeof one);
        if (value) {
            chosen->setProperty(properties[i], value);
            value->release();
            printf("[cellular] /chosen/%s set\n", properties[i]);
        }
    }
    chosen->release();
}

/* ---- voice callback surface: data/SIM do not depend on voice routing ---- */
void voiceLocalRingback(void *, uint64_t, unsigned sub, bool active)
{
    gVoiceEvents++;
    printf("[cellular] voice local ringback sub=%u active=%d\n", sub, active ? 1 : 0);
}

void voiceEarlyMedia(void *, uint64_t, unsigned sub, uint32_t vsid, bool active)
{
    gVoiceEvents++;
    printf("[cellular] voice early media sub=%u vsid=0x%x active=%d\n", sub, vsid, active ? 1 : 0);
}

void voiceGrant(void *, uint64_t, unsigned sub, uint32_t vsid)
{
    gVoiceEvents++;
    printf("[cellular] voice call grant sub=%u vsid=0x%x\n", sub, vsid);
    __atomic_store_n(&gNxVoiceState, 1u, __ATOMIC_RELAXED);
}

void voiceEnd(void *)
{
    gVoiceEvents++;
    __atomic_store_n(&gNxVoiceState, 0u, __ATOMIC_RELAXED);
}

/* ---- persistent diagnostics ---- */
extern "C" volatile int32_t native_ipa_domain[12];
extern "C" volatile int32_t native_ipa_dma[12];
extern "C" volatile int32_t native_ipa_ap[16];
extern "C" volatile int32_t native_ipa_gsi[16];
extern "C" volatile int32_t native_ipa_init[20];
extern "C" volatile int32_t native_ipa_host[12];
extern "C" volatile int32_t native_ipa_complete[18];
extern "C" volatile int32_t native_ipa_config[12];
extern "C" volatile int32_t native_ipa_notify[12];
extern "C" volatile int32_t native_ipa_publish[12];
extern "C" volatile int32_t native_xigua_uim[12];
extern "C" volatile int32_t native_xigua_nas[16];
extern "C" volatile int32_t native_xigua_nas2[16];
extern "C" volatile int32_t native_xigua_nas_routes[2][12];
extern "C" volatile uint32_t native_xigua_dds[24];
extern "C" volatile uint32_t native_xigua_control[20];
extern "C" volatile int32_t native_xigua_service[28];
extern "C" volatile int32_t native_xigua_ct[8];
extern "C" volatile int32_t native_xigua_wds[32];
extern "C" volatile int32_t native_xigua_link[32];
extern "C" volatile uint32_t native_xigua_recovery[16];
extern "C" volatile uint32_t native_xigua_wan[32];
extern "C" volatile int32_t native_xigua_dcm[20];
extern "C" volatile int32_t native_xigua_ims[36];
extern "C" volatile int32_t native_radio_status[4][8];
extern "C" volatile uint32_t native_xigua_publication[8];
extern "C" unsigned int nx_cellular_identity, nx_cellular_identity_hits;
extern "C" void nx_abm_snapshot(uint32_t *);
extern "C" volatile int32_t native_radio_online[3];
extern "C" volatile int32_t native_xigua_sim_slots[48];
extern "C" volatile int32_t native_xigua_reinsert[16];
extern "C" volatile int32_t native_xigua_mg[8];

static unsigned deviceTreeBasebandMatches()
{
    IORegistryEntry *entry = IORegistryEntry::fromPath("/baseband", gIODTPlane);
    if (!entry) return 0;
    entry->release();
    return 1;
}

static const char *diagString(OSDictionary *diag, const char *key)
{
    auto *value = OSDynamicCast(OSString, diag->getObject(key));
    return value ? value->getCStringNoCopy() : "-";
}

static int diagNumber(OSDictionary *diag, const char *key)
{
    auto *value = OSDynamicCast(OSNumber, diag->getObject(key));
    return value ? int32_t(value->unsigned32BitValue()) : -1;
}

static void checkpointSdx70Diag()
{
    OSDictionary *matching = IOService::serviceMatching("AppleBaseband");
    if (!matching) return;
    IOService *service = IOService::copyMatchingService(matching);
    matching->release();
    if (!service) return;
    OSObject *snapshot = service->copyProperty("Sdx70Diag");
    service->release();
    if (auto *diag = OSDynamicCast(OSDictionary, snapshot)) {
        char line[768];
        snprintf(line, sizeof(line),
                 "sdx70diag: gw=%x/%x c0=%s c1=%s prov=%s dms=%d/%d/%d/%d skip=%s "
                 "online=%s rmtfs=%s tftp=%s hit/miss=%d/%d wan=%s",
                 unsigned(diagNumber(diag, "gw0_idx")), unsigned(diagNumber(diag, "gw1_idx")),
                 diagString(diag, "c0"), diagString(diag, "c1"), diagString(diag, "uim_prov"),
                 diagNumber(diag, "dms_mode"), diagNumber(diag, "dms_off_reason"),
                 diagNumber(diag, "dms_hw_restricted"), diagNumber(diag, "dms_rc"),
                 diagString(diag, "radio_skip_reason"), diagString(diag, "online"),
                 diagString(diag, "rmtfs"), diagString(diag, "tftp_ops"),
                 diagNumber(diag, "tftp_hits"), diagNumber(diag, "tftp_misses"), diagString(diag, "wan"));
        cellCk(line);
    }
    if (snapshot) snapshot->release();
}

static unsigned matchedBasebandServices()
{
    const char *classes[] = {"AppleBaseband", "AppleBasebandPCIControl",
        "AppleBasebandPCIMAVControl", "AppleBasebandPCIBHIInterface",
        "AppleBasebandPCIMHIInterface", "AppleBasebandPCIMAVPDPManager", "AppleIPAppender"};
    unsigned mask = 0;
    for (unsigned i = 0; i < sizeof(classes) / sizeof(classes[0]); ++i) {
        OSDictionary *dict = IOService::serviceMatching(classes[i]);
        if (!dict) continue;
        IOService *match = IOService::copyMatchingService(dict);
        dict->release();
        if (match) {
            mask |= 1u << i;
            match->release();
        }
    }
    return mask;
}

void cellularMonitorThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "nx729j-cellmon");
    uint32_t lastSeq = 0, lastStage = ~0u, lastErr = ~0u, lastGlink = ~0u;
    uint32_t lastServers = ~0u, lastIpa = ~0u;
    int lastWorker = -2;
    char lastCellNet[512] = {};
    char lastCellWds[512] = {};
    uint64_t startMs = nowMs(), lastReportMs = 0;
    unsigned matched = 0, dtmatch = 0;
    const char *firstFailure = "-";
    int firstFailureRc = 0;
    for (;;) {
        IOSleep(2000);
        const uint32_t seq = __atomic_load_n(&gCellStageSeq, __ATOMIC_ACQUIRE);
        const int stage = __atomic_load_n(&native_sdx70_boot_stats[0], __ATOMIC_ACQUIRE);
        const int err = __atomic_load_n(&native_sdx70_boot_stats[1], __ATOMIC_ACQUIRE);
        const int glink = __atomic_load_n(&native_sdx70_boot_stats[11], __ATOMIC_ACQUIRE);
        const int servers = __atomic_load_n(&native_sdx70_boot_stats[12], __ATOMIC_ACQUIRE);
        const int ipa = __atomic_load_n(&native_sdx70_boot_stats[13], __ATOMIC_ACQUIRE);
        const int worker = __atomic_load_n(&gWorkerStartRc, __ATOMIC_ACQUIRE);
        const char *crash = modemCrashReason();
        if (!firstFailureRc) {
            const int onlineRc = native_radio_online[2];
            const int provisionRc = native_xigua_reinsert[7];
            if (worker && worker != -EINPROGRESS) {
                firstFailure = "board";
                firstFailureRc = worker;
            } else if (err) {
                firstFailure = "mpss";
                firstFailureRc = err;
            } else if (native_xigua_reinsert[5] && provisionRc && provisionRc != -EINPROGRESS) {
                firstFailure = "uim2";
                firstFailureRc = provisionRc;
            } else if (native_radio_online[1] && onlineRc && onlineRc != -3) {
                firstFailure = "online";
                firstFailureRc = onlineRc;
            }
        }
        if ((uint32_t)stage != lastStage || (uint32_t)err != lastErr ||
            (uint32_t)glink != lastGlink || (uint32_t)servers != lastServers ||
            (uint32_t)ipa != lastIpa || worker != lastWorker) {
            char stageName[128];
            snprintf(stageName, sizeof stageName,
                     "cellular: sdx70 stage=%d err=%d worker=%d dsm=%d rmtfs=%d dtb=%d/%d modem=%d/%d ipaFw=%d smp2p=%x glink=%d servers=%d ipa=%d gsi=%x bb=%d uim=%x/%x/%x",
                     stage, err, worker, native_sdx70_boot_stats[2], native_sdx70_boot_stats[3],
                     native_sdx70_boot_stats[4], native_sdx70_boot_stats[5],
                     native_sdx70_boot_stats[6], native_sdx70_boot_stats[7], native_sdx70_boot_stats[8],
                     (unsigned)native_sdx70_boot_stats[10], glink, servers, ipa, native_sdx70_boot_stats[14],
                     native_sdx70_boot_stats[15], native_xigua_uim[3], native_xigua_uim[5], native_xigua_uim[6]);
            cellCk(stageName);
            lastStage = (uint32_t)stage; lastErr = (uint32_t)err; lastGlink = (uint32_t)glink;
            lastServers = (uint32_t)servers; lastIpa = (uint32_t)ipa; lastWorker = worker;
        }
        char ck[2048];
        snprintf(ck, sizeof ck,
                 "cellmon: uptime_s=%llu step=%u ms=%d stage=%d err=%d we=%d worker=%d/%d dsm=%d rmtfs=%d dtb=%d/%d mod=%d/%d ipafw=%d "
                 "qmp=%d/%x smp=%x glink=%d qrtr=%d ipa=%d/%d/%d/%d/%d host=%d/%d dma=%d/%x init=%d/%d/%d "
                 "ipan=%d/%d/%d/%d ipap=%d/%d/%d "
                 "ctl=%x/%x/%x svc=%d/%d/%d/%d ag=%d/%d/%d/%d/%d ct=%d/%x/%x/%x "
                 "uim=%d/%d/%d/%d/%d/%d/%d/%d nas=%x/%x/%x wds=%x/%x/%x wan=%x/%x/%x radio=%d/%d/%d/%d online=%d/%d/%d "
                 "sim=%x/%x/%x/%x bbfw=%d/%d/%d/%d/%d pub=%u/%u/%u/%u dt=%u "
                 "match=%x bbopen=%u mg=%d/%d/%08x%08x/%08x%08x/%x/%x present=%x ready=%x "
                 "slot1=%d/%d/%d/%d/%d/%d/%d/%d/%d/%d slot2=%d/%d/%d/%d/%d/%d/%d/%d/%d/%d "
                 "pw=%d/%d/%d/%d/%d/%d/%d/%d "
                 "r0=%d/%d/%d/%d/%d/%d/%d r1=%d/%d/%d/%d/%d/%d/%d "
                 "nas2=%x/%d/%d/%d/%d dds=%u/%u/%u/%u rfsbytes=%u/%u/%u/%u "
                 "first=%s/%d ipcc=%u rsc=%u wdog=%u voices=%u crash=%s ping=%u "
                 "aread=%d aerr=%d agen=%d awd=%d aatt=%d aprobe=%d aprim=%d asvc=%d adns=%d asrc=%d ahttp=%d aver=%d cfg_gen=%u",
                 (unsigned long long)((nowMs() - startMs) / 1000ull), seq - lastSeq,
                 (int)(nowMs() - startMs), stage, err,
                 __atomic_load_n(&gWorkerStarted, __ATOMIC_ACQUIRE) ? 1 : 0,
                 worker == 0 ? 1 : 0, worker,
                 native_sdx70_boot_stats[2], native_sdx70_boot_stats[3],
                 native_sdx70_boot_stats[4], native_sdx70_boot_stats[5],
                 native_sdx70_boot_stats[6], native_sdx70_boot_stats[7], native_sdx70_boot_stats[8],
                 native_sdx70_boot_stats[9], native_sdx70_boot_stats[10],
                 (unsigned)native_sdx70_boot_stats[10], glink, servers, ipa,
                 native_ipa_complete[0], native_ipa_complete[1], native_ipa_complete[2], native_ipa_complete[17],
                 native_ipa_host[1], native_ipa_host[0], native_ipa_dma[0], (unsigned)native_ipa_dma[6],
                 native_ipa_init[0], native_ipa_config[0], native_ipa_notify[0],
                 native_ipa_notify[0], native_ipa_notify[1], native_ipa_notify[6], native_ipa_notify[7],
                 native_ipa_publish[0], native_ipa_publish[1], native_ipa_publish[2],
                 native_xigua_control[10], native_xigua_control[11], native_xigua_control[18],
                 native_xigua_service[0], native_xigua_service[1], native_xigua_service[7], native_xigua_service[11],
                 native_xigua_service[9], native_xigua_service[13], native_xigua_service[25], native_xigua_service[20],
                 native_xigua_service[26],
                 native_xigua_ct[0], (unsigned)native_xigua_ct[1], (unsigned)native_xigua_ct[2], (unsigned)native_xigua_ct[4],
                 native_xigua_uim[3], native_xigua_uim[4], native_xigua_uim[5], native_xigua_uim[6],
                 native_xigua_uim[7], native_xigua_uim[8], native_xigua_uim[9], native_xigua_uim[10],
                 native_xigua_nas[3], native_xigua_nas[15], native_xigua_nas[4],
                 native_xigua_wds[1], native_xigua_wds[24], native_xigua_wds[25],
                 native_xigua_wan[0], native_xigua_wan[14], native_xigua_wan[16],
                 native_radio_status[0][2], native_radio_status[1][2], native_radio_status[2][2], native_radio_status[3][2],
                 native_radio_online[1], native_radio_online[2], native_radio_online[0],
                 native_xigua_sim_slots[2], native_xigua_sim_slots[3], native_xigua_sim_slots[4], native_xigua_sim_slots[5],
                 native_xigua_bbfw[0], native_xigua_bbfw[1], native_xigua_bbfw[4], native_xigua_bbfw[5], native_xigua_bbfw[7],
                 __atomic_load_n(&native_xigua_publication[0], __ATOMIC_RELAXED),
                 __atomic_load_n(&native_xigua_publication[1], __ATOMIC_RELAXED),
                 __atomic_load_n(&native_xigua_publication[2], __ATOMIC_RELAXED),
                 __atomic_load_n(&native_xigua_publication[3], __ATOMIC_RELAXED),
                 dtmatch, matched, __atomic_load_n(&native_xigua_publication[4], __ATOMIC_RELAXED),
                 native_xigua_mg[0], native_xigua_mg[1],
                 (unsigned)native_xigua_mg[2], (unsigned)native_xigua_mg[3],
                 (unsigned)native_xigua_mg[4], (unsigned)native_xigua_mg[5],
                 (unsigned)native_xigua_mg[6], (unsigned)native_xigua_mg[7],
                 native_xigua_sim_slots[10], native_xigua_sim_slots[11],
                 native_xigua_sim_slots[12], native_xigua_sim_slots[13], native_xigua_sim_slots[14],
                 native_xigua_sim_slots[15], native_xigua_sim_slots[16], native_xigua_sim_slots[17],
                 native_xigua_sim_slots[18], native_xigua_sim_slots[19], native_xigua_sim_slots[20],
                 native_xigua_sim_slots[21],
                 native_xigua_sim_slots[22], native_xigua_sim_slots[23], native_xigua_sim_slots[24],
                 native_xigua_sim_slots[25], native_xigua_sim_slots[26], native_xigua_sim_slots[27],
                 native_xigua_sim_slots[28], native_xigua_sim_slots[29], native_xigua_sim_slots[30],
                 native_xigua_sim_slots[31],
                 __atomic_load_n(&native_sdx70_power_stats[0], __ATOMIC_RELAXED),
                 __atomic_load_n(&native_sdx70_power_stats[1], __ATOMIC_RELAXED),
                 __atomic_load_n(&native_sdx70_power_stats[2], __ATOMIC_RELAXED),
                 __atomic_load_n(&native_sdx70_power_stats[3], __ATOMIC_RELAXED),
                 __atomic_load_n(&native_sdx70_power_stats[4], __ATOMIC_RELAXED),
                 __atomic_load_n(&native_sdx70_power_stats[5], __ATOMIC_RELAXED),
                 __atomic_load_n(&native_sdx70_power_stats[6], __ATOMIC_RELAXED),
                 __atomic_load_n(&native_sdx70_power_stats[7], __ATOMIC_RELAXED),
                 native_radio_status[0][1], native_radio_status[0][2], native_radio_status[0][3],
                 native_radio_status[0][4], native_radio_status[0][5], native_radio_status[0][6], native_radio_status[0][7],
                 native_radio_status[1][1], native_radio_status[1][2], native_radio_status[1][3],
                 native_radio_status[1][4], native_radio_status[1][5], native_radio_status[1][6], native_radio_status[1][7],
                 unsigned(native_xigua_nas_routes[1][0]), native_xigua_nas2[3],
                 native_xigua_nas2[7], native_xigua_nas2[8], native_xigua_nas_routes[1][6],
                 native_xigua_dds[8], native_xigua_dds[3], native_xigua_dds[4], native_xigua_dds[13],
                 __atomic_load_n(&gRmtfsLoadedBytes[0], __ATOMIC_RELAXED),
                 __atomic_load_n(&gRmtfsLoadedBytes[1], __ATOMIC_RELAXED),
                 __atomic_load_n(&gRmtfsLoadedBytes[2], __ATOMIC_RELAXED),
                 __atomic_load_n(&gRmtfsLoadedBytes[3], __ATOMIC_RELAXED),
                 firstFailure, firstFailureRc,
                 __atomic_load_n(&gIpccIrqs, __ATOMIC_RELAXED), __atomic_load_n(&gRscIrqs, __ATOMIC_RELAXED),
                 __atomic_load_n(&gWdogIrqs, __ATOMIC_RELAXED), __atomic_load_n(&gVoiceEvents, __ATOMIC_RELAXED),
                 crash && crash[0] ? crash : "-", __atomic_add_fetch(&gMonitorPings, 1u, __ATOMIC_RELAXED),
                 native_xigua_service[5], native_xigua_service[6], native_xigua_service[8],
                 native_xigua_service[17], native_xigua_service[18], native_xigua_service[19],
                 native_xigua_service[14], native_xigua_service[15], native_xigua_service[16],
                 native_xigua_service[21], native_xigua_service[22], native_xigua_service[25],
                 native_xigua_service[2]);
        lastSeq = seq;
        if (&boot_log_checkpoint) boot_log_checkpoint(ck);
        {
            MarbleCellConfig netCfg = {};
            marble_cell_config_snapshot(&netCfg);
            char netBody[512];
            snprintf(netBody, sizeof netBody,
                     "ver=%d config_error=%d active=%d gen=%d if_ok=%d "
                     "store=%d posted=%d post_error=%d readback=%d primary=%d svc_primary=%d dns_match=%d "
                     "probe=%d resolved=%d src_match=%d http_ok=%d verified=%d sys_err=%d "
                     "attempts=%d withdrawals=%d last_wake=%d "
                     "cfg_gen=%u cfg_active=%u index=%u mtu=%u "
                     "addr=%u.%u.%u.%u mask=%u.%u.%u.%u gw=%u.%u.%u.%u dns1=%u.%u.%u.%u dns2=%u.%u.%u.%u",
                     native_xigua_service[4], native_xigua_service[6],
                     native_xigua_service[7], native_xigua_service[8], native_xigua_service[9],
                     native_xigua_service[10], native_xigua_service[11], native_xigua_service[12],
                     native_xigua_service[13], native_xigua_service[14], native_xigua_service[15],
                     native_xigua_service[16], native_xigua_service[19], native_xigua_service[20],
                     native_xigua_service[21], native_xigua_service[22], native_xigua_service[25],
                     native_xigua_service[26], native_xigua_service[18], native_xigua_service[17],
                     native_xigua_service[27],
                     netCfg.generation, netCfg.active, netCfg.index, netCfg.mtu,
                     (netCfg.address >> 24) & 0xffu, (netCfg.address >> 16) & 0xffu,
                     (netCfg.address >> 8) & 0xffu, netCfg.address & 0xffu,
                     (netCfg.mask >> 24) & 0xffu, (netCfg.mask >> 16) & 0xffu,
                     (netCfg.mask >> 8) & 0xffu, netCfg.mask & 0xffu,
                     (netCfg.gateway >> 24) & 0xffu, (netCfg.gateway >> 16) & 0xffu,
                     (netCfg.gateway >> 8) & 0xffu, netCfg.gateway & 0xffu,
                     (netCfg.dns1 >> 24) & 0xffu, (netCfg.dns1 >> 16) & 0xffu,
                     (netCfg.dns1 >> 8) & 0xffu, netCfg.dns1 & 0xffu,
                     (netCfg.dns2 >> 24) & 0xffu, (netCfg.dns2 >> 16) & 0xffu,
                     (netCfg.dns2 >> 8) & 0xffu, netCfg.dns2 & 0xffu);
            if (strcmp(netBody, lastCellNet) != 0) {
                const unsigned long long up = (unsigned long long)((nowMs() - startMs) / 1000ull);
                char netLine[640];
                snprintf(netLine, sizeof netLine, "cellnet: uptime_s=%llu reads=%d %s",
                         up, native_xigua_service[5], netBody);
                if (&boot_log_checkpoint) boot_log_checkpoint(netLine);
                printf("COACHZ cellnet: uptime_s=%llu reads=%d %s\n",
                       up, native_xigua_service[5], netBody);
                strlcpy(lastCellNet, netBody, sizeof lastCellNet);
            }
        }
        {
            char wdsBody[512];
            snprintf(wdsBody, sizeof wdsBody,
                     "phase=%d bound=%d conn=%d ready=%d failed=%d closing=%d closed=%d handle=%d "
                     "stopped=%d stop_attempted=%d retries=%d err=%d result=%d checks=%d settings=%x ifindex=%d "
                     "reason=%u ind=%u/%u restarts=%u reopens=%u cookie=%x:%x current=%x:%x closed_ms=%u live=%u "
                     "link=%d/%d/%d dns=%d/%d/%d tcp=%d/%d http=%d wan=%d/%d verified=%d withdrawals=%d svc=%d/%d",
                     native_xigua_wds[4], native_xigua_wds[9], native_xigua_wds[11], native_xigua_wds[19],
                     native_xigua_wds[30], native_xigua_wds[31], native_xigua_wds[22], native_xigua_wds[12],
                     native_xigua_wds[28], native_xigua_wds[29], native_xigua_wds[23], native_xigua_wds[13],
                     native_xigua_wds[21], native_xigua_wds[24], (unsigned)native_xigua_wds[17], native_xigua_wds[25],
                     native_xigua_recovery[4], native_xigua_recovery[5], native_xigua_recovery[6],
                     native_xigua_recovery[7], native_xigua_recovery[8], native_xigua_recovery[10],
                     native_xigua_recovery[9], native_xigua_recovery[12], native_xigua_recovery[11],
                     native_xigua_recovery[13], native_xigua_recovery[14],
                     native_xigua_link[1], native_xigua_link[2], native_xigua_link[3],
                     native_xigua_link[9], native_xigua_link[12], native_xigua_link[11],
                     native_xigua_link[14], native_xigua_link[16], native_xigua_link[17],
                     native_xigua_link[18], native_xigua_link[19], native_xigua_link[20],
                     native_xigua_link[26], native_xigua_service[0], native_xigua_service[1]);
            if (strcmp(wdsBody, lastCellWds) != 0) {
                char wdsLine[576];
                snprintf(wdsLine, sizeof wdsLine, "cellwds: uptime_s=%llu %s",
                         (unsigned long long)((nowMs() - startMs) / 1000ull), wdsBody);
                if (&boot_log_checkpoint) boot_log_checkpoint(wdsLine);
                strlcpy(lastCellWds, wdsBody, sizeof lastCellWds);
            }
        }
        const uint64_t elapsed = nowMs() - startMs;
        if (__atomic_load_n(&gWorkerStarted, __ATOMIC_ACQUIRE) && elapsed >= lastReportMs + 20000ull) {
            lastReportMs = elapsed;
            uint32_t pbl[6];
            nx_abm_snapshot(pbl);
            snprintf(ck, sizeof ck,
                "cellabm: identity=%u hits=%x archive=%d/%d/%d chosen=%d pbl=open:%u reg:%u image:%u hello:%u transfer:%u fail:%u power=req:%u phase:%u sets:%u err:%u ct_selected=%d wds=phase:%d sub:%d conn:%d err:%d end:%d reason:%d/%d ready:%d rc:%d",
                __atomic_load_n(&nx_cellular_identity, __ATOMIC_ACQUIRE),
                __atomic_load_n(&nx_cellular_identity_hits, __ATOMIC_RELAXED),
                native_xigua_bbfw[2], native_xigua_bbfw[3], native_xigua_bbfw[4], native_xigua_bbfw[6],
                pbl[0],pbl[1],pbl[2],pbl[3],pbl[4],pbl[5],
                native_xigua_control[6],native_xigua_control[7],native_xigua_control[8],native_xigua_control[9],
                native_xigua_ct[3],native_xigua_wds[4],native_xigua_wds[9],native_xigua_wds[11],
                native_xigua_wds[13],native_xigua_wds[14],native_xigua_wds[15],native_xigua_wds[16],
                native_xigua_wds[19],native_xigua_wds[21]);
            if (&boot_log_checkpoint) boot_log_checkpoint(ck);
            const bool published = __atomic_load_n(&native_xigua_publication[0], __ATOMIC_ACQUIRE);
            if (published && matched != 0x7fu)
                matched = matchedBasebandServices();
            if (!dtmatch)
                dtmatch = deviceTreeBasebandMatches();
            coachz_baseband_report((unsigned)(elapsed / 1000ull));
            checkpointSdx70Diag();
        }
    }
}

/* The board coordinator waits for ADSP's shared GIC handlers, attaches the
 * modem watchdog line, prepares the RAM-backed RMTFS storage, then starts the
 * upstream worker exactly once.  No second modem PAS/IPA state machine runs. */
void cellularThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "nx729j-sdx70");
    printf("[cellular] starting (sheng-cellular): upstream QcomSdx70Baseband + NX729J hardware adapter\n");
    cellCk("cellular: coordinator enter");

    /* AdspProbe may spend up to ~2 min bringing the DSP firmware and UFS up
     * before attaching its shared GIC handlers; do not disable cellular early. */
    for (unsigned waited = 0; waited < 180000u; waited += 100u) {
        if (sheng_adsp_shared_irq_ready()) break;
        IOSleep(100);
    }
    if (!sheng_adsp_shared_irq_ready()) {
        printf("[cellular] shared ADSP IPCC/RSC handlers are not attached (requires adsp=2); stopping\n");
        cellCk("cellular: adsp NOT ready");
        return;
    }
    cellCk("cellular: adsp ready");

    if (armcpu_spi_attach) {
        const int attachRc = armcpu_spi_attach(32u + kNxModemWatchdogSpi, false, modemWatchdog, nullptr, nullptr, nullptr);
        if (attachRc) printf("[cellular] modem watchdog SPI %u attach failed: %d\n", kNxModemWatchdogSpi, attachRc);
        else printf("[cellular] modem watchdog SPI %u attached\n", kNxModemWatchdogSpi);
        cellCk(attachRc ? "cellular: watchdog attach failed" : "cellular: watchdog attached");
    }

    if (!prepareRmtfs()) {
        releaseRmtfsPartitions();
        __atomic_store_n(&gWorkerStartRc, -EIO, __ATOMIC_RELEASE);
        cellCk("cellular: RMTFS preload or shared mapping failed");
        return;
    }

    qcom_sdx70_config cfg = {};
    cfg.rmtfs.context = nullptr;
    cfg.rmtfs.shared_phys = gRmtfsSharedPhys;
    cfg.rmtfs.shared_size = gRmtfsSharedBytes;
    cfg.rmtfs.shared_virt = gRmtfsShared;
    cfg.rmtfs.open_file = boardRmtfsOpen;
    cfg.rmtfs.read_sectors = boardRmtfsRead;
    cfg.rmtfs.write_sectors = boardRmtfsWrite;
    cfg.rmtfs.close_file = boardRmtfsClose;
    cfg.tftp.context = nullptr;
    cfg.tftp.stat_file = boardTftpStat;
    cfg.tftp.read_file = boardTftpRead;
    cfg.tftp.write_file = boardTftpWrite;
    cfg.tftp.unlink_file = boardTftpUnlink;
    cfg.fw.context = nullptr;
    cfg.fw.read_file = boardFwReadFile;
    cfg.fw.stat_file = boardFwStatFile;
    cfg.fw.read_range = boardFwReadRange;
    cfg.smmu.context = nullptr;
    cfg.smmu.lock = boardSmmuLock;
    cfg.smmu.unlock = boardSmmuUnlock;
    cfg.smmu_output_bits = 0;
    cfg.cbs_chip_id = kNxMav24ChipId;
    cfg.enable_ims_sim2 = true;
    cfg.enable_wan = true;
    cfg.voice.context = nullptr;
    cfg.voice.on_local_ringback = voiceLocalRingback;
    cfg.voice.on_early_media = voiceEarlyMedia;
    cfg.voice.on_call_grant = voiceGrant;
    cfg.voice.on_call_end = voiceEnd;

    const int startRc = qcom_sdx70_start(&cfg);
    __atomic_store_n(&gWorkerStartRc, startRc, __ATOMIC_RELEASE);
    __atomic_store_n(&gWorkerStarted, startRc == 0, __ATOMIC_RELEASE);
    printf("[cellular] upstream QcomSdx70Baseband worker start: %d (mav24 chip 0x%x, rmtfs %s, fw ready)\n",
           startRc, kNxMav24ChipId, gRmtfsReady ? "ready" : "unavailable");
    cellCk(startRc ? "cellular: sdx70 start failed" : "cellular: sdx70 worker started");
}

} // namespace

extern "C" void nx729j_cellular_probe(void)
{
    unsigned mode = 0;
    if (!PE_parse_boot_argn("sheng-cellular", &mode, sizeof mode) || !mode) return;
    if (__atomic_exchange_n(&gProbeStarted, true, __ATOMIC_ACQ_REL)) return;
    cellCk("cellular: probe enter");

    ShengSharedIrqOps hooks = {sharedIpcc, sharedRsc, nullptr};
    if (sheng_adsp_shared_irq_register(&hooks)) {
        printf("[cellular] shared IRQ registration failed; cellular stays off\n");
        cellCk("cellular: irq hooks failed");
        __atomic_store_n(&gProbeStarted, false, __ATOMIC_RELEASE);
        return;
    }
    cellCk("cellular: irq hooks ok");

    unsigned baseband = 0;
    if ((mode & 2u) || (PE_parse_boot_argn("sheng-cellular-baseband", &baseband, sizeof baseband) && baseband))
        publishChosenBaseband();
    cellCk("cellular: baseband meta done");

    thread_t monitor = nullptr;
    if (kernel_thread_start(cellularMonitorThread, nullptr, &monitor) == KERN_SUCCESS)
        thread_deallocate(monitor);
    else
        printf("[cellular] monitor thread start failed\n");

    thread_t thread = nullptr;
    if (kernel_thread_start(cellularThread, nullptr, &thread) != KERN_SUCCESS) {
        printf("[cellular] coordinator thread start failed\n");
        cellCk("cellular: thread start failed");
        return;
    }
    thread_deallocate(thread);
    cellCk("cellular: thread spawned");
}
