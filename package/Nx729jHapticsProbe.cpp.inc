// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J dual Awinic AW86927 haptic actuators (haptic_hv_r / haptic_hv_l, both at I2C 0x5a).
//
// Hardware facts from package/firmware/nx729j.dts, vendor arch/arm64/boot/dts/vendor/nubia/NX729J
// (head.dtsi includes vibrator_double.dtsi, not haptic.dtsi) and the Nubia haptic_hv driver:
//   right motor: i2c@990000 (QUPV3 hub S4, i2c-6), SDA gpio4 / SCL gpio5 function i2chub0_se4_l0/l1,
//                reset gpio60, irq gpio8 (not used: polling), registers "haptic_hv_r@5A".
//   left motor:  i2c@994000 (QUPV3 hub S5, i2c-9), SDA gpio6 / SCL gpio7 function i2chub0_se5_l0/l1,
//                reset gpio61, irq gpio9, registers "haptic_hv_l@5A".
//   Both chips are AW86927 (AW8692X register map, chip id register 0x57/0x58 = 0x9270), driven in
//   RTP mode with 8-bit two's-complement samples at the chip's 24 kHz WAVDAT/RCK rate.  A 1 MHz GENI I2C
//   transfer on each bus matches the DT qcom,clk-freq-out and leaves headroom for dual 24 kHz streaming.
//
// The PM8550B HAP525_HV is enumerated by the vendor kernel as input2 but the NX729J motors are wired to
// these two AW86927 chips (the previous HAP525-only path accepted FIFO samples and never moved them).
//
// Boot arguments:
//   nx-haptics=0  leave the actuators off (stage 9)
//   nx-haptics=1  initialise and play the short boot test pulse (default)
//   nx-haptics=2  initialise without the boot test pulse
//
// native_haptics_stats (BootLog.c prints this as "[haptics] stage=... id=..."):
//   [0] stage: 1 thread, 2 clocks/pins/GENI, 3 chip reset/ID, 4 chip configure, 5 RAM/RTP init,
//       6 boot pulse, 7 ready/idle, 8 streaming, 9 disabled, negative = failed step
//   [1] right chip id (0x9270 expected)      [2] left chip id
//   [3] GENI identity proto<<24 | clock config   [4] GCC QUPV3 I2C vote register readback (0x52008)
//   [5] I2C writes accepted                  [6] I2C writes failed      [7] I2C reads failed
//   [8] last failure code (chip<<8 | register, or negative errno)
//   [9] SYSST right<<8 | left                [10] SYSINT right<<8 | left
//   [11] SYSST2 right<<8 | left              [12] GLBRD5 right<<8 | left
//   [13] PLAYCFG4 right<<8 | left            [14] boot pulse: 1 attempted, 2 completed
//   [15] input rate kHz<<8 | chip rate kHz (24)
#include "Nx729jHaptics.h"
#include "ShengAudioAbi.h"
#ifndef NX_HAPTICS_HOST
/* Common kernel timing history (AudioProbe.cpp). */
extern "C" void sheng_audio_event(uint32_t kind, uint64_t arg, uint64_t aux);
#endif

constexpr unsigned kHapRight = 0, kHapLeft = 1, kHapChips = 2;
constexpr uint8_t kHapI2cAddr = 0x5a;
constexpr uint64_t kHapGcc = 0x00100000ULL;
constexpr uint32_t kHapGcc17Off = 0x17000u, kHapGcc23Off = 0x23000u, kHapGccVoteOff = 0x52000u;
constexpr uint32_t kHapVoteReg = 0x52008u;
constexpr uint32_t kHapVoteBits = (1u << 7) | (1u << 8) | (1u << 14) | (1u << 15); // AHB, CORE, S4, S5
constexpr uint32_t kHapHaltAhb = 0x23140u, kHapHaltCore = 0x23144u, kHapHaltS4 = 0x17074u, kHapHaltS5 = 0x17090u;
constexpr uint32_t kHapRcgS4 = 0x17078u, kHapRcgS5 = 0x17094u;
constexpr uint32_t kHapRcgCfgMask = 0x1fu | (0x7u << 8) | (0x3u << 12) | (1u << 20);
constexpr uint64_t kHapSeBase[kHapChips] = {0x00990000ULL, 0x00994000ULL};
constexpr uint64_t kHapSeSize = 0x4000ULL;
constexpr unsigned kHapSdaPin[kHapChips] = {4, 6}, kHapSclPin[kHapChips] = {5, 7};
constexpr unsigned kHapResetPin[kHapChips] = {60, 61};
// GENI I2C at 1 MHz from 19.2 MHz: divider 1, high 3, low 9, cycle 18 (i2c-qcom-geni.c).
constexpr uint32_t kHapClkCfg = (1u << 4) | 1u;
constexpr uint32_t kHapSclCounters = (3u << 20) | (9u << 10) | 18u;

// AW8692X registers used by init/RTP.
constexpr uint8_t kAwRstCfg = 0x00, kAwSysSt = 0x01, kAwSysInt = 0x02, kAwSysIntM = 0x03, kAwSysSt2 = 0x04;
constexpr uint8_t kAwPlayCfg1 = 0x06, kAwPlayCfg2 = 0x07, kAwPlayCfg3 = 0x08, kAwPlayCfg4 = 0x09;
constexpr uint8_t kAwWavCfg1 = 0x0a, kAwWavCfg2 = 0x0b, kAwWavCfg9 = 0x12;
constexpr uint8_t kAwContCfg1 = 0x18, kAwContCfg5 = 0x1c, kAwContCfg10 = 0x21, kAwContCfg13 = 0x24;
constexpr uint8_t kAwRtpCfg1 = 0x2d, kAwRtpCfg2 = 0x2e, kAwRtpCfg3 = 0x2f, kAwRtpData = 0x32;
constexpr uint8_t kAwGlbRd5 = 0x3f, kAwRamAddrH = 0x40, kAwRamAddrL = 0x41, kAwRamData = 0x42;
constexpr uint8_t kAwSysCtrl2 = 0x44, kAwSysCtrl3 = 0x45, kAwSysCtrl4 = 0x46, kAwSysCtrl5 = 0x47;
constexpr uint8_t kAwPwmCfg1 = 0x48, kAwPwmCfg3 = 0x4a, kAwPwmCfg4 = 0x4b, kAwVbatCtrl = 0x4c;
constexpr uint8_t kAwDetCfg1 = 0x4d, kAwDetCfg2 = 0x4e, kAwIdH = 0x57, kAwIdL = 0x58;
constexpr uint8_t kAwTmCfg = 0x5b, kAwAnaCfg11 = 0x70, kAwAnaCfg12 = 0x71, kAwAnaCfg13 = 0x72;
constexpr uint8_t kAwAnaCfg15 = 0x74, kAwAnaCfg16 = 0x75;
constexpr uint8_t kAwGlbRtpGo = 0x08;
constexpr uint32_t kHapChipRate = 24000;
constexpr uint32_t kHapRingSamples = 4096;
constexpr uint32_t kHapOutRing = 1024;        // 42.7 ms of 24 kHz resampled output
constexpr uint32_t kHapBurst = 63;            // RTPDATA payload per synchronized left/right write (kHapI2cMaxWrite - 1 register byte)
constexpr uint32_t kHapI2cMaxWrite = 64;       // buffered GENI I2C write includes the register byte
constexpr unsigned kHapMaxBurstsPerService = 8;
constexpr uint32_t kHapPrebufferMs = 16;       // 384 output samples before first GO; burst-63 + fast re-arm keeps FIFO fed
constexpr uint32_t kHapRefillMs = 1;           // service cadence while a stream is live
constexpr uint32_t kHapIdleStopMs = 1000;
constexpr uint32_t kHapMaxStreamMs = 30000;
constexpr uint32_t kHapStatePollMs = 250;
constexpr uint32_t kHapDrainEmptyTimeoutMs = 80; // from last output write until RTP FIFO empty
constexpr uint32_t kHapGoPollMs = 5;
constexpr uint32_t kHapStopPollMs = 5;
constexpr uint32_t kHapBootSamples = 768;
constexpr uint32_t kHapVmaxMv = 3600;
constexpr uint32_t kHapVmaxStepMv = 50;
constexpr int kHapErrNoDev = -19;
constexpr int kHapErrInval = -22;
constexpr int kHapErrIO = -5;
constexpr int kHapErrBusy = -16;

// AW86927 built-in SRAM sine at 24 kHz (102 samples, 235.3 Hz, mainline aw86927.c).
const uint8_t kHapSineWaveform[] = {
    0x00, 0x05, 0x0a, 0x0f, 0x14, 0x1a, 0x1f, 0x23, 0x28, 0x2d, 0x31, 0x35,
    0x39, 0x3d, 0x41, 0x44, 0x47, 0x4a, 0x4c, 0x4f, 0x51, 0x52, 0x53, 0x54,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x54, 0x52, 0x51, 0x4f, 0x4d, 0x4a, 0x47,
    0x44, 0x41, 0x3d, 0x3a, 0x36, 0x31, 0x2d, 0x28, 0x24, 0x1f, 0x1a, 0x15,
    0x10, 0x0a, 0x05, 0x00, 0xfc, 0xf6, 0xf1, 0xec, 0xe7, 0xe2, 0xdd, 0xd8,
    0xd4, 0xcf, 0xcb, 0xc7, 0xc3, 0xbf, 0xbc, 0xb9, 0xb6, 0xb4, 0xb1, 0xb0,
    0xae, 0xad, 0xac, 0xab, 0xab, 0xab, 0xab, 0xab, 0xac, 0xae, 0xaf, 0xb1,
    0xb3, 0xb6, 0xb8, 0xbc, 0xbf, 0xc2, 0xc6, 0xca, 0xce, 0xd3, 0xd7, 0xdc,
    0xe1, 0xe6, 0xeb, 0xf0, 0xf5, 0xfb};
static_assert(sizeof(kHapSineWaveform) == 102, "AW86927 sine waveform length");
const uint8_t kHapRamHeader[] = {0x01, 0x08, 0x05, 0x08, 0x6a}; // v1, start 0x805, end 0x86a

#ifdef NX_HAPTICS_HOST
extern "C" uint32_t hapHostRd(volatile uint32_t *base, uint32_t off);
extern "C" void hapHostWr(volatile uint32_t *base, uint32_t off, uint32_t value);
#define HAP_RD(base, off) hapHostRd((base), (off))
#define HAP_WR(base, off, value) hapHostWr((base), (off), (value))
#else
#define HAP_RD(base, off) ((base)[(off) / 4])
#define HAP_WR(base, off, value) do { (base)[(off) / 4] = (value); __asm__ volatile("dsb sy" ::: "memory"); } while (0)
#endif

enum { kHapCmdNone = 0, kHapCmdBegin = 1, kHapCmdEnd = 2, kHapCmdStop = 3 };

Window gHapGcc17 = {}, gHapGcc23 = {}, gHapGccVote = {}, gHapSe[kHapChips] = {};
Window gHapPins[64] = {};
GeniI2c gHapBus[kHapChips] = {};
static_assert(sizeof(gHapPins) / sizeof(gHapPins[0]) > 61, "TLMM pin windows");

volatile uint32_t gHapReady, gHapStreamActive, gHapEndRequested;
volatile uint32_t gHapCurrentCapMv = kHapVmaxMv;
volatile uint32_t gHapWakeSeq, gHapCmdSeq, gHapAckSeq, gHapAbortSeq, gHapCmd;
volatile int32_t gHapCmdResult, gHapReqDrain;
volatile uint32_t gHapReqRateHz, gHapReqVmaxMv;
IOLock *gHapApiLock;
int8_t gHapRing[kHapRingSamples];
volatile uint32_t gHapHead, gHapTail;
uint8_t gHapOut[kHapOutRing];
uint32_t gHapOutHead, gHapOutTail;

bool gHapThreadStreaming, gHapThreadPlaying, gHapThreadEnding, gHapThreadDrain;
uint32_t gHapThreadRateHz, gHapThreadVmaxMv, gHapServiceBursts;
uint64_t gHapStreamStartMs, gHapLastActivityMs, gHapLastStateMs, gHapPlayStartMs, gHapChipSubmitted, gHapResOutCount;
uint64_t gHapDrainEmptyStartMs;
bool gHapResDone;
bool gHapChipDirty[kHapChips];
uint8_t gHapLastReg;
unsigned gHapLastChip;
uint16_t gHapChipId[kHapChips];

// r34 AW86927 timing diagnostics for BootLog ([haptics r34] row):
//   [0] begin preemptions of a still-playing/draining stream
//   [1] live underruns (GLB_STATE left RTP while a stream was playing)
//   [2] software resets used to discard RTP FIFO state (fallback underrun or dirty STOP; empty auto-STANDBY re-arms without one)
//   [3] successful paired GO commands
//   [4] drain FF_EMPTY wait timeouts (fallback to STOP, next begin flushes if dirty)
//   [5] forced standby toggles after a STOP poll timeout
//   [6] STOP calls that found a non-empty RTP FIFO (dirty chip)
//   [7] paired GO failures
extern "C" { volatile int32_t native_haptics_aw_stats[8] = {}; }

void hapStep(int step) {native_haptics_stats[0] = step;}
void hapFail(int step, int code) {native_haptics_stats[0] = -step; native_haptics_stats[8] = code;}
uint64_t hapNowMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ull;
}
int hapRegCode(bool read) {
    return (read ? 0x8000 : 0x4000) | ((int)(gHapLastChip & 0xffu) << 8) | gHapLastReg;
}

uint32_t hapIoRead(void *ctx, uint32_t reg) {return HAP_RD(reinterpret_cast<volatile uint32_t *>(ctx), reg);}
void hapIoWrite(void *ctx, uint32_t reg, uint32_t value) {HAP_WR(reinterpret_cast<volatile uint32_t *>(ctx), reg, value);}

bool hapSetRcg(Window &w, uint32_t off) {
    uint32_t cfg = HAP_RD(w.va, off + 4);
    cfg &= ~kHapRcgCfgMask;   // P_BI_TCXO (19.2 MHz), /1, no M/N, hardware clock control off
    HAP_WR(w.va, off + 4, cfg);
    HAP_WR(w.va, off, HAP_RD(w.va, off) | 1u); // CMD_UPDATE
    for (unsigned i = 0; i < 500 && (HAP_RD(w.va, off) & 1u); ++i) IODelay(1);
    if (HAP_RD(w.va, off) & 1u) return false;
    uint32_t cmd = HAP_RD(w.va, off);
    if (cmd & 0x80000000u) { // CMD_ROOT_OFF: force the RCG on while the branch vote is brought up
        HAP_WR(w.va, off, cmd | 2u);
        for (unsigned i = 0; i < 500 && (HAP_RD(w.va, off) & 0x80000000u); ++i) IODelay(1);
        if (HAP_RD(w.va, off) & 0x80000000u) return false;
    }
    return true;
}

bool hapClocks() {
    if (!mapWindow(gHapGcc17, kHapGcc + kHapGcc17Off, 0x1000) ||
        !mapWindow(gHapGcc23, kHapGcc + kHapGcc23Off, 0x1000) ||
        !mapWindow(gHapGccVote, kHapGcc + kHapGccVoteOff, 0x1000)) {
        hapFail(2, -12);
        return false;
    }
    if (!hapSetRcg(gHapGcc17, kHapRcgS4 - kHapGcc17Off) || !hapSetRcg(gHapGcc17, kHapRcgS5 - kHapGcc17Off)) {
        hapFail(2, -5);
        return false;
    }
    HAP_WR(gHapGccVote.va, kHapVoteReg - kHapGccVoteOff,
           HAP_RD(gHapGccVote.va, kHapVoteReg - kHapGccVoteOff) | kHapVoteBits);
    bool ok = false;
    for (unsigned i = 0; i < 2000 && !ok; ++i) {
        ok = true;
        const uint32_t s4 = HAP_RD(gHapGcc17.va, kHapHaltS4 - kHapGcc17Off);
        const uint32_t s5 = HAP_RD(gHapGcc17.va, kHapHaltS5 - kHapGcc17Off);
        const uint32_t core = HAP_RD(gHapGcc23.va, kHapHaltCore - kHapGcc23Off);
        const uint32_t ahb = HAP_RD(gHapGcc23.va, kHapHaltAhb - kHapGcc23Off);
        if (((s4 & 0x80000000u) && !(s4 & 2u)) || ((s5 & 0x80000000u) && !(s5 & 2u)) ||
            ((core & 0x80000000u) && !(core & 2u)) || ((ahb & 0x80000000u) && !(ahb & 2u))) ok = false;
        if (!ok) IODelay(10);
    }
    native_haptics_stats[4] = (int32_t)HAP_RD(gHapGccVote.va, kHapVoteReg - kHapGccVoteOff);
    if (!ok) {hapFail(2, -110); return false;}
    return true;
}

bool hapPins() {
    static constexpr unsigned kPins[] = {4, 5, 6, 7, 60, 61};
    for (unsigned gpio : kPins) {
        if (!mapWindow(gHapPins[gpio], TB_TLMM_BASE + tb_tlmm_ctl(gpio), 0x1000)) {hapFail(2, -12); return false;}
    }
    for (unsigned chip = 0; chip < kHapChips; ++chip) {
        HAP_WR(gHapPins[kHapSdaPin[chip]].va, 0, tb_pin_cfg(1, 0) | 3u); // i2chub0_seN_l0, 2 mA, pull-up
        HAP_WR(gHapPins[kHapSclPin[chip]].va, 0, tb_pin_cfg(1, 0) | 3u); // i2chub0_seN_l1
        volatile uint32_t *rst = gHapPins[kHapResetPin[chip]].va;
        HAP_WR(rst, 4, 0);                                            // output low before enabling
        HAP_WR(rst, 0, tb_pin_cfg(0, TB_DRIVE_6MA) | (1u << 9));      // GPIO, output enabled, 6 mA
    }
    return true;
}

bool hapGeni() {
    for (unsigned chip = 0; chip < kHapChips; ++chip) {
        if (!mapWindow(gHapSe[chip], kHapSeBase[chip], kHapSeSize)) {hapFail(2, -12); return false;}
        volatile uint32_t *se = gHapSe[chip].va;
        const uint32_t proto = (HAP_RD(se, GENI_FW_REVISION) >> 8) & 0xffu;
        if (proto != GENI_PROTO_I2C || (HAP_RD(se, GENI_IF_DISABLE) & 1u)) {hapFail(2, -22); return false;}
        HAP_WR(se, 0x28, HAP_RD(se, 0x28) | 0x7fu);          // clock gating controls on
        HAP_WR(se, 0xe30, HAP_RD(se, 0xe30) | 0xfu);         // DMA clock gating controls on
        HAP_WR(se, 0x24, 0x7fu);                             // default output control
        HAP_WR(se, 0x20, 1u);                                // force default
        HAP_WR(se, 0xe18, 0);                                // no GSI events
        HAP_WR(se, 0x7c, 0);                                 // GENI_CLK_SEL: fixed 19.2 MHz RCG output
        HAP_WR(se, GENI_CLK_CFG, kHapClkCfg);
        HAP_WR(se, GENI_SCL_COUNTERS, kHapSclCounters);
        const GeniIo io = {hapIoRead, hapIoWrite, reinterpret_cast<void *>(const_cast<uint32_t *>(se))};
        uint32_t config = 0;
        if (geni_i2c_prepare(&gHapBus[chip], &io, kHapI2cAddr, &config)) {hapFail(2, -5); return false;}
        if (chip == kHapRight) native_haptics_stats[3] = (int32_t)config;
    }
    return true;
}

int hapPollI2c(GeniI2c &g) {
    for (int stageLeft = 3; stageLeft > 0;) {
        for (unsigned i = 0; i < 1000; ++i) {
            const int r = geni_i2c_poll(&g);
            if (r == GeniDone || r == GeniFailed) return r;
            IODelay(20);
        }
        const int r = geni_i2c_timeout(&g);
        if (r != GeniPending) return r;
        --stageLeft;
    }
    return GeniFailed;
}

bool hapWriteBytes(unsigned chip, const uint8_t *bytes, uint32_t len) {
    if (chip >= kHapChips || !bytes || !len) return false;
    gHapLastChip = chip;
    gHapLastReg = bytes[0];
    GeniI2c &g = gHapBus[chip];
    // New upstream GeniI2c keeps 1..8 byte commands inside the object and streams longer writes from the caller's
    // buffer; bytes stays live until hapPollI2c finishes below.
    const int started = len <= 8 ? geni_i2c_start_write_bytes(&g, bytes, len)
                                 : geni_i2c_start_write_buffer(&g, bytes, len);
    if (started) {
        native_haptics_stats[6] = native_haptics_stats[6] + 1;
        return false;
    }
    const int r = hapPollI2c(g);
    if (r == GeniDone) {native_haptics_stats[5] = native_haptics_stats[5] + 1; return true;}
    native_haptics_stats[6] = native_haptics_stats[6] + 1;
    return false;
}

bool hapReadRegData(unsigned chip, uint8_t reg, uint8_t *data, uint32_t len) {
    if (chip >= kHapChips || !data || !len || len > 4) return false;
    gHapLastChip = chip;
    gHapLastReg = reg;
    GeniI2c &g = gHapBus[chip];
    if (geni_i2c_start_read_bytes(&g, &reg, 1, len)) {
        native_haptics_stats[7] = native_haptics_stats[7] + 1;
        return false;
    }
    const int r = hapPollI2c(g);
    if (r == GeniDone) {
        const uint32_t word = g.rx;
        for (uint32_t i = 0; i < len; ++i) data[i] = (uint8_t)(word >> (8 * i));
        return true;
    }
    native_haptics_stats[7] = native_haptics_stats[7] + 1;
    return false;
}

bool hapWriteRegData(unsigned chip, uint8_t reg, const uint8_t *data, uint32_t len) {
    if (len > kHapI2cMaxWrite - 1) return false;
    uint8_t bytes[kHapI2cMaxWrite];
    bytes[0] = reg;
    for (uint32_t i = 0; i < len; ++i) bytes[i + 1] = data[i];
    return hapWriteBytes(chip, bytes, len + 1);
}
bool hapWriteByte(unsigned chip, uint8_t reg, uint8_t value) {return hapWriteRegData(chip, reg, &value, 1);}
bool hapReadByte(unsigned chip, uint8_t reg, uint8_t *value) {return hapReadRegData(chip, reg, value, 1);}
bool hapWriteBits(unsigned chip, uint8_t reg, uint8_t mask, uint8_t value) {
    uint8_t old = 0;
    if (!hapReadByte(chip, reg, &old)) return false;
    const uint8_t next = (uint8_t)((old & ~mask) | (value & mask));
    if (next == old) return true;
    return hapWriteByte(chip, reg, next);
}

void hapResetChip(unsigned chip) {
    volatile uint32_t *rst = gHapPins[kHapResetPin[chip]].va;
    HAP_WR(rst, 4, 0);
    IODelay(1500);
    HAP_WR(rst, 4, 2u);
    IODelay(8500);
}

bool hapReadChipId(unsigned chip, uint16_t *id) {
    uint8_t b[2] = {0, 0};
    if (!hapReadRegData(chip, kAwIdH, b, 2)) return false;
    *id = (uint16_t)(((uint16_t)b[0] << 8) | b[1]);
    return true;
}

bool hapChipDetect(unsigned chip) {
    uint16_t id = 0;
    for (unsigned attempt = 0; attempt < 5; ++attempt) {
        hapResetChip(chip);
        if (hapReadChipId(chip, &id)) {
            gHapChipId[chip] = id;
            native_haptics_stats[1 + chip] = id;
            if (id == 0x9250 || id == 0x9260 || id == 0x9270 || id == 0x9280) return true;
        }
        IOSleep(2);
    }
    gHapChipId[chip] = id;
    native_haptics_stats[1 + chip] = id;
    return false;
}

bool hapWaitStandby(unsigned chip) {
    for (unsigned i = 0; i < 100; ++i) {
        uint8_t state = 0;
        if (!hapReadByte(chip, kAwGlbRd5, &state)) return false;
        if ((state & 0x0f) == 0) return true;
        IOSleep(2);
    }
    return false;
}

bool hapChipBaseConfig(unsigned chip) {
    if (!hapWriteBits(chip, kAwSysCtrl3, 1u << 5, 1u << 5)) return false; // standby on
    if (!hapWriteBits(chip, kAwSysCtrl3, 1u << 5, 0)) return false;       // standby off
    if (!hapWriteBits(chip, kAwSysCtrl4, 0x60, 0x00)) return false;       // WAVDAT 24 kHz
    if (!hapWriteBits(chip, kAwSysCtrl4, 0x01, 0x00)) return false;       // gain bypass off (vendor value 1 = bypass; keep gain path)
    if (!hapWriteBits(chip, kAwSysCtrl2, 0x0c, 0x00)) return false;       // RCK 24 kHz
    if (!hapWriteByte(chip, kAwSysCtrl5, 0x5a)) return false;
    if (!hapWriteByte(chip, kAwTmCfg, 0x7d)) return false;
    if (!hapWriteByte(chip, kAwAnaCfg11, 0x0f)) return false;
    if (!hapWriteBits(chip, kAwAnaCfg12, 0x80, 0x80)) return false;
    if (!hapWriteBits(chip, kAwAnaCfg15, 0x80, 0x80)) return false;
    if (!hapWriteBits(chip, kAwAnaCfg16, 0x10, 0x00)) return false;
    if (!hapWriteByte(chip, kAwTmCfg, 0x00)) return false;
    if (!hapWriteBits(chip, kAwContCfg1, 0x40, 0x00)) return false;
    if (!hapWriteByte(chip, kAwContCfg5, 0x58)) return false;
    if (!hapWriteByte(chip, kAwContCfg10, 0x00)) return false; // vendor brk_time=0 (auto-brake disabled)
    if (!hapWriteByte(chip, kAwContCfg13, 0x62)) return false;
    if (!hapWriteBits(chip, kAwDetCfg2, 0x07, 0x04)) return false;
    if (!hapWriteBits(chip, kAwPwmCfg1, 0x80, 0x00)) return false;
    if (!hapWriteByte(chip, kAwPwmCfg3, 0xbf)) return false;
    if (!hapWriteByte(chip, kAwPwmCfg4, 0x32)) return false;
    if (!hapWriteByte(chip, kAwTmCfg, 0x7d)) return false;
    if (!hapWriteBits(chip, kAwAnaCfg13, 0xf0, 0x60)) return false;
    if (!hapWriteByte(chip, kAwTmCfg, 0x00)) return false;
    if (!hapWriteByte(chip, kAwPlayCfg1, 0xd0)) return false; // boost mode, 8500 mV (0x50)
    // AUTO_BST=0, STOP_MODE=1 (STOP stops now), BRK_EN=1, PLAY_MODE=RTP (1).
    if (!hapWriteBits(chip, kAwPlayCfg3, 0x1f, 0x0d)) return false;
    if (!hapWriteByte(chip, kAwPlayCfg2, 0x80)) return false; // full gain

    // RTP FIFO base 0x800, almost-empty 0x400, almost-full 0x600.
    if (!hapWriteBits(chip, kAwRtpCfg1, 0x5f, 0x08)) return false;
    if (!hapWriteByte(chip, kAwRtpCfg2, 0x00)) return false;
    const uint8_t rtp[3] = {0x46, 0x00, 0x00};
    if (!hapWriteRegData(chip, kAwRtpCfg3, rtp, 3)) return false;
    return true;
}

bool hapChipRamInit(unsigned chip) {
    // SRAM init and built-in sine waveform at 0x800 (header + 102 samples), so RAM playback is also valid.
    if (!hapWaitStandby(chip)) return false;
    if (!hapWriteBits(chip, kAwSysCtrl3, 1u << 2, 1u << 2)) return false;
    IODelay(1000);
    if (!hapWriteBits(chip, kAwRtpCfg1, 0x1f, 0x08)) return false;
    if (!hapWriteByte(chip, kAwRtpCfg2, 0x00)) return false;
    if (!hapWriteByte(chip, kAwRamAddrH, 0x08) || !hapWriteByte(chip, kAwRamAddrL, 0x00)) return false;
    if (!hapWriteRegData(chip, kAwRamData, kHapRamHeader, sizeof kHapRamHeader)) return false;
    for (uint32_t off = 0; off < sizeof kHapSineWaveform;) {
        uint32_t n = sizeof kHapSineWaveform - off;
        if (n > kHapI2cMaxWrite - 1) n = kHapI2cMaxWrite - 1;
        if (!hapWriteRegData(chip, kAwRamData, kHapSineWaveform + off, n)) return false;
        off += n;
    }
    if (!hapWriteBits(chip, kAwDetCfg2, 0x78, 0x00)) return false;
    if (!hapWriteBits(chip, kAwDetCfg1, 0x03, 0x01)) return false;
    IODelay(3000);
    if (!hapWriteBits(chip, kAwDetCfg1, 0x03, 0x00)) return false;
    if (!hapWriteBits(chip, kAwSysCtrl3, 1u << 2, 0)) return false;
    return true;
}

bool hapChipInit(unsigned chip) {
    // Software reset, then vendor AW8692X initialisation (24 kHz clock, analog/boost trims, protection).
    if (!hapWriteByte(chip, kAwRstCfg, 0xaa)) return false;
    IOSleep(3);
    if (!hapChipBaseConfig(chip)) return false;
    if (!hapChipRamInit(chip)) return false;
    return true;
}

// The AW86927 has no documented RTP FIFO flush register: STOP can leave unplayed FIFO data in place for a
// later GO.  A software reset (RSTCFG=0xaa) is the only documented way to guarantee an empty FIFO, so
// discard dirty state by resetting both chips and re-applying the base configuration (no SRAM upload).
bool hapRebaseBothChips() {
    if (!hapWriteByte(kHapRight, kAwRstCfg, 0xaa) || !hapWriteByte(kHapLeft, kAwRstCfg, 0xaa)) return false;
    IOSleep(3);
    if (!hapChipBaseConfig(kHapRight) || !hapChipBaseConfig(kHapLeft)) return false;
    gHapChipDirty[kHapRight] = false;
    gHapChipDirty[kHapLeft] = false;
    native_haptics_aw_stats[2] = native_haptics_aw_stats[2] + 1;
    return true;
}

bool hapRtpConfig(unsigned chip, uint32_t vmaxMv) {
    uint32_t gain = (vmaxMv * 0x80u + kHapVmaxMv / 2u) / kHapVmaxMv;
    if (!gain) gain = 1;
    if (gain > 0x80u) gain = 0x80u;
    // AUTO_BST=0, STOP_MODE=1 (STOP is immediate), BRK_EN=1, PLAY_MODE=RTP (1).
    if (!hapWriteBits(chip, kAwPlayCfg3, 0x1f, 0x0d)) return false;
    if (!hapWriteByte(chip, kAwPlayCfg1, 0xd0)) return false;        // boost mode, 8500 mV
    if (!hapWriteBits(chip, kAwVbatCtrl, 0x40, 0x00)) return false;  // software VBAT comp
    if (!hapWriteByte(chip, kAwPlayCfg2, (uint8_t)gain)) return false;
    return true;
}

// Issue GO to both chips back-to-back and wait until both report GLB_STATE=RTP_GO.  With an empty FIFO
// the AW86927 waits in RTP for data (it does not auto-standby until data has played and emptied), so
// RTPDATA is only ever written after this succeeds.
bool hapRtpGoBoth() {
    if (!hapWriteByte(kHapRight, kAwPlayCfg4, 0x01) || !hapWriteByte(kHapLeft, kAwPlayCfg4, 0x01)) return false;
    for (unsigned i = 0; i < kHapGoPollMs; ++i) {
        uint8_t gr = 0, gl = 0;
        if (!hapReadByte(kHapRight, kAwGlbRd5, &gr) || !hapReadByte(kHapLeft, kAwGlbRd5, &gl)) return false;
        native_haptics_stats[12] = (int32_t)(((uint32_t)gr << 8) | gl);
        if ((gr & 0x0f) == kAwGlbRtpGo && (gl & 0x0f) == kAwGlbRtpGo) {
            native_haptics_aw_stats[3] = native_haptics_aw_stats[3] + 1;
#ifndef NX_HAPTICS_HOST
            sheng_audio_event(SHENG_AUDIO_EV_AW_GO, gHapOutHead - gHapOutTail,
                              (uint32_t)native_haptics_aw_stats[3]);
#endif
            return true;
        }
        IOSleep(1);
    }
    native_haptics_aw_stats[7] = native_haptics_aw_stats[7] + 1;
    return false;
}

// STOP both chips back-to-back, bounded to kHapStopPollMs (never the old 100x2 ms per chip).  With
// STOP_MODE=1 they leave RTP immediately; if one does not, toggle its STANDBY bit.  A non-empty FIFO
// after STOP sets gHapChipDirty so the next begin (or recovery) resets the chip and cannot replay it.
bool hapRtpStopBoth() {
    if (!hapWriteByte(kHapRight, kAwPlayCfg4, 0x02) || !hapWriteByte(kHapLeft, kAwPlayCfg4, 0x02)) return false;
    bool rStop = false, lStop = false;
    for (unsigned i = 0; i < kHapStopPollMs && (!rStop || !lStop); ++i) {
        uint8_t gr = 0, gl = 0;
        if (!hapReadByte(kHapRight, kAwGlbRd5, &gr) || !hapReadByte(kHapLeft, kAwGlbRd5, &gl)) return false;
        native_haptics_stats[12] = (int32_t)(((uint32_t)gr << 8) | gl);
        if ((gr & 0x0f) == 0) rStop = true;
        if ((gl & 0x0f) == 0) lStop = true;
        if (!rStop || !lStop) IOSleep(1);
    }
    if (!rStop || !lStop) {
        if (!rStop) {
            if (!hapWriteBits(kHapRight, kAwSysCtrl3, 1u << 5, 1u << 5)) return false;
            if (!hapWriteBits(kHapRight, kAwSysCtrl3, 1u << 5, 0)) return false;
        }
        if (!lStop) {
            if (!hapWriteBits(kHapLeft, kAwSysCtrl3, 1u << 5, 1u << 5)) return false;
            if (!hapWriteBits(kHapLeft, kAwSysCtrl3, 1u << 5, 0)) return false;
        }
        native_haptics_aw_stats[5] = native_haptics_aw_stats[5] + 1;
        IOSleep(1);
    }
    uint8_t sr = 0, sl = 0;
    if (!hapReadByte(kHapRight, kAwSysSt2, &sr) || !hapReadByte(kHapLeft, kAwSysSt2, &sl)) return false;
    native_haptics_stats[11] = (int32_t)(((uint32_t)sr << 8) | sl);
    const bool dirtyR = !(sr & 1u), dirtyL = !(sl & 1u);
    if (dirtyR || dirtyL) native_haptics_aw_stats[6] = native_haptics_aw_stats[6] + 1;
    if (dirtyR) gHapChipDirty[kHapRight] = true;
    if (dirtyL) gHapChipDirty[kHapLeft] = true;
    return true;
}

bool hapStopBoth() {return hapRtpStopBoth();}

bool hapReadState() {
    uint8_t s[kHapChips] = {0, 0}, i[kHapChips] = {0, 0}, s2[kHapChips] = {0, 0}, g[kHapChips] = {0, 0}, p[kHapChips] = {0, 0};
    bool ok = true;
    for (unsigned chip = 0; chip < kHapChips; ++chip) {
        if (!hapReadByte(chip, kAwSysSt, &s[chip])) ok = false;
        if (!hapReadByte(chip, kAwSysInt, &i[chip])) ok = false;
        if (!hapReadByte(chip, kAwSysSt2, &s2[chip])) ok = false;
        if (!hapReadByte(chip, kAwGlbRd5, &g[chip])) ok = false;
        if (!hapReadByte(chip, kAwPlayCfg4, &p[chip])) ok = false;
    }
    native_haptics_stats[9] = (int32_t)(((uint32_t)s[kHapRight] << 8) | s[kHapLeft]);
    native_haptics_stats[10] = (int32_t)(((uint32_t)i[kHapRight] << 8) | i[kHapLeft]);
    native_haptics_stats[11] = (int32_t)(((uint32_t)s2[kHapRight] << 8) | s2[kHapLeft]);
    native_haptics_stats[12] = (int32_t)(((uint32_t)g[kHapRight] << 8) | g[kHapLeft]);
    native_haptics_stats[13] = (int32_t)(((uint32_t)p[kHapRight] << 8) | p[kHapLeft]);
    return ok;
}

bool hapWriteBothRtp(const uint8_t *data, uint32_t len) {
    if (!len || len > kHapBurst) return false;
    if (!hapWriteRegData(kHapRight, kAwRtpData, data, len)) return false;
    if (!hapWriteRegData(kHapLeft, kAwRtpData, data, len)) return false;
    return true;
}

bool hapWaitChipsEmpty(uint64_t samples, uint64_t startMs) {
    if (!samples) return true;
    const uint64_t duration = (samples * 1000ull + kHapChipRate - 1ull) / kHapChipRate;
    for (;;) {
        uint8_t r = 0, l = 0;
        if (!hapReadByte(kHapRight, kAwSysSt2, &r) || !hapReadByte(kHapLeft, kAwSysSt2, &l)) return false;
        native_haptics_stats[11] = (int32_t)(((uint32_t)r << 8) | l);
        const uint64_t now = hapNowMs();
        const uint64_t elapsed = now >= startMs ? now - startMs : 0;
        if ((r & 1u) && (l & 1u) && elapsed + 2u >= duration) return true;
        if (elapsed >= duration + 50u) return true;
        IOSleep(2);
    }
}

bool hapBootPulse() {
    native_haptics_stats[14] = 1;
    if (!hapRtpConfig(kHapRight, kHapVmaxMv) || !hapRtpConfig(kHapLeft, kHapVmaxMv)) return false;
    if (!hapRtpGoBoth()) return false;
    const uint64_t start = hapNowMs();
    for (uint32_t sent = 0; sent < kHapBootSamples;) {
        uint32_t n = kHapBootSamples - sent;
        if (n > kHapBurst) n = kHapBurst;
        uint8_t data[kHapBurst];
        for (uint32_t j = 0; j < n; ++j) data[j] = kHapSineWaveform[(sent + j) % sizeof kHapSineWaveform];
        if (!hapWriteBothRtp(data, n)) return false;
        sent += n;
    }
    if (!hapWaitChipsEmpty(kHapBootSamples, start)) return false;
    if (!hapStopBoth()) return false;
    native_haptics_stats[14] = 2;
    return true;
}

bool hapInit(bool pulse) {
    hapStep(2);
    if (!hapClocks() || !hapPins() || !hapGeni()) return false;
    hapStep(3);
    if (!hapChipDetect(kHapRight)) {hapFail(3, hapRegCode(true)); return false;}
    if (!hapChipDetect(kHapLeft)) {hapFail(3, hapRegCode(true)); return false;}
    hapStep(4);
    for (unsigned chip = 0; chip < kHapChips; ++chip) {
        if (!hapChipInit(chip)) {hapFail(4, hapRegCode(false)); return false;}
    }
    hapStep(5);
    (void)hapReadState();
    if (pulse) {
        hapStep(6);
        if (!hapBootPulse()) {hapFail(6, hapRegCode(false)); return false;}
        (void)hapReadState();
    }
    native_haptics_stats[15] = (int32_t)(kHapChipRate / 1000u);
    return true;
}

void hapResampleToOut() {
    if (gHapResDone) return;
    const uint32_t rate = gHapThreadRateHz ? gHapThreadRateHz : 8000u;
    const uint32_t head = __atomic_load_n(&gHapHead, __ATOMIC_ACQUIRE);
    uint32_t tail = __atomic_load_n(&gHapTail, __ATOMIC_RELAXED);
    const bool ending = gHapThreadEnding && gHapThreadDrain;
    uint64_t target = 0;
    if (ending) target = ((uint64_t)head * kHapChipRate + rate - 1u) / rate;
    while (gHapOutHead - gHapOutTail < kHapOutRing) {
        if (ending && gHapResOutCount >= target) {gHapResDone = true; break;}
        if (!head) {
            if (ending) gHapResDone = true;
            break;
        }
        uint64_t pos = (((uint64_t)gHapResOutCount * (uint64_t)rate) << 16) / kHapChipRate;
        uint64_t idx = pos >> 16;
        const uint32_t frac = (uint32_t)(pos & 0xffffu);
        const bool needNext = frac != 0;
        if (!ending) {
            if (needNext ? idx + 1 >= head : idx >= head) break;
        } else if (idx >= head) {
            idx = head - 1u;
        }
        const uint32_t i0 = (uint32_t)(idx & (kHapRingSamples - 1u));
        const int32_t s0 = (int8_t)gHapRing[i0];
        int32_t y = s0;
        if (needNext) {
            int32_t s1 = s0;
            if (idx + 1 < head) s1 = (int8_t)gHapRing[(uint32_t)((idx + 1) & (kHapRingSamples - 1u))];
            const int64_t diff = (int64_t)(s1 - s0) * (int64_t)frac;
            const int64_t rounded = (diff >= 0 ? diff + 32768 : diff - 32768) / 65536;
            y = s0 + (int32_t)rounded;
            if (y > 127) y = 127;
            if (y < -128) y = -128;
        }
        gHapOut[gHapOutHead & (kHapOutRing - 1u)] = (uint8_t)(int8_t)y;
        gHapOutHead++;
        gHapResOutCount++;
        if (ending) {
            if (gHapResOutCount >= target) {gHapResDone = true; break;}
        }
        const uint64_t nextPos = (((uint64_t)gHapResOutCount * (uint64_t)rate) << 16) / kHapChipRate;
        uint32_t newTail = (uint32_t)(nextPos >> 16);
        if (newTail > head) newTail = head;
        if (newTail > tail) tail = newTail;
    }
    if (ending && head) {
        const uint64_t targetNow = ((uint64_t)head * kHapChipRate + rate - 1u) / rate;
        if (gHapResOutCount >= targetNow) gHapResDone = true;
    } else if (ending && !head) {
        gHapResDone = true;
    }
    if (ending && gHapResDone) tail = head;
    if (tail != __atomic_load_n(&gHapTail, __ATOMIC_RELAXED))
        __atomic_store_n(&gHapTail, tail, __ATOMIC_RELEASE);
}

bool hapReadGlb(uint8_t *right, uint8_t *left) {
    uint8_t gr = 0, gl = 0;
    if (!hapReadByte(kHapRight, kAwGlbRd5, &gr) || !hapReadByte(kHapLeft, kAwGlbRd5, &gl)) return false;
    native_haptics_stats[12] = (int32_t)(((uint32_t)gr << 8) | gl);
    if (right) *right = gr;
    if (left) *left = gl;
    return true;
}

bool hapSubmitOut(unsigned *burstsDone) {
    unsigned bursts = 0;
    while (gHapOutHead != gHapOutTail && bursts < kHapMaxBurstsPerService) {
        uint8_t sr = 0, sl = 0;
        if (!hapReadByte(kHapRight, kAwSysSt, &sr) || !hapReadByte(kHapLeft, kAwSysSt, &sl)) return false;
        native_haptics_stats[9] = (int32_t)(((uint32_t)sr << 8) | sl);
        if ((sr & 0x08u) || (sl & 0x08u)) break; // almost full on either chip: wait for both
        uint32_t n = gHapOutHead - gHapOutTail;
        if (n > kHapBurst) n = kHapBurst;
        uint8_t data[kHapBurst];
        for (uint32_t i = 0; i < n; ++i)
            data[i] = gHapOut[(gHapOutTail + i) & (kHapOutRing - 1u)];
        if (!hapWriteBothRtp(data, n)) return false;
        gHapOutTail += n;
        gHapChipSubmitted += n;
        ++bursts;
    }
    if (burstsDone) *burstsDone = bursts;
    return true;
}

bool hapChipsEmpty() {
    uint8_t r = 0, l = 0;
    if (!hapReadByte(kHapRight, kAwSysSt2, &r) || !hapReadByte(kHapLeft, kAwSysSt2, &l)) return false;
    native_haptics_stats[11] = (int32_t)(((uint32_t)r << 8) | l);
    return (r & 1u) && (l & 1u);
}

int hapRuntimeFault(int step, int code) {
    hapFail(step, code);
    __atomic_store_n(&gHapReady, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHapStreamActive, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHapEndRequested, 1u, __ATOMIC_RELEASE);
    gHapThreadStreaming = false;
    gHapThreadPlaying = false;
    gHapThreadEnding = false;
    gHapThreadDrain = false;
    gHapResDone = false;
    gHapOutHead = gHapOutTail = 0;
    (void)hapStopBoth();
    (void)hapReadState();
    const uint32_t seq = __atomic_load_n(&gHapCmdSeq, __ATOMIC_ACQUIRE);
    __atomic_store_n(&gHapCmdResult, kHapErrNoDev, __ATOMIC_RELAXED);
    __atomic_store_n(&gHapAckSeq, seq, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gHapAckSeq);
    return kHapErrNoDev;
}

void hapWake() {
    __atomic_fetch_add(&gHapWakeSeq, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gHapWakeSeq);
}

void hapFinishStream() {
    __atomic_store_n(&gHapStreamActive, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHapEndRequested, 1u, __ATOMIC_RELEASE);
    gHapThreadStreaming = false;
    gHapThreadPlaying = false;
    gHapThreadEnding = false;
    gHapThreadDrain = false;
    gHapResDone = false;
    gHapOutHead = gHapOutTail = 0;
    __atomic_store_n(&gHapTail, __atomic_load_n(&gHapHead, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    (void)hapReadState();
    hapStep(7);
}

int hapHandleBegin() {
    if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) return kHapErrNoDev;
    const uint32_t rate = __atomic_load_n(&gHapReqRateHz, __ATOMIC_RELAXED);
    const uint32_t vmax = __atomic_load_n(&gHapReqVmaxMv, __ATOMIC_RELAXED);

    if (gHapThreadPlaying) {
        native_haptics_aw_stats[0] = native_haptics_aw_stats[0] + 1;
        if (!hapStopBoth()) return hapRuntimeFault(10, hapRegCode(false));
    }
    if (gHapChipDirty[kHapRight] || gHapChipDirty[kHapLeft]) {
        if (!hapRebaseBothChips()) return hapRuntimeFault(10, hapRegCode(false));
    }
    gHapThreadStreaming = false;
    gHapThreadPlaying = false;
    gHapThreadEnding = false;
    gHapThreadDrain = false;
    gHapResDone = false;
    gHapOutHead = gHapOutTail = 0;
    __atomic_store_n(&gHapHead, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHapTail, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHapStreamActive, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHapEndRequested, 0u, __ATOMIC_RELEASE);

    if (!hapRtpConfig(kHapRight, vmax) || !hapRtpConfig(kHapLeft, vmax))
        return hapRuntimeFault(10, hapRegCode(false));

    gHapThreadRateHz = rate;
    gHapThreadVmaxMv = vmax;
    gHapThreadStreaming = true;
    gHapThreadEnding = false;
    gHapThreadDrain = false;
    gHapThreadPlaying = false;
    gHapResOutCount = 0;
    gHapChipSubmitted = 0;
    gHapDrainEmptyStartMs = 0;
    gHapServiceBursts = 0;
    gHapStreamStartMs = hapNowMs();
    gHapLastActivityMs = gHapStreamStartMs;
    gHapLastStateMs = 0;
    __atomic_store_n(&gHapCurrentCapMv, vmax, __ATOMIC_RELEASE);
    __atomic_store_n(&gHapStreamActive, 1u, __ATOMIC_RELEASE);
    native_haptics_stats[15] = (int32_t)((((uint32_t)rate / 1000u) << 8) | (kHapChipRate / 1000u));
    hapStep(8);
    return 0;
}

int hapHandleEnd() {
    if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) return kHapErrNoDev;
    const bool drain = __atomic_load_n(&gHapReqDrain, __ATOMIC_RELAXED) != 0;
    __atomic_store_n(&gHapStreamActive, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHapEndRequested, 1u, __ATOMIC_RELEASE);
    if (!gHapThreadStreaming) return 0;
    if (!drain) {
        gHapOutHead = gHapOutTail = 0;
        __atomic_store_n(&gHapTail, __atomic_load_n(&gHapHead, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
        if (gHapThreadPlaying && !hapStopBoth()) return hapRuntimeFault(11, hapRegCode(false));
        hapFinishStream();
        return 0;
    }
    gHapThreadEnding = true;
    gHapThreadDrain = true;
    gHapDrainEmptyStartMs = 0;
    gHapLastActivityMs = hapNowMs();
    if (!gHapThreadPlaying) {
        const uint32_t head = __atomic_load_n(&gHapHead, __ATOMIC_ACQUIRE);
        const uint32_t tail = __atomic_load_n(&gHapTail, __ATOMIC_RELAXED);
        if (head == tail && gHapOutHead == gHapOutTail) {
            hapFinishStream();
        }
    }
    return 0;
}

int hapHandleStop() {
    if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) return kHapErrNoDev;
    const bool active = gHapThreadStreaming || gHapThreadPlaying;
    __atomic_store_n(&gHapStreamActive, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHapEndRequested, 1u, __ATOMIC_RELEASE);
    gHapOutHead = gHapOutTail = 0;
    uint32_t head = __atomic_load_n(&gHapHead, __ATOMIC_ACQUIRE);
    __atomic_store_n(&gHapTail, head, __ATOMIC_RELEASE);
    if (active) {
        if (gHapThreadPlaying && !hapStopBoth()) return hapRuntimeFault(11, hapRegCode(false));
        hapFinishStream();
    } else {
        hapStep(7);
    }
    return 0;
}

int hapExecuteCommand(uint32_t cmd) {
    switch (cmd) {
    case kHapCmdBegin: return hapHandleBegin();
    case kHapCmdEnd: return hapHandleEnd();
    case kHapCmdStop: return hapHandleStop();
    default: return kHapErrInval;
    }
}

void hapServiceStream() {
    if (!gHapThreadStreaming) return;
    uint64_t now = hapNowMs();
    if (now >= gHapStreamStartMs && now - gHapStreamStartMs >= kHapMaxStreamMs) {
        if (gHapThreadPlaying && !hapStopBoth()) {(void)hapRuntimeFault(11, hapRegCode(false)); return;}
        hapFinishStream();
        return;
    }

    hapResampleToOut();
    uint32_t outCount = gHapOutHead - gHapOutTail;
    const bool ending = gHapThreadEnding && gHapThreadDrain;

    if (gHapThreadPlaying) {
        // While draining with no output left, auto-STANDBY is the expected end state, not an underrun.
        const bool expectDrainedStandby = ending && outCount == 0;
        if (!expectDrainedStandby) {
            uint8_t gr = 0, gl = 0;
            if (!hapReadGlb(&gr, &gl)) {(void)hapRuntimeFault(10, hapRegCode(true)); return;}
            if ((gr & 0x0f) != kAwGlbRtpGo || (gl & 0x0f) != kAwGlbRtpGo) {
                // The FIFO played empty and the AW86927 auto-entered STANDBY.  Do not write RTPDATA in
                // standby or re-arm over old FIFO bytes.  If both chips are in STANDBY and report
                // FF_EMPTY there are no unplayed bytes: keep the intact base/RTP registers and let the
                // common path issue a fresh GO, avoiding RSTCFG + base config (~15 ms of I2C/sleep time
                // during which the next FIFO starves).  Only a dirty STOP or a chip not cleanly empty in
                // STANDBY needs the software-reset flush.
                native_haptics_aw_stats[1] = native_haptics_aw_stats[1] + 1;
                gHapThreadPlaying = false;
                const bool standbyEmpty = (gr & 0x0f) == 0 && (gl & 0x0f) == 0 && hapChipsEmpty();
                if (!standbyEmpty || gHapChipDirty[kHapRight] || gHapChipDirty[kHapLeft]) {
                    if (!hapRebaseBothChips()) {(void)hapRuntimeFault(10, hapRegCode(false)); return;}
                    if (!hapRtpConfig(kHapRight, gHapThreadVmaxMv) || !hapRtpConfig(kHapLeft, gHapThreadVmaxMv)) {
                        (void)hapRuntimeFault(10, hapRegCode(false)); return;
                    }
                }
                outCount = gHapOutHead - gHapOutTail;
            }
        }
    }

    if (!gHapThreadPlaying) {
        if (!outCount) {
            if (ending && gHapResDone) hapFinishStream();
            return;
        }
        const uint32_t prebuffer = kHapChipRate / 1000u * kHapPrebufferMs;
        if (!ending && outCount < prebuffer) return;
        if (!hapRtpGoBoth()) {(void)hapRuntimeFault(10, hapRegCode(false)); return;}
        gHapThreadPlaying = true;
        gHapPlayStartMs = hapNowMs();
        gHapLastActivityMs = gHapPlayStartMs;
    }

    unsigned bursts = 0;
    if (!hapSubmitOut(&bursts)) {(void)hapRuntimeFault(10, hapRegCode(false)); return;}
    gHapServiceBursts = bursts;
    if (bursts) gHapLastActivityMs = now;
    if (now >= gHapLastStateMs && now - gHapLastStateMs >= kHapStatePollMs) {
        (void)hapReadState();
        gHapLastStateMs = now;
    }

    if (ending) {
        outCount = gHapOutHead - gHapOutTail;
        const uint32_t head = __atomic_load_n(&gHapHead, __ATOMIC_ACQUIRE);
        const uint32_t tail = __atomic_load_n(&gHapTail, __ATOMIC_ACQUIRE);
        if (gHapResDone && outCount == 0 && tail == head) {
            // Non-blocking drain: check FF_EMPTY each millisecond; commands and a new begin preempt
            // immediately between polls.  Waiting is bounded from the last submitted sample, never
            // from the stream start, so a long stream cannot stall a later event.
            if (!gHapDrainEmptyStartMs) gHapDrainEmptyStartMs = now ? now : 1;
            if (hapChipsEmpty()) {
                if (gHapThreadPlaying && !hapStopBoth()) {(void)hapRuntimeFault(11, hapRegCode(false)); return;}
                hapFinishStream();
            } else if (now >= gHapDrainEmptyStartMs && now - gHapDrainEmptyStartMs >= kHapDrainEmptyTimeoutMs) {
                native_haptics_aw_stats[4] = native_haptics_aw_stats[4] + 1;
                if (gHapThreadPlaying && !hapStopBoth()) {(void)hapRuntimeFault(11, hapRegCode(false)); return;}
                hapFinishStream();
            }
        }
        return;
    }

    outCount = gHapOutHead - gHapOutTail;
    const uint32_t head = __atomic_load_n(&gHapHead, __ATOMIC_ACQUIRE);
    const uint32_t tail = __atomic_load_n(&gHapTail, __ATOMIC_ACQUIRE);
    if (!outCount && head == tail && now >= gHapLastActivityMs && now - gHapLastActivityMs >= kHapIdleStopMs) {
        if (hapChipsEmpty()) {
            if (gHapThreadPlaying && !hapStopBoth()) {(void)hapRuntimeFault(11, hapRegCode(false)); return;}
            hapFinishStream();
        }
    }
}

void hapThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nx-haptics");
    hapStep(1);
    unsigned mode = 1;
    if (PE_parse_boot_argn("nx-haptics", &mode, sizeof mode) && mode == 0) {hapStep(9); return;}
    // Leave the bootloader/fastboot hand-off and the board's early fan/PMIC rail votes time to settle.
    IOSleep(7500);
    if (!hapInit(mode == 1)) return;
    __atomic_store_n(&gHapCurrentCapMv, kHapVmaxMv, __ATOMIC_RELEASE);
    __atomic_store_n(&gHapHead, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHapTail, 0u, __ATOMIC_RELEASE);
    hapStep(7);
    __atomic_store_n(&gHapReady, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gHapAckSeq);

    for (;;) {
        // Capture the wake sequence before handling a command or servicing I2C.  If the audio
        // thread enqueues data while service is in progress, the changed sequence forces an
        // immediate pass instead of losing the wake and sleeping a full refill period.
        const uint32_t seen = __atomic_load_n(&gHapWakeSeq, __ATOMIC_ACQUIRE);
        const uint32_t seq = __atomic_load_n(&gHapCmdSeq, __ATOMIC_ACQUIRE);
        if (seq != __atomic_load_n(&gHapAckSeq, __ATOMIC_RELAXED)) {
            const uint32_t cmd = __atomic_load_n(&gHapCmd, __ATOMIC_RELAXED);
            int rc;
            if (__atomic_load_n(&gHapAbortSeq, __ATOMIC_ACQUIRE) == seq) rc = kHapErrIO;
            else rc = hapExecuteCommand(cmd);
            __atomic_store_n(&gHapCmdResult, rc, __ATOMIC_RELAXED);
            __atomic_store_n(&gHapAckSeq, seq, __ATOMIC_RELEASE);
            thread_wakeup((event_t)&gHapAckSeq);
            if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) return;
        }

        if (gHapThreadStreaming) {
            hapServiceStream();
            if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) return;
            // When a service pass filled its burst budget and more output is queued, keep draining
            // the backlog immediately rather than sleeping a refill interval between chunks.
            if (gHapThreadPlaying && gHapServiceBursts >= kHapMaxBurstsPerService &&
                gHapOutHead != gHapOutTail)
                continue;
        }

        if (__atomic_load_n(&gHapCmdSeq, __ATOMIC_ACQUIRE) != __atomic_load_n(&gHapAckSeq, __ATOMIC_RELAXED)) continue;
        if (__atomic_load_n(&gHapWakeSeq, __ATOMIC_ACQUIRE) != seen) continue;
        const uint32_t waitMs = gHapThreadStreaming ? kHapRefillMs : 1000u;
        assert_wait_timeout((event_t)&gHapWakeSeq, THREAD_UNINT, waitMs, kMillisecondScale);
        if (__atomic_load_n(&gHapWakeSeq, __ATOMIC_ACQUIRE) != seen ||
            __atomic_load_n(&gHapCmdSeq, __ATOMIC_ACQUIRE) != __atomic_load_n(&gHapAckSeq, __ATOMIC_RELAXED))
            clear_wait(current_thread(), THREAD_AWAKENED);
        else
            thread_block(THREAD_CONTINUE_NULL);
    }
}

int hapWaitCommand(uint32_t seq, uint32_t timeoutMs) {
    const uint64_t start = hapNowMs();
    for (;;) {
        if (__atomic_load_n(&gHapAckSeq, __ATOMIC_ACQUIRE) == seq)
            return __atomic_load_n(&gHapCmdResult, __ATOMIC_ACQUIRE);
        if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) return kHapErrNoDev;
        const uint64_t now = hapNowMs();
        const uint32_t elapsed = now >= start ? (uint32_t)(now - start) : 0;
        if (elapsed >= timeoutMs) return kHapErrIO;
        uint32_t remain = timeoutMs - elapsed;
        if (remain > 20u) remain = 20u;
        const uint32_t seen = __atomic_load_n(&gHapAckSeq, __ATOMIC_ACQUIRE);
        assert_wait_timeout((event_t)&gHapAckSeq, THREAD_UNINT, remain, kMillisecondScale);
        if (__atomic_load_n(&gHapAckSeq, __ATOMIC_ACQUIRE) != seen ||
            !__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE))
            clear_wait(current_thread(), THREAD_AWAKENED);
        else
            thread_block(THREAD_CONTINUE_NULL);
    }
}

int hapCommandLocked(uint32_t cmd, bool wait, uint32_t timeoutMs) {
    if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) return kHapErrNoDev;
    const uint32_t seq = __atomic_load_n(&gHapCmdSeq, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(&gHapCmd, cmd, __ATOMIC_RELAXED);
    __atomic_store_n(&gHapCmdResult, kHapErrNoDev, __ATOMIC_RELAXED);
    __atomic_store_n(&gHapCmdSeq, seq, __ATOMIC_RELEASE);
    hapWake();
    if (!wait) return 0;
    const int rc = hapWaitCommand(seq, timeoutMs);
    if (rc == kHapErrIO) __atomic_store_n(&gHapAbortSeq, seq, __ATOMIC_RELEASE);
    return rc;
}

void nx_haptics_probe() {
    if (!gHapApiLock) gHapApiLock = IOLockAlloc();
    if (!gHapApiLock) {hapFail(1, -12); return;}
    thread_t thread = nullptr;
    if (kernel_thread_start(hapThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else hapFail(1, -12);
}

// ---- Exported actuator API (C linkage, external even inside the anonymous namespace) ----

extern "C" int nx_haptics_ready(void) {
    return __atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE) ? 1 : 0;
}

extern "C" int nx_haptics_stream_begin(uint32_t rate_hz, uint32_t vmax_mv) {
    if (!gHapApiLock) return kHapErrNoDev;
    if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) return kHapErrNoDev;
    if (rate_hz != 8000 && rate_hz != 16000 && rate_hz != 24000 && rate_hz != 48000) return kHapErrInval;
    if (vmax_mv == 0) vmax_mv = kHapVmaxMv;
    uint32_t code = vmax_mv / kHapVmaxStepMv;
    if (!code) code = 1;
    const uint32_t maxCode = kHapVmaxMv / kHapVmaxStepMv;
    if (code > maxCode) code = maxCode;
    const uint32_t actualVmax = code * kHapVmaxStepMv;

    IOLockLock(gHapApiLock);
    if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) {
        IOLockUnlock(gHapApiLock);
        return kHapErrNoDev;
    }
    __atomic_store_n(&gHapReqRateHz, rate_hz, __ATOMIC_RELAXED);
    __atomic_store_n(&gHapReqVmaxMv, actualVmax, __ATOMIC_RELAXED);
    const int rc = hapCommandLocked(kHapCmdBegin, true, 1000);
    IOLockUnlock(gHapApiLock);
    return rc;
}

extern "C" int nx_haptics_stream_write(const int8_t *samples, uint32_t count) {
    if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) return kHapErrNoDev;
    if (!gHapApiLock) return kHapErrNoDev;
    if (!samples && count) return kHapErrInval;
    if (!count) return 0;
    if (!IOLockTryLock(gHapApiLock)) return kHapErrBusy;

    int rc;
    if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) rc = kHapErrNoDev;
    else if (!__atomic_load_n(&gHapStreamActive, __ATOMIC_ACQUIRE)) rc = kHapErrInval;
    else {
        const uint32_t head = __atomic_load_n(&gHapHead, __ATOMIC_RELAXED);
        const uint32_t tail = __atomic_load_n(&gHapTail, __ATOMIC_ACQUIRE);
        const uint32_t space = kHapRingSamples - (head - tail);
        const uint32_t take = count < space ? count : space;
        for (uint32_t i = 0; i < take; ++i)
            gHapRing[(head + i) & (kHapRingSamples - 1u)] = samples[i];
        if (take) {
            __atomic_store_n(&gHapHead, head + take, __ATOMIC_RELEASE);
            hapWake();
        }
        rc = (int)take;
    }
    IOLockUnlock(gHapApiLock);
    return rc;
}

extern "C" int nx_haptics_stream_end(int drain) {
    if (!gHapApiLock) return kHapErrNoDev;
    IOLockLock(gHapApiLock);
    if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) {
        IOLockUnlock(gHapApiLock);
        return kHapErrNoDev;
    }
    if (!__atomic_load_n(&gHapStreamActive, __ATOMIC_ACQUIRE)) {
        IOLockUnlock(gHapApiLock);
        return 0;
    }
    __atomic_store_n(&gHapReqDrain, drain ? 1 : 0, __ATOMIC_RELAXED);
    const int rc = hapCommandLocked(kHapCmdEnd, true, 500);
    IOLockUnlock(gHapApiLock);
    return rc;
}

extern "C" int nx_haptics_stop(void) {
    if (!gHapApiLock) return kHapErrNoDev;
    IOLockLock(gHapApiLock);
    if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) {
        IOLockUnlock(gHapApiLock);
        return kHapErrNoDev;
    }
    const int rc = hapCommandLocked(kHapCmdStop, true, 500);
    IOLockUnlock(gHapApiLock);
    return rc;
}

extern "C" uint32_t nx_haptics_cap_mv(void) {
    if (!__atomic_load_n(&gHapReady, __ATOMIC_ACQUIRE)) return 0;
    return __atomic_load_n(&gHapCurrentCapMv, __ATOMIC_ACQUIRE);
}
