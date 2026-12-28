// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J Goodix GT9916R adaptation. Map/cache/GENI/clock/DMA helpers are reused
// from UniXNU-sheng TouchProbe.cpp at 1c0d977. Goodix wire resources are from
// ztemt/NX729J and the phone's recovery DT/dmesg. No firmware/flash writes.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "FuxiTapToWakeCore.h"
#include "AppsSmmuLock.h"
extern "C" {
#include "GeniSpi.h"
#include "Nx729jTouchBoard.h"
#include "SmmuBypass.h"
#include "QcomRpmh.h"
#include "Nx729jGoodixProtocol.h"
#include "TouchDiagExport.h"
char native_touch_rows[4][120], native_touch_trace[8][120];
volatile uint32_t native_touch_loop_step, native_touch_stage_req, native_touch_stage_done, native_touch_step,
 native_touch_frames, native_touch_valid, native_touch_contacts, native_touch_hid_reports;
volatile int native_touch_error, native_touch_last_x=-1, native_touch_last_y=-1;
volatile uint32_t native_touch_seq, native_touch_count;
volatile int native_touch_xs[12], native_touch_ys[12], native_touch_ids[12];
volatile int32_t native_touch_strokes[16][7], native_touch_extent[4]={0x7fffffff,-1,0x7fffffff,-1};
volatile uint32_t native_touch_stroke_count, native_touch_jitter[3], native_touch_hold[14], native_touch_irq_stats[4];
// New upstream shared diagnostics (BootDiagExport.c) expect these exports. NX Goodix keeps its own contact path and
// reports the frame counters/finger slots in this snapshot form; the raw matrix/reference stay zero because the
// Goodix protocol supplies complete contacts rather than Novatek delta frames.
struct sheng_touch_snapshot native_touch_snapshot;
volatile uint32_t native_touch_snapshot_request, native_touch_snapshot_seq;
volatile uint32_t native_touch_wake_diag[6];
}
extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
// Existing board button path (Consumer Power key through the dedicated HID service).
extern "C" bool sheng_buttons_press(uint32_t mask, uint32_t ms) __attribute__((weak_import));
namespace {
struct Region {OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0;};

bool mapRegion(uint64_t phys, uint64_t length, Region &region) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress()) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

// The serial engine's DMA master reads and writes two 64 KiB buffers. The apps SMMU is firmware-managed; the stream gets the
// same pass-through mapping the UFS driver uses, so the engine addresses physical memory. Caches are maintained explicitly:
// the DT marks the wrapper dma-coherent, but whether bypass traffic snoops is not assumed.
constexpr size_t kDmaBytes = 64 * 1024;
void cacheRange(void *p, size_t len, int op) {   // 0 clean, 1 clean+invalidate, 2 invalidate
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t line = 4u << ((ctr >> 16) & 15);
    uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1), end = reinterpret_cast<uintptr_t>(p) + len;
    for (; a < end; a += line) {
        if (op == 0) __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
        else if (op == 1) __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
        else __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
void dmaClean(void *, void *p, size_t len) {cacheRange(p, len, 0);}
void dmaCleanInval(void *, void *p, size_t len) {cacheRange(p, len, 1);}
void dmaInval(void *, void *p, size_t len) {cacheRange(p, len, 2);}
uint32_t smmuRd(void *ctx, unsigned o) {return rd32(reinterpret_cast<uintptr_t>(ctx), o);}
void smmuWr(void *ctx, unsigned o, uint32_t v) {wr32(reinterpret_cast<uintptr_t>(ctx), o, v);}
int smmuErrorCode(const char *e) {
    static const char *const names[] = {"SMMU AArch64 stage 1 unsupported", "DMA exceeds SMMU address width", "unsupported SMMU geometry",
        "conflicting stream mapping", "reserved context bank is not a bypass bank", "no free stream-match group",
        "SMMU bypass bank readback", "SMMU stream context readback", "SMMU stream mapping readback"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) if (strcmp(e, names[i]) == 0) return static_cast<int>(i) + 1;
    return 99;
}

uint32_t ioRd(void *ctx, uint32_t reg) {return rd32(reinterpret_cast<uintptr_t>(ctx), reg);}
void ioWr(void *ctx, uint32_t reg, uint32_t value) {wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);}
// The SPI core polls its status registers with a 1 us wait between reads. IODelay blocks the thread for even that (assert_wait_deadline and
// thread_block, one timer interrupt and two context switches per read; int-182: the touch thread was the busiest non-idle kernel thread
// at 0.17 core, its samples all in geni_spi_transfer's polls). A wait this short spins on the counter instead.
void ioDelayUs(void *, unsigned us) {
    if (us > 50) {IODelay(us); return;}
    uint64_t frequency = 0, start = 0, now = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(start));
    const uint64_t ticks = (frequency ? frequency : 19200000) * us / 1000000 + 1;
    do {__asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(now));} while (now - start < ticks);
}

struct Session {
 Region gccLow,gccS4,gccHalt,gccVote,tlmmIrq,tlmmSpi,wrapper,se,smmu,reset,iovdd;
 IOBufferMemoryDescriptor *dmaMem=nullptr; uint64_t dmaPhys=0;
 int smmuSlot=0,smmuBank=0,smmuErr=0;
 struct geni_spi spi={}; uint32_t vals[40]={};
 uint64_t levelHz[TB_DFS_LEVELS]={}; unsigned level=0,div=0; uint64_t actualHz=0;
 uint8_t tx[1100],rx[1100],frame[90],infoBytes[1024];
 NxGoodixInfo info={}; uint32_t errors=0;uint8_t version[28]={};
 uint32_t maxReadUs=0,maxSinkUs=0,activeGapUs=0; uint64_t previousReport=0;bool previousDown=false;
};
void fail(unsigned step,int code) {
 native_touch_step=step;native_touch_error=code?code:-1;
 snprintf(native_touch_rows[0],120,"NX GT9916R failed step=%u err=%d",step,native_touch_error);
 IOLog("NX729J Goodix failed step=%u error=%d\n",step,native_touch_error);
}
void rows(const Session &s) {
 snprintf(native_touch_rows[0],120,"NX GT9916R stage=%u/%u step=%u err=%d bus=%uHz",native_touch_stage_done,native_touch_stage_req,native_touch_step,native_touch_error,(unsigned)s.actualHz);
 snprintf(native_touch_rows[1],120,"NX touch event=%x cmd=%x valid=%u frames=%u bad=%u",s.info.event,s.info.command,native_touch_valid,native_touch_frames,s.errors);
 snprintf(native_touch_rows[2],120,"NX touch contacts=%u x=%d y=%d hid=%u",native_touch_contacts,native_touch_last_x,native_touch_last_y,native_touch_hid_reports);
 snprintf(native_touch_rows[3],120,"NX IRQ=%u events=%u rc=%x read-max=%uus sink-max=%uus down-gap-max=%uus",native_touch_irq_stats[0],native_touch_irq_stats[1],native_touch_irq_stats[3],s.maxReadUs,s.maxSinkUs,s.activeGapUs);
}
void mark(const Session &s,unsigned step) {native_touch_step=step;rows(s);}
bool snapshot(Session &s) {
    mark(s, 1);
    if (!mapRegion(TB_GCC_BASE + 0x0000, 0x1000, s.gccLow) || !mapRegion(TB_GCC_BASE + 0x18000, 0x1000, s.gccS4) ||
        !mapRegion(TB_GCC_BASE + 0x23000, 0x1000, s.gccHalt) || !mapRegion(TB_GCC_BASE + 0x52000, 0x1000, s.gccVote) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_IRQ), 0x1000, s.tlmmIrq) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_SPI_MISO), 4 * TB_GPIO_STRIDE, s.tlmmSpi)) {
        fail(1, -12);
        return false;
    }
    uint32_t *v = s.vals;
    v[0] = rd32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff);
    v[1] = rd32(s.gccHalt.va, TB_HALT_M_AHB & 0xfff);
    v[2] = rd32(s.gccHalt.va, TB_HALT_S_AHB & 0xfff);
    v[3] = rd32(s.gccHalt.va, TB_HALT_CORE & 0xfff);
    v[4] = rd32(s.gccHalt.va, TB_HALT_CORE_2X & 0xfff);
    v[5] = rd32(s.gccS4.va, TB_HALT_S4 & 0xfff);
    v[6] = rd32(s.gccLow.va, TB_GCC_GPLL0_MODE);
    v[7] = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_DFSR_CMD) & 0xfff);
    v[8] = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_CFG) & 0xfff);
    for (unsigned l = 0; l < TB_DFS_LEVELS; ++l) {
        uint32_t cfg = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_PERF_CFG(l)) & 0xfff);
        uint32_t m = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_PERF_M(l)) & 0xfff);
        uint32_t n = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_PERF_N(l)) & 0xfff);
        s.levelHz[l] = tb_dfs_level_hz(cfg, m, n);
        if (l < 4) s.vals[24 + l] = cfg;
    }
    for (unsigned i = 0; i < 4; ++i) v[9 + i] = rd32(s.tlmmSpi.va, i * TB_GPIO_STRIDE);
    v[13] = rd32(s.tlmmIrq.va, 4);
    return true;
}

bool enable(Session &s) {
    mark(s, 2);
    // GPLL0 feeds the DFS levels; vote for it (a shared vote, not an exclusive enable) and wait for lock.
    wr32(s.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff, rd32(s.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff) | 1u);
    for (unsigned i = 0; i < 10000 && !(rd32(s.gccLow.va, TB_GCC_GPLL0_MODE) & (1u << 31)); ++i) IODelay(10);
    s.vals[6] = rd32(s.gccLow.va, TB_GCC_GPLL0_MODE);
    wr32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff, rd32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff) | TB_VOTE_ALL);
    // Branches with hardware clock gating (bit 1) show CLK_OFF while idle and wake on access, so only a branch
    // without that bit must have CLK_OFF clear.
    auto running = [](uint32_t cbcr) {return !(cbcr & TB_CBCR_CLK_OFF) || (cbcr & 2u);};
    bool ok = false;
    for (unsigned i = 0; i < 2000 && !ok; ++i) {
        ok = running(rd32(s.gccHalt.va, TB_HALT_M_AHB & 0xfff)) && running(rd32(s.gccHalt.va, TB_HALT_S_AHB & 0xfff)) &&
             !(rd32(s.gccHalt.va, TB_HALT_CORE & 0xfff) & TB_CBCR_CLK_OFF) &&
             !(rd32(s.gccHalt.va, TB_HALT_CORE_2X & 0xfff) & TB_CBCR_CLK_OFF) &&
             !(rd32(s.gccS4.va, TB_HALT_S4 & 0xfff) & TB_CBCR_CLK_OFF);
        if (!ok) IODelay(10);
    }
    s.vals[0] = rd32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff);
    s.vals[1] = rd32(s.gccHalt.va, TB_HALT_M_AHB & 0xfff);
    s.vals[2] = rd32(s.gccHalt.va, TB_HALT_S_AHB & 0xfff);
    s.vals[3] = rd32(s.gccHalt.va, TB_HALT_CORE & 0xfff);
    s.vals[4] = rd32(s.gccHalt.va, TB_HALT_CORE_2X & 0xfff);
    s.vals[5] = rd32(s.gccS4.va, TB_HALT_S4 & 0xfff);
    if (!ok) {fail(2, -110); return false;}   // never touch the engine without running clocks
    const uint32_t cfg = tb_pin_cfg(TB_FUNC_QUP1_SE4, TB_DRIVE_6MA);
    for (unsigned i = 0; i < 4; ++i) wr32(s.tlmmSpi.va, i * TB_GPIO_STRIDE, cfg);
    for (unsigned i = 0; i < 4; ++i) s.vals[9 + i] = rd32(s.tlmmSpi.va, i * TB_GPIO_STRIDE);
    mark(s, 3);   // the next accesses touch the engine: if the page freezes here, the engine access hung
    if (!mapRegion(TB_QUP_WRAPPER_BASE, 0x2000, s.wrapper) || !mapRegion(TB_SE_BASE, TB_SE_SIZE, s.se)) {fail(3, -12); return false;}
    s.spi.se = (struct geni_io){reinterpret_cast<void *>(s.se.va), ioRd, ioWr, ioDelayUs};
    s.spi.wrapper = (struct geni_io){reinterpret_cast<void *>(s.wrapper.va), ioRd, ioWr, ioDelayUs};
    mark(s, 31);   // first engine register read
    int r = geni_spi_read_info(&s.spi);
    s.vals[14] = s.spi.info.qup_hw_version;
    s.vals[15] = s.spi.info.fw_revision;
    s.vals[16] = s.spi.info.if_disable;
    s.vals[17] = s.spi.info.hw_param0;
    if (r) {fail(3, r); return false;}
    return true;
}

bool prepareDma(Session &s) {
    mark(s, 41);
    s.dmaMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
                                                               2 * kDmaBytes, 0xfffffff000ULL);
    if (!s.dmaMem || s.dmaMem->prepare() != kIOReturnSuccess) {fail(41, -12); return false;}
    mark(s, 42);
    addr64_t seg_len = 0;
    s.dmaPhys = s.dmaMem->getPhysicalSegment(0, &seg_len);
    uint8_t *virt = static_cast<uint8_t *>(s.dmaMem->getBytesNoCopy());
    if (!virt || !s.dmaPhys || seg_len < 2 * kDmaBytes) {fail(42, -14); return false;}
    // Cached allocation (kIOMapInhibitCache on RAM above 4 GiB panics in phystokv_range: the cache-attribute path truncates the
    // page number to 32 bits), so the engine's view is made coherent with explicit cache maintenance.
    memset(virt, 0, 2 * kDmaBytes);
    cacheRange(virt, 2 * kDmaBytes, 1);
    if (!mapRegion(TB_APPS_SMMU_BASE, TB_APPS_SMMU_SIZE, s.smmu)) {fail(43, -12); return false;}
    mark(s, 43);
    struct smmu_io io = {reinterpret_cast<void *>(s.smmu.va), smmuRd, smmuWr};
    struct smmu_plan plan = smmu_plan_bypass(&io, TB_QUP_SMMU_SID, s.dmaPhys, 2 * kDmaBytes);
    s.smmuSlot = static_cast<int>(plan.slot); s.smmuBank = static_cast<int>(plan.bank);
    if (plan.error) {s.smmuErr = smmuErrorCode(plan.error); fail(43, -100 - s.smmuErr); return false;}
    const char *e = smmu_configure_bypass(&io, &plan, TB_QUP_SMMU_SID);
    if (e) {s.smmuErr = smmuErrorCode(e); fail(44, -100 - s.smmuErr); return false;}
    s.spi.use_dma = 1;
    s.spi.dma.ctx = nullptr;
    s.spi.dma.clean = dmaClean;
    s.spi.dma.clean_inval = dmaCleanInval;
    s.spi.dma.inval = dmaInval;
    s.spi.dma.tx_virt = virt;
    s.spi.dma.rx_virt = virt + kDmaBytes;
    s.spi.dma.tx_phys = s.dmaPhys;
    s.spi.dma.rx_phys = s.dmaPhys + kDmaBytes;
    s.spi.dma.size = kDmaBytes;
    return true;
}

bool openBus(Session &s, unsigned hz) {
    mark(s, 4);
    s.spi.poll_limit = 400000;
    s.spi.poll_only = 2;             // keep the top-level IRQ enable: the status registers must stay visible to the poll
    // v53-v55 hardware: FIFO_IF_DISABLE=1 and the register that controls it (0x2008) aborts on access, so FIFO transfers
    // cannot be used; the SE DMA engine is the host-visible path.
    if (s.spi.info.fifo_disabled && !prepareDma(s)) return false;
    int r = geni_spi_init(&s.spi);
    if (r) {fail(4, r); return false;}
    (void)hz;
    return true;
}

bool configureClock(Session &s, unsigned hz) {
    struct tb_clock_choice choice = {};
    if (tb_choose_clock(s.levelHz, TB_DFS_LEVELS, s.spi.oversampling, hz, &choice)) {fail(5, -22); return false;}
    s.level = choice.level;
    s.div = choice.div;
    s.actualHz = choice.actual_hz;
    // The divider arithmetic lives in the GENI library; the DFS level is selected through GENI_CLK_SEL.
    int r = geni_spi_set_clock(&s.spi, hz, static_cast<unsigned>(choice.sclk_hz), choice.level);
    if (r) {fail(5, r); return false;}
    r = geni_spi_setup(&s.spi, TB_SPI_MODE, 0);
    if (r) {fail(5, r); return false;}
    return true;
}

static void (*gSink)(void *); static void *gContext;
// Tap-to-Wake state machine from UniXNU-fuxi 11e2328 (press + lift), adapted to
// the NX Goodix contact stream. A single completed tap wakes through the same
// Consumer Power HID report as the physical power key; asleep raw contacts are
// suppressed until the display comes back.
static fuxi_ttw_state_t gTtw;
static volatile uint32_t gTtwLock;
static uint32_t gTtwPrevContacts;
static uint32_t gTtwLastContacts;
void publish(const NxGoodixContacts &c);
static uint64_t nxTtwNowNs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns;
}
static void nxTtwLock() {
    while (__atomic_exchange_n(&gTtwLock, 1u, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield" ::: "memory");
}
static void nxTtwUnlock() {
    __atomic_store_n(&gTtwLock, 0u, __ATOMIC_RELEASE);
}
static bool nxTtwHandle(const NxGoodixContacts &c) {
    const int32_t x = c.count ? c.x[0] : 0;
    const int32_t y = c.count ? c.y[0] : 0;
    nxTtwLock();
    const fuxi_ttw_action_t action = fuxi_ttw_on_touch_xy(&gTtw, gTtwPrevContacts,
        c.count, x, y, nxTtwNowNs());
    gTtwPrevContacts = c.count;
    gTtwLastContacts = c.count;
    const uint32_t wakes = gTtw.wake_pulses;
    const uint32_t suppressed = gTtw.suppressed_reports;
    nxTtwUnlock();
    if (action == FUXI_TTW_WAKE) {
        const bool pressed = sheng_buttons_press && sheng_buttons_press(1u << 1, 25u);
        if (pressed) native_touch_wake_diag[3] = native_touch_wake_diag[3] + 1u;
        else native_touch_wake_diag[4] = -1;
        native_touch_wake_diag[1] = wakes;
        IOLog("[touch] tap-to-wake #%u press=%u\n", wakes, pressed ? 1u : 0u);
        return false;
    }
    if (action == FUXI_TTW_SUPPRESS) {
        native_touch_wake_diag[2] = suppressed;
        return false;
    }
    return true;
}
int readReg(Session &s,uint32_t addr,uint8_t *data,size_t n) {
 if(n+8>sizeof s.tx)return -22;
 memset(s.tx,0xff,n+8); s.tx[0]=0xf1;
 for(unsigned i=0;i<4;++i)s.tx[1+i]=(uint8_t)(addr>>(24-8*i));
 int rc=geni_spi_transfer(&s.spi,s.tx,s.rx,n+8,0);
 if(!rc)memcpy(data,s.rx+8,n);return rc;
}
int writeByte(Session &s,uint32_t addr,uint8_t value) {
 s.tx[0]=0xf0;for(unsigned i=0;i<4;++i)s.tx[1+i]=(uint8_t)(addr>>(24-8*i));s.tx[5]=value;
 return geni_spi_transfer(&s.spi,s.tx,s.rx,6,0);
}
void publish(const NxGoodixContacts &c) {
 __atomic_fetch_add(&native_touch_seq,1u,__ATOMIC_ACQ_REL);
 for(unsigned i=0;i<c.count;++i) {native_touch_ids[i]=c.id[i];native_touch_xs[i]=c.x[i];native_touch_ys[i]=c.y[i];}
 native_touch_count=c.count;native_touch_contacts=c.count;
 if(c.count){native_touch_last_x=c.x[0];native_touch_last_y=c.y[0];}
 __atomic_fetch_add(&native_touch_seq,1u,__ATOMIC_RELEASE);
 if(auto sink=__atomic_load_n(&gSink,__ATOMIC_ACQUIRE))sink(gContext);
}
// NX DT: goodix avdd -> regulator-pm-humu-l14, resource ldob14, 3.2 V.
// Reuse Sheng AudioProbe::micRail's cmd-db/RPMh path, with the NX resource.
// Active TCS2 is separate from WiFi TCS0 and ADSP TCS1. Audio is disabled in
// this profile, and its optional microphone rail vote runs only after DSP up.
bool enableAvdd() {
 constexpr size_t bytes=0x20000;
 uint8_t *db=static_cast<uint8_t *>(IOMallocData(bytes));
 if(!db)return false;
 Region dbw,rsc;
 if(!mapRegion(0x81c60000ULL,bytes,dbw)){IOFreeData(db,bytes);return false;}
 for(size_t i=0;i<bytes;i+=4){uint32_t v=rd32(dbw.va,(uint32_t)i);memcpy(db+i,&v,4);}
 QcomRpmhResource rail={};
 int rc=qcom_cmd_db_find(db,bytes,"ldob14",&rail);IOFreeData(db,bytes);
 if(rc||!mapRegion(0x17a20000ULL,0x10000,rsc))return false;
 const QcomRscLayout layout=qcom_rsc_layout(rd32(rsc.va,0));
 AppsSmmuLock tcsOwner;
 if(!tcsOwner.ready()){IOLog("NX729J Goodix AVDD TCS2 busy\n");return false;}
 auto send=[&](uint32_t address,uint32_t value) {
   QcomRpmhWrite writes[16];
   unsigned n=qcom_rpmh_active_request(&layout,2,&address,&value,1,writes,16);
   if(!n)return false;
   for(unsigned i=0;i<n;++i)wr32(rsc.va,0xd00+writes[i].offset,writes[i].value);
   // Match Sheng AudioProbe::micRail: TCS2's IRQ status is not enabled by
   // this polling owner. Absence of that IRQ flag does not reject the vote.
   // The device identity read below checks the powered SPI endpoint itself.
   IOSleep(2);
   n=qcom_rpmh_finish(&layout,2,writes,16);
   for(unsigned i=0;i<n;++i)wr32(rsc.va,0xd00+writes[i].offset,writes[i].value);
   return true;
 };
 bool ok=send(rail.address+8,7)&&send(rail.address,3200)&&send(rail.address+4,1);
 IOLog("NX729J Goodix AVDD ldob14 address=%x 3200mV result=%d\n",rail.address,ok);
 return ok;
}
// Original Sheng TouchProbe::armTouchIrq/touchIrq and event-count wait.
// NX recovery DT goodix,irq-flags=2: falling edge, GPIO25, TLMM SPI208.
// Only this pin is acknowledged; other TLMM consumers retain their ownership.
static volatile uint32_t *gTouchPin;
static volatile uint32_t gTouchIrqEvents;
static void touchIrq(void *) {
 if(!(gTouchPin[0xc/4]&1)){native_touch_irq_stats[2]=native_touch_irq_stats[2]+1;return;}
 gTouchPin[0xc/4]=0;
 native_touch_irq_stats[1]=native_touch_irq_stats[1]+1;
 __atomic_fetch_add(&gTouchIrqEvents,1,__ATOMIC_RELEASE);
 thread_wakeup((event_t)&gTouchIrqEvents);
}
static bool armTouchIrq(Session &s) {
 gTouchPin=reinterpret_cast<volatile uint32_t *>(s.tlmmIrq.va);
 uint32_t cfg=gTouchPin[0x8/4];
 cfg&=~((7u<<5)|(3u<<2)|(1u<<1)|1u);
 cfg|=(3u<<5)|(1u<<2)|(1u<<4); // apps target, single edge, polarity low, raw status
 gTouchPin[0x8/4]=cfg;gTouchPin[0xc/4]=0;
 __asm__ volatile("dsb sy" ::: "memory");
 if(!armcpu_spi_attach){native_touch_irq_stats[0]=2;native_touch_irq_stats[3]=0xffff;return false;}
 int rc=armcpu_spi_attach(32+208,false,touchIrq,nullptr,nullptr,nullptr);
 native_touch_irq_stats[3]=(uint32_t)rc;
 if(rc){native_touch_irq_stats[0]=2;return false;}
 gTouchPin[0x8/4]=cfg|1u;
 native_touch_irq_stats[0]=1;return true;
}
static uint64_t touchUs() {
 uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;
}
void run(void *,wait_result_t) {
 thread_set_thread_name(current_thread(),"nx729j-touch");
 Session *sp=new Session; if(!sp){fail(1,-12);return;} Session &s=*sp;
 if(!snapshot(s)||!enable(s)||!openBus(s,TB_SPI_DEFAULT_HZ)||!configureClock(s,TB_SPI_DEFAULT_HZ))return;
 native_touch_stage_done=2;
 // GPIO24 reset, GPIO59 IOVDD and ldob14 AVDD follow the NX vendor power sequence.
 if(!mapRegion(TB_TLMM_BASE+24*TB_GPIO_STRIDE,0x1000,s.reset) || !mapRegion(TB_TLMM_BASE+59*TB_GPIO_STRIDE,0x1000,s.iovdd)){fail(6,-12);return;}
 wr32(s.reset.va,0,tb_pin_cfg(0,TB_DRIVE_6MA)|(1u<<9));wr32(s.reset.va,4,0);
 wr32(s.iovdd.va,0,tb_pin_cfg(0,TB_DRIVE_6MA)|(1u<<9));wr32(s.iovdd.va,4,2);IOSleep(3);
 if(!enableAvdd()){fail(61,-5);rows(s);return;}IOSleep(15);
 wr32(s.tlmmIrq.va,0,tb_pin_cfg(0,TB_DRIVE_6MA)|3u);
 wr32(s.reset.va,0,tb_pin_cfg(0,TB_DRIVE_6MA)|(1u<<9));wr32(s.reset.va,4,0);IOSleep(2);wr32(s.reset.va,4,2);IOSleep(100);
 int rc=-19;
 // NX vendor brl_read_version retries a failed transfer/checksum twice.
 for(unsigned attempt=0;attempt<2;++attempt) {
   rc=readReg(s,0x10014,s.version,sizeof s.version);
   if(!rc&&!nxgChecksum(s.version,sizeof s.version)&&!memcmp(s.version+10,"9916R",5))break;
   if(!rc)rc=-19;
   IOSleep(10);
 }
 if(rc){fail(7,rc);rows(s);return;}
 rc=readReg(s,0x10070,s.infoBytes,2);
 unsigned n=nxg16(s.infoBytes);
 if(rc||n<34||n>sizeof s.infoBytes){fail(8,rc?rc:-22);rows(s);return;}
 rc=readReg(s,0x10070,s.infoBytes,n);
 if(rc||nxgInfo(s.infoBytes,n,&s.info)){fail(8,rc?rc:-22);rows(s);return;}
 native_touch_stage_done=4;native_touch_step=9;
 IOLog("NX729J Goodix GT9916R ready event=%x cmd=%x; firmware unchanged\n",s.info.event,s.info.command);
 unsigned pollOnly=0;PE_parse_boot_argn("sheng-touch-poll",&pollOnly,sizeof pollOnly);
 const bool irqArmed=!pollOnly&&armTouchIrq(s);
 uint32_t seen=gTouchIrqEvents,idle=0;rows(s);
 for(;;) {
   native_touch_loop_step=native_touch_loop_step+1;
   // Drain ready frames before sleeping, including a frame arriving while the
   // synchronous original HID sink holds its work-loop gate.
   if(!(rd32(s.tlmmIrq.va,4)&1)) {
     const uint64_t readStart=touchUs();
     rc=readReg(s,s.info.event,s.frame,sizeof s.frame);
     const uint32_t readUs=(uint32_t)(touchUs()-readStart);if(readUs>s.maxReadUs)s.maxReadUs=readUs;
     if(!rc && s.frame[0]) {
       native_touch_frames=native_touch_frames+1;
       NxGoodixContacts c={};int parsed=nxgContacts(s.frame,sizeof s.frame,&c);
       // ACK only after the complete frame was read. The controller reuses it.
       int ack=writeByte(s,s.info.event,0);
       if(!parsed&&!ack){
         native_touch_valid=native_touch_valid+1;
         const uint64_t now=touchUs();
         if(s.previousDown&&c.count){uint64_t gap=now-s.previousReport;if(gap>s.activeGapUs)s.activeGapUs=(uint32_t)gap;}
         s.previousReport=now;s.previousDown=c.count!=0;
         if(nxTtwHandle(c)) publish(c);
         const uint32_t sinkUs=(uint32_t)(touchUs()-now);if(sinkUs>s.maxSinkUs)s.maxSinkUs=sinkUs;
       }else if(parsed<0||ack)s.errors++;
     }else if(rc)s.errors++;
   }
   if(++idle%16==0)rows(s);
   if(s.errors>100){publish(NxGoodixContacts{});fail(10,-5);rows(s);return;}
   if(irqArmed) {
     assert_wait((event_t)&gTouchIrqEvents,THREAD_UNINT);
     // Original event-count lost-wakeup guard, plus the Goodix held-low ready
     // level so an already queued packet is drained without needing a new edge.
     if(gTouchIrqEvents!=seen || !(rd32(s.tlmmIrq.va,4)&1))clear_wait(current_thread(),THREAD_AWAKENED);
     else thread_block(THREAD_CONTINUE_NULL);
     seen=gTouchIrqEvents;
   }else IOSleep(4); // original working poll fallback, also selectable explicitly
 }
}
} // namespace
// New upstream shared hooks (TouchProbe.cpp contracts). The NX Goodix loop keeps its proven polling/IRQ path; these
// notifications are safe no-ops until Goodix charger/lid/wake handling is qualified, and satisfy the kernel link's
// weak-import policy (the kernel link rejects unresolved weak imports).
extern "C" void sheng_touch_lid_changed(void) {}
extern "C" void sheng_touch_charger_changed(int online) {(void)online;}
extern "C" void sheng_touch_post_display_wake(void) {native_touch_wake_diag[0] = native_touch_wake_diag[0] + 1;}
extern "C" void sheng_touch_display_power(bool on) {
    nxTtwLock();
    fuxi_ttw_on_display_power(&gTtw, on ? 1u : 0u, nxTtwNowNs(), gTtwLastContacts);
    nxTtwUnlock();
}
extern "C" void native_touch_set_sink(void (*sink)(void *),void *ctx) {gContext=ctx;__atomic_store_n(&gSink,sink,__ATOMIC_RELEASE);}
extern "C" void native_touch_probe(void) {
 // Upstream iOS/iPadOS 27 cards use the unprefixed touch= boot argument; accept the legacy sheng-touch name as fallback.
 unsigned enabled=0;
 if (!PE_parse_boot_argn("touch",&enabled,sizeof enabled) || !enabled) {
  enabled=0;PE_parse_boot_argn("sheng-touch",&enabled,sizeof enabled);
 }
 if(!enabled||native_touch_stage_req)return;
 unsigned tapWake=1;PE_parse_boot_argn("tap-to-wake",&tapWake,sizeof tapWake);
 nxTtwLock();
 gTtwPrevContacts=0;gTtwLastContacts=0;
 fuxi_ttw_init(&gTtw,tapWake?1u:0u);
 nxTtwUnlock();
 native_touch_stage_req=4;thread_t t=nullptr;
 if(kernel_thread_start(run,nullptr,&t)!=KERN_SUCCESS){fail(1,-12);return;}thread_deallocate(t);
}

// The existing optional export asks for Novatek centroid/path records. Goodix
// supplies complete contacts, not those raw matrices; report no such capture.
extern "C" const struct touch_trace_row *sheng_touch_trace_freeze(uint32_t *total) {if(total)*total=0;return nullptr;}
