/* SPDX-License-Identifier: GPL-2.0-only */
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <sys/errno.h>
#include "AppsSmmuLock.h"
#include "ArmSmmu4KMmio.h"
#include "Nx729jGn5Dma.h"
#include "Nx729jGn5Irq.h"

extern "C" int armcpu_spi_share(uint32_t, void (*)(void *), void *) __attribute__((weak_import));

/* As in Sheng VideoProbe, wire scattered frame pages and publish each
 * native 4K translation page independently of the XNU page size. */
struct NxGn5XnuPool {
    NxGn5Dma dma;
    ArmSmmu4KMmio window;
    int (*dispatch)(void *, NxCamBridge *);
    bool active;
    struct Page {
        IOBufferMemoryDescriptor *memory;
        uint64_t pa;
        volatile uint64_t *va;
    } tables[272]; // 8 x 64 MiB, plus unaligned edges, directories and root
    unsigned used;
};

namespace {
// apps-smmu@15000000: skip one global interrupt. Context SPIs are
// level-high and not consecutive. ArmCpu registrations are permanent.
constexpr uint16_t spi[] = {
    0x61,0x62,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x6b,0x6c,0x6d,0x6e,0x6f,0x70,
    0x71,0x72,0x73,0x74,0x75,0x76,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xbb,0xbc,0xbd,0xbe,
    0xbf,0xc0,0x13b,0x13c,0x13d,0x13e,0x13f,0x140,0x141,0x142,0x143,0x144,0x145,0x146,0x147,0x148,
    0x149,0x14a,0x14b,0x14c,0x14d,0x14e,0x14f,0x150,0x151,0x152,0x153,0x154,0x155,0x156,0x157,0x158,
    0x159,0x18b,0x18c,0x18d,0x18e,0x18f,0x190,0x191,0x192,0x193,0x194,0x195,0x196,0x197,0x198,0x199,
    0x1a2,0x1a3,0x19c,0x1a5,0x2c2,0x1a7,0x1a8,0x1a9,0x2b1,0x2b2,0x2b3,0x2b4,0x2b5,0x2b6,0x2b7,0x2b8
};
struct FaultSlot { NxGn5XnuPool *owner; unsigned readers; bool registered; };
FaultSlot slots[sizeof(spi)/sizeof(spi[0])];
NxGn5XnuPool *worker;

void faultIrq(void *arg)
{
    auto *slot = static_cast<FaultSlot *>(arg);
    __atomic_add_fetch(&slot->readers, 1, __ATOMIC_SEQ_CST);
    auto *p = __atomic_load_n(&slot->owner, __ATOMIC_SEQ_CST);
    if (p) {
        auto &d = p->dma;
        auto &r = d.ops.routes;
        uint32_t fsr = r.read(r.context, d.cb + 0x58);
        if (fsr & 0xc00001feu) {
            __atomic_fetch_or(&d.fault_status, fsr, __ATOMIC_RELEASE);
            r.write(r.context, d.cb + 0x58, fsr);
            nx_gn5_irq_kick();
        }
    }
    __atomic_sub_fetch(&slot->readers, 1, __ATOMIC_SEQ_CST);
}

int handler(void *ctx, unsigned bank, bool install)
{
    if (bank >= sizeof(spi)/sizeof(spi[0]) || !armcpu_spi_share) return -ENOTSUP;
    auto &slot = slots[bank];
    if (install) {
        if (__atomic_load_n(&slot.owner, __ATOMIC_SEQ_CST)) return -EBUSY;
        if (!slot.registered) {
            int rc = armcpu_spi_share(32 + spi[bank], faultIrq, &slot);
            if (rc) return rc;
            slot.registered=true;
        }
        __atomic_store_n(&slot.owner, static_cast<NxGn5XnuPool *>(ctx), __ATOMIC_SEQ_CST);
    } else {
        __atomic_store_n(&slot.owner, nullptr, __ATOMIC_SEQ_CST);
        for (unsigned n = 0; __atomic_load_n(&slot.readers, __ATOMIC_SEQ_CST); ++n) {
            if (n == 1000) return -EBUSY;
            IODelay(1);
        }
    }
    return 0;
}

int dispatch(void *ctx, NxCamBridge *b)
{
    auto *p = __atomic_load_n(&worker, __ATOMIC_ACQUIRE);
    if (!p || __atomic_load_n(&p->dma.fault_status, __ATOMIC_ACQUIRE)) return -EIO;
    return p->dispatch(ctx, b);
}

void publish(const volatile void *start, size_t bytes, bool fromDevice=false)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = uintptr_t(4) << ((ctr >> 16) & 15);
    const uintptr_t va = reinterpret_cast<uintptr_t>(start);
    __asm__ volatile("dsb sy" ::: "memory");
    // QcomCamera e84684d: on DMA completion never write stale CPU lines back.
    for (uintptr_t p = va & ~(line - 1); p < va + bytes; p += line) {
        if (fromDevice) __asm__ volatile("dc ivac, %0" :: "r"(p) : "memory");
        else __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

int wire(void *, size_t size, void **handle, void **address)
{
    auto *m = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPageable, size, 16384);
    if (!m) return -ENOMEM;
    if (m->prepare() != kIOReturnSuccess) { m->release(); return -ENOMEM; }
    void *va = m->getBytesNoCopy();
    if (!va || (reinterpret_cast<uintptr_t>(va) & 4095)) {
        m->complete(); m->release(); return -EINVAL;
    }
    *address = va;
    *handle = m;
    return 0;
}

void unwire(void *, void *handle)
{
    auto *m = static_cast<IOBufferMemoryDescriptor *>(handle);
    m->complete();
    m->release();
}

uint64_t segment(void *, void *handle, size_t offset, size_t *bytes)
{
    IOByteCount length = 0;
    auto *m = static_cast<IOBufferMemoryDescriptor *>(handle);
    const auto pa = m->getPhysicalSegment(offset, &length, kIOMemoryMapperNone);
    *bytes = length;
    return pa;
}

int allocate(void *ctx, uint64_t *pa, volatile uint64_t **va)
{
    auto *p = static_cast<NxGn5XnuPool *>(ctx);
    if (p->used >= sizeof(p->tables)/sizeof(p->tables[0])) return 1;
    auto *m = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
        4096, (1ull << 36) - 4096);
    if (!m) return 1;
    if (m->prepare() != kIOReturnSuccess) { m->release(); return 1; }
    size_t size;
    *pa = segment(ctx, m, 0, &size);
    void *base = m->getBytesNoCopy();
    if (!*pa || (*pa & 4095) || *pa >= (1ull << 36) || size < 4096 || !base) {
        unwire(ctx, m);
        return 1;
    }
    bzero(base, 4096);
    publish(base, 4096);
    *va = static_cast<volatile uint64_t *>(base);
    p->tables[p->used++] = {m, *pa, *va};
    return 0;
}

volatile uint64_t *findPage(void *ctx, uint64_t pa)
{
    auto *p = static_cast<NxGn5XnuPool *>(ctx);
    for (unsigned i = 0; i < p->used; ++i)
        if (p->tables[i].pa == pa) return p->tables[i].va;
    return nullptr;
}

int overlaps(void *ctx, uint64_t pa, uint64_t bytes)
{
    auto *p = static_cast<NxGn5XnuPool *>(ctx);
    for (unsigned i = 0; i < p->used; ++i)
        if (p->tables[i].pa < pa + bytes && pa < p->tables[i].pa + 4096) return 1;
    return 0;
}

uint32_t readReg(void *ctx, uint32_t off)
{
    auto &io = static_cast<NxGn5XnuPool *>(ctx)->dma.ops.io;
    uint32_t value = UINT32_MAX;
    io.read32(io.cookie, off, &value);
    return value;
}

void writeReg(void *ctx, uint32_t off, uint32_t value)
{
    auto &io = static_cast<NxGn5XnuPool *>(ctx)->dma.ops.io;
    io.write32(io.cookie, off, value);
    io.barrier(io.cookie);
}
}

NxGn5Dma *nx_gn5_xnu_dma(NxGn5XnuPool *p) { return p ? &p->dma : nullptr; }

static int activate(NxGn5XnuPool *p)
{
    if (!p || p->active || !p->dma.domain.routed || !p->dma.session ||
        !p->dma.session->ops.dispatch) return -EINVAL;
    NxGn5XnuPool *expected = nullptr;
    if (!__atomic_compare_exchange_n(&worker, &expected, p, false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) return -EBUSY;
    auto *s = p->dma.session;
    p->dispatch = s->ops.dispatch;
    s->ops.dispatch = dispatch;
    p->active = true;
    return 0;
}

static void deactivate(NxGn5XnuPool *p)
{
    if (!p || !p->active) return;
    auto *s = p->dma.session;
    if (s) s->ops.dispatch = p->dispatch;
    if (__atomic_load_n(&worker, __ATOMIC_ACQUIRE) == p)
        __atomic_store_n(&worker, nullptr, __ATOMIC_RELEASE);
    p->active = false;
}

int nx_gn5_xnu_pool_activate(NxGn5XnuPool *p)
{
    return activate(p);
}

int nx_gn5_xnu_pool_close(NxGn5XnuPool **out)
{
    if (!out || !*out) return -EINVAL;
    auto *p = *out;
    deactivate(p);
    if (p->dma.session) {
        int rc = nx_gn5_dma_close(&p->dma);
        if (rc) return rc;
    }
    while (p->used) unwire(p, p->tables[--p->used].memory);
    IOFreeType(p, NxGn5XnuPool);
    *out = nullptr;
    return 0;
}

int nx_gn5_xnu_pool_run(NxGn5XnuPool *p)
{
    int rc = activate(p);
    if (rc) return rc;
    rc = nx_gn5_irq_run(p->dma.session);
    deactivate(p);
    return rc;
}

int nx_gn5_xnu_pool_open(NxGn5XnuPool **out, NxGn5Session *s, volatile void *window)
{
    if (!out || *out || !s || !window || !sm8550_apps_smmu_lock ||
        !sm8550_apps_smmu_unlock) return -EINVAL;
    auto *p = IOMallocType(NxGn5XnuPool);
    if (!p) return -ENOMEM;
    bzero(p, sizeof *p);
    p->window = {static_cast<volatile unsigned char *>(window), SM8550_APPS_SMMU_SIZE};
    NxGn5DmaOps o = {};
    if (ArmSmmu4KBindMmio(&p->window, &o.io) != ArmSmmu4KSuccess) {
        IOFreeType(p, NxGn5XnuPool);
        return -EINVAL;
    }
    o.ctx = p;
    o.lock = [](void *) { return sm8550_apps_smmu_lock() ? 0 : -EBUSY; };
    o.unlock = [](void *) { sm8550_apps_smmu_unlock(); };
    o.fault_handler = handler;
    o.routes = {p, readReg, writeReg};
    o.heap = {p, [](void *, size_t n) -> void * { return IOMallocData(n); },
              [](void *, void *ptr, size_t n) { IOFreeData(ptr, n); }};
    o.pages = {p, allocate, findPage, overlaps};
    o.visibility = {p, [](void *, volatile uint64_t *va, size_t n) { publish(va, n); return 0; }};
    o.wire = wire;
    o.unwire = unwire;
    o.segment = segment;
    o.sync = [](void *, void *va, size_t n, bool fromDevice) { publish(va, n, fromDevice); };
    *out = p;
    int rc = nx_gn5_dma_open(&p->dma, s, &o);
    if (rc && !p->dma.session) nx_gn5_xnu_pool_close(out);
    return rc;
}
