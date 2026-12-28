// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J back RGB LED probe (Awinic AW22xxx on QUP1 SE0 I2C).
//
// Hardware facts from package/firmware/nx729j.dts and the Nubia vendor
// AW22xxx driver:
//   i2c@a80000 (QUP1 SE0), address 0x6a, pins gpio28 SDA / gpio29 SCL,
//   reset gpio14, irq gpio15, nubia_ver gpio7.
//   The chip keeps its firmware in internal flash; Android already validated
//   and loaded it.  This probe verifies the chip revision and firmware BIST
//   value and then applies the vendor's own effect blob for the back light.
//   It never erases or programs the chip's flash.
//
// native_led_stats:
//   [0] stage (positive progress, negative failed step)
//   [1] chip id register 0x00
//   [2] BIST status 0x05 << 16 | BIST word
//   [3] I2C writes accepted
//   [4] I2C writes failed
//   [5] I2C reads failed
//   [6] input pins: nubia_ver<<1 | irq
//   [7] GENI identity: proto << 24 | clock config (or error)
//   [8] GCC vote readback
//   [9] GCC RCG DFS status (0x18024)
//   [10] last error/register
//   [11] MCUCTR (0x04) readback
//   [12] IMAX (0x0b) readback
//   [13] TASK0 (0x05) readback
//   [14] GCR (0x02) readback
//   [15] config bytes sent (or 0x100 | config index on failure)
constexpr uint64_t kLedGcc = 0x00100000ULL;
constexpr uint64_t kLedSe = 0x00a80000ULL;
constexpr uint64_t kLedGcc18 = kLedGcc + 0x18000ULL;
constexpr uint64_t kLedGcc23 = kLedGcc + 0x23000ULL;
constexpr uint64_t kLedGccVote = kLedGcc + 0x52000ULL;
constexpr uint32_t kLedVote = 0x52008;
constexpr uint32_t kLedVoteBits = (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << 22);
constexpr uint32_t kLedRcgCmd = 0x18010;
constexpr uint32_t kLedRcgCfg = 0x18014;
constexpr uint32_t kLedRcgDfsCmd = 0x18024;
constexpr uint32_t kLedRcgPerf0 = 0x1802c;
constexpr uint32_t kLedRcgPerfM0 = 0x1806c;
constexpr uint32_t kLedRcgPerfN0 = 0x180ac;
constexpr uint32_t kLedSclCounters = (5u << 20) | (11u << 10) | 22u;
// Runtime effect selection (vendor aw22xxx effect numbers): 0 off (m_led_off), 1 fan RGB on (default),
// 2 fan RGB off, 4 left red on, 5 left red off, 6 right blue on, 7 right blue off, 8 left red + right blue on.
volatile int32_t gLedEffect = 1;
volatile int32_t gLedAppliedEffect = 0;
constexpr uint32_t kLedClkCfg = (2u << 4) | 1u;
constexpr uint32_t kLedHaltWrapM = 0x2327c;
constexpr uint32_t kLedHaltWrapS = 0x23280;
constexpr uint32_t kLedHaltWrapCore = 0x23284;
constexpr uint32_t kLedHaltWrapCore2x = 0x23294;
constexpr uint32_t kLedHaltS0 = 0x18004;

Window gLedTlmmReset = {}, gLedTlmmIrq = {}, gLedTlmmVer = {}, gLedTlmmSda = {}, gLedTlmmScl = {};
Window gLedGccLow = {}, gLedGcc18 = {}, gLedGcc23 = {}, gLedGccVote = {}, gLedSeWin = {};
GeniI2c gLedBus{};

void ledStep(int step) {native_led_stats[0] = step;}
void ledFail(int step, int code) {native_led_stats[0] = -step; native_led_stats[10] = code;}

uint32_t ledRd32(volatile uint32_t *base, uint32_t offset) {return base[offset / 4];}
void ledWr32(volatile uint32_t *base, uint32_t offset, uint32_t value) {
    base[offset / 4] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t ledIoRead(void *ctx, uint32_t reg) {return ledRd32(reinterpret_cast<volatile uint32_t *>(ctx), reg);}
void ledIoWrite(void *ctx, uint32_t reg, uint32_t value) {ledWr32(reinterpret_cast<volatile uint32_t *>(ctx), reg, value);}

// One GENI I2C write (register, value) or read of one register.
bool ledI2cWrite(uint8_t reg, uint8_t value) {
    uint8_t bytes[2] = {reg, value};
    if (geni_i2c_start_write_bytes(&gLedBus, bytes, 2)) {native_led_stats[4] = native_led_stats[4] + 1; return false;}
    for (int stageLeft = 3; stageLeft > 0;) {
        for (unsigned i = 0; i < 1000; ++i) {
            const int r = geni_i2c_poll(&gLedBus);
            if (r == GeniDone) {native_led_stats[3] = native_led_stats[3] + 1; return true;}
            if (r == GeniFailed) {native_led_stats[4] = native_led_stats[4] + 1; return false;}
            IODelay(20);
        }
        const int r = geni_i2c_timeout(&gLedBus);
        if (r != GeniPending) {
            if (r == GeniDone) {native_led_stats[3] = native_led_stats[3] + 1; return true;}
            break;
        }
        stageLeft--;
    }
    native_led_stats[4] = native_led_stats[4] + 1;
    return false;
}
bool ledI2cRead(uint8_t reg, uint8_t *value) {
    if (geni_i2c_start_read_bytes(&gLedBus, &reg, 1, 1)) {native_led_stats[5] = native_led_stats[5] + 1; return false;}
    for (int stageLeft = 3; stageLeft > 0;) {
        for (unsigned i = 0; i < 1000; ++i) {
            const int r = geni_i2c_poll(&gLedBus);
            if (r == GeniDone) {*value = gLedBus.data; return true;}
            if (r == GeniFailed) {native_led_stats[5] = native_led_stats[5] + 1; return false;}
            IODelay(20);
        }
        const int r = geni_i2c_timeout(&gLedBus);
        if (r != GeniPending) {
            if (r == GeniDone) {*value = gLedBus.data; return true;}
            break;
        }
        stageLeft--;
    }
    native_led_stats[5] = native_led_stats[5] + 1;
    return false;
}
bool ledWriteBits(uint8_t reg, uint8_t mask, uint8_t bits) {
    uint8_t old = 0;
    if (!ledI2cRead(reg, &old)) return false;
    return ledI2cWrite(reg, (uint8_t)((old & mask) | bits));
}

// QUP1 SE0 clock: GCC branch vote, 19.2 MHz DFS level 0, TLMM pins and GENI I2C setup.
bool ledClocks() {
    if (!mapWindow(gLedGccLow, kLedGcc, 0x1000) || !mapWindow(gLedGcc18, kLedGcc18, 0x3000) ||
        !mapWindow(gLedGcc23, kLedGcc23, 0x1000) || !mapWindow(gLedGccVote, kLedGccVote, 0x1000)) {
        ledFail(2, -12);
        return false;
    }
    // GPLL0 enable is already voted by the other QUP users; retain the original
    // enable so SE0's RCG can use the common TCXO source.
    ledWr32(gLedGccVote.va, 0x18, ledRd32(gLedGccVote.va, 0x18) | 1u);
    for (unsigned i = 0; i < 10000 && !(ledRd32(gLedGccLow.va, 0) & (1u << 31)); ++i) IODelay(10);
    // Disable SE0's branch vote while changing its RCG, matching clk-rcg2.
    ledWr32(gLedGccVote.va, 0x008, ledRd32(gLedGccVote.va, 0x008) & ~(1u << 22));
    __asm__ volatile("dsb sy" ::: "memory");
    // DFS level 0 = TCXO 19.2 MHz: parent 0, bypass mode, hidden divider 1.
    ledWr32(gLedGcc18.va, kLedRcgPerf0 & 0xfff, 1u);
    ledWr32(gLedGcc18.va, kLedRcgPerfM0 & 0xfff, 0);
    ledWr32(gLedGcc18.va, kLedRcgPerfN0 & 0xfff, 0);
    uint32_t cfg = ledRd32(gLedGcc18.va, kLedRcgCfg & 0xfff);
    cfg = (cfg & ~((0x1fu) | (0x7u << 8) | (0x3u << 12) | (1u << 20))) | 1u;
    ledWr32(gLedGcc18.va, kLedRcgCfg & 0xfff, cfg);
    ledWr32(gLedGcc18.va, kLedRcgCmd & 0xfff, ledRd32(gLedGcc18.va, kLedRcgCmd & 0xfff) | 1u);
    for (unsigned i = 0; i < 500 && (ledRd32(gLedGcc18.va, kLedRcgCmd & 0xfff) & 1u); ++i) IODelay(1);
    ledWr32(gLedGcc18.va, kLedRcgDfsCmd & 0xfff, 1u);   // DFS enable, level 0
    ledWr32(gLedGccVote.va, 0x008, ledRd32(gLedGccVote.va, 0x008) | kLedVoteBits);
    __asm__ volatile("dsb sy" ::: "memory");
    bool ready = false;
    for (unsigned i = 0; i < 2000 && !ready; ++i) {
        ready = true;
        const uint32_t wrap[] = {kLedHaltWrapM, kLedHaltWrapS, kLedHaltWrapCore, kLedHaltWrapCore2x};
        for (uint32_t reg : wrap) {
            const uint32_t v = ledRd32(((reg >> 12) == 0x23) ? gLedGcc23.va : gLedGcc18.va, reg & 0xfff);
            if ((v & (1u << 31)) && !(v & 2u)) ready = false;
        }
        const uint32_t s0 = ledRd32(gLedGcc18.va, kLedHaltS0 & 0xfff);
        if ((s0 & (1u << 31)) && !(s0 & 2u)) ready = false;
        if (!ready) IODelay(10);
    }
    native_led_stats[8] = (int32_t)ledRd32(gLedGccVote.va, 0x008);
    native_led_stats[9] = (int32_t)ledRd32(gLedGcc18.va, kLedRcgDfsCmd & 0xfff);
    if (!ready) {ledFail(2, -110); return false;}
    return true;
}

bool ledPins() {
    if (!mapWindow(gLedTlmmReset, TB_TLMM_BASE + tb_tlmm_ctl(14), 0x1000) ||
        !mapWindow(gLedTlmmIrq, TB_TLMM_BASE + tb_tlmm_ctl(15), 0x1000) ||
        !mapWindow(gLedTlmmVer, TB_TLMM_BASE + tb_tlmm_ctl(7), 0x1000) ||
        !mapWindow(gLedTlmmSda, TB_TLMM_BASE + tb_tlmm_ctl(28), 0x1000) ||
        !mapWindow(gLedTlmmScl, TB_TLMM_BASE + tb_tlmm_ctl(29), 0x1000)) {
        ledFail(1, -15);
        return false;
    }
    const uint32_t inputPullUp = tb_pin_cfg(0, TB_DRIVE_6MA) | 3u;
    const uint32_t outPin = tb_pin_cfg(0, TB_DRIVE_6MA) | 3u | (1u << 9);
    // Reset/inactive state, then hardware reset pulse (vendor: low 1 ms, high 1 ms).
    ledWr32(gLedTlmmReset.va, 0, outPin);
    ledWr32(gLedTlmmReset.va, 4, 0);
    IODelay(1000);
    ledWr32(gLedTlmmReset.va, 4, 2);
    IODelay(1000);
    ledWr32(gLedTlmmIrq.va, 0, inputPullUp);
    ledWr32(gLedTlmmVer.va, 0, inputPullUp);
    ledWr32(gLedTlmmSda.va, 0, tb_pin_cfg(1, 0) | 3u);
    ledWr32(gLedTlmmScl.va, 0, tb_pin_cfg(1, 0) | 3u);
    native_led_stats[6] = (int32_t)(((ledRd32(gLedTlmmVer.va, 4) & 1u) << 1) | (ledRd32(gLedTlmmIrq.va, 4) & 1u));
    return true;
}

bool ledGeni() {
    if (!mapWindow(gLedSeWin, kLedSe, 0x4000)) {ledFail(3, -16); return false;}
    const uintptr_t se = reinterpret_cast<uintptr_t>(gLedSeWin.va);
    const uint32_t revision = ledRd32(gLedSeWin.va, 0x68);
    const uint32_t proto = (revision >> 8) & 0xffu;
    if (proto != GENI_PROTO_I2C) {native_led_stats[7] = (int32_t)(proto << 24); ledFail(3, -22); return false;}
    ledWr32(gLedSeWin.va, 0x28, ledRd32(gLedSeWin.va, 0x28) | 0x7fu);
    ledWr32(gLedSeWin.va, 0xe30, ledRd32(gLedSeWin.va, 0xe30) | 0xfu);
    ledWr32(gLedSeWin.va, 0x24, 0x7fu);
    ledWr32(gLedSeWin.va, 0x20, 1u);
    ledWr32(gLedSeWin.va, 0xe18, 0);
    ledWr32(gLedSeWin.va, 0x7c, 0);                    // SE_GENI_CLK_SEL: DFS level 0 (19.2 MHz)
    ledWr32(gLedSeWin.va, 0x48, kLedClkCfg);           // GENI_SER_M_CLK_CFG: 400 kHz divider
    ledWr32(gLedSeWin.va, 0x278, kLedSclCounters);     // I2C SCL high/low/cycle counters
    const GeniIo io = {ledIoRead, ledIoWrite, reinterpret_cast<void *>(se)};
    uint32_t config = 0;
    if (geni_i2c_prepare(&gLedBus, &io, 0x6a, &config)) {
        native_led_stats[7] = (int32_t)((revision & 0xffffffu) | ((uint32_t)(ledRd32(gLedSeWin.va, 0x48) & 0xffffffu) << 0));
        ledFail(3, -5);
        return false;
    }
    native_led_stats[7] = (int32_t)config;
    return true;
}

// Vendor Awinic cfg blob (fan_led_on.bin from the device's vendor partition):
// page 0, AUDCTR=3, then six task/level pairs switched by MCUCTR=7.
const uint8_t kLedFanOn[] = {
    0xff,0x00,0x0c,0x03,
    0x05,0xac,0x06,0xff,0x04,0x07,
    0x05,0xad,0x06,0xff,0x04,0x07,
    0x05,0xae,0x06,0xff,0x04,0x07,
    0x05,0xcc,0x06,0xff,0x04,0x07,
    0x05,0xcd,0x06,0xff,0x04,0x07,
    0x05,0xce,0x06,0xff,0x04,0x07,
};
const uint8_t kLedFanOff[] = {
    0xff,0x00,0x0c,0x03,0x05,0xac,0x06,0x00,0x04,0x07,0x05,0xad,0x06,0x00,0x04,0x07,
    0x05,0xae,0x06,0x00,0x04,0x07,0x05,0xcc,0x06,0x00,0x04,0x07,0x05,0xcd,0x06,0x00,
    0x04,0x07,0x05,0xce,0x06,0x00,0x04,0x07,
};
const uint8_t kLedMOff[] = {0xff,0x00,0x0c,0x00,0x05,0x01};
const uint8_t kLedRedOn[] = {
    0xff,0x00,0x0c,0x00,0x05,0xa9,0x06,0xff,0x04,0x07,0x05,0xaa,0x06,0x00,0x04,0x07,
    0x05,0xab,0x06,0x00,0x04,0x07,0x05,0xc9,0x06,0xaa,0x04,0x07,0x05,0xca,0x06,0x00,
    0x04,0x07,0x05,0xcb,0x06,0x00,0x04,0x07,
};
const uint8_t kLedRedOff[] = {
    0xff,0x00,0x0c,0x00,0x05,0xa9,0x06,0x00,0x04,0x07,0x05,0xaa,0x06,0x00,0x04,0x07,
    0x05,0xab,0x06,0x00,0x04,0x07,0x05,0xc9,0x06,0x00,0x04,0x07,0x05,0xca,0x06,0x00,
    0x04,0x07,0x05,0xcb,0x06,0x00,0x04,0x07,
};
const uint8_t kLedBlueOn[] = {
    0xff,0x00,0x0c,0x00,0x05,0xa0,0x06,0x00,0x04,0x07,0x05,0xa1,0x06,0x00,0x04,0x07,
    0x05,0xa2,0x06,0xff,0x04,0x07,0x05,0xc0,0x06,0x00,0x04,0x07,0x05,0xc1,0x06,0x00,
    0x04,0x07,0x05,0xc2,0x06,0xaa,0x04,0x07,
};
const uint8_t kLedBlueOff[] = {
    0xff,0x00,0x0c,0x00,0x05,0xa0,0x06,0x00,0x04,0x07,0x05,0xa1,0x06,0x00,0x04,0x07,
    0x05,0xa2,0x06,0x00,0x04,0x07,0x05,0xc0,0x06,0x00,0x04,0x07,0x05,0xc1,0x06,0x00,
    0x04,0x07,0x05,0xc2,0x06,0x00,0x04,0x07,
};
// Vendor lamp_init[] sequence: page 0, soft reset, clock/imax/task defaults.
const uint8_t kLedLampInit[] = {
    0xff,0x00,0x02,0x01,0x0c,0x00,0x0b,0x05,0x05,0x01,
    0x04,0x01,0x09,0x01,0x04,0x03,0x05,0x41,
};

bool ledSendBlob(const uint8_t *blob, unsigned bytes) {
    for (unsigned i = 0; i + 1 < bytes; i += 2) {
        if (!ledI2cWrite(blob[i], blob[i + 1])) {ledFail(7, blob[i]); return false;}
        if (blob[i] == 0x02 && (blob[i + 1] & 1u)) IOSleep(2);   // GCR chip-enable delay
    }
    return true;
}

bool ledSendEffect(int effect) {
    const uint8_t *blob = kLedFanOn;
    unsigned bytes = sizeof kLedFanOn;
    switch (effect) {
    case 0: blob = kLedMOff; bytes = sizeof kLedMOff; break;
    case 1: blob = kLedFanOn; bytes = sizeof kLedFanOn; break;
    case 2: blob = kLedFanOff; bytes = sizeof kLedFanOff; break;
    case 4: blob = kLedRedOn; bytes = sizeof kLedRedOn; break;
    case 5: blob = kLedRedOff; bytes = sizeof kLedRedOff; break;
    case 6: blob = kLedBlueOn; bytes = sizeof kLedBlueOn; break;
    case 7: blob = kLedBlueOff; bytes = sizeof kLedBlueOff; break;
    case 8:
        if (!ledSendBlob(kLedRedOn, sizeof kLedRedOn)) return false;
        blob = kLedBlueOn; bytes = sizeof kLedBlueOn; break;
    default: blob = kLedFanOn; bytes = sizeof kLedFanOn; break;
    }
    if (!ledSendBlob(blob, bytes)) return false;
    gLedAppliedEffect = effect;
    native_led_stats[15] = (int32_t)bytes;
    return true;
}

bool ledApply() {
    uint8_t reset = 0, chip = 0, bist = 0, bistLo = 0, bistHi = 0;
    // Page 0, software reset, chip ID check.
    if (!ledI2cWrite(0xff, 0)) {ledFail(4, 0xff); return false;}
    if (!ledI2cWrite(0x01, 0x55)) {ledFail(4, 0x01); return false;}
    IOSleep(2);
    if (!ledI2cRead(0x01, &reset) || reset != 0x76) {ledFail(4, 0x101); return false;}
    if (!ledI2cRead(0x00, &chip)) {ledFail(4, 0x00); return false;}
    native_led_stats[1] = chip;
    if (chip != 0x18 && chip != 0x27) {ledFail(4, 0x200 | chip); return false;}
    // Verify the preloaded firmware (the Ubuntu/Android side already programmed it).
    if (!ledWriteBits(0x02, (uint8_t)~1u, 1u)) {ledFail(5, 0x02); return false;}
    IOSleep(2);
    if (!ledWriteBits(0x04, (uint8_t)~1u, 1u)) {ledFail(5, 0x04); return false;}
    const uint16_t fwLen = 17437;
    if (!ledI2cWrite(0x22, (uint8_t)(((fwLen - 1) >> 8) & 0xff)) ||
        !ledI2cWrite(0x21, (uint8_t)((fwLen - 1) & 0xff)) ||
        !ledI2cWrite(0x24, 0x07)) {ledFail(5, 0x24); return false;}
    IOSleep(5);
    if (!ledI2cRead(0x24, &bist) || bist != 0x05) {
        native_led_stats[2] = bist;
        ledFail(5, 0x300 | bist);
        return false;
    }
    if (!ledI2cRead(0x25, &bistLo) || !ledI2cRead(0x26, &bistHi)) {ledFail(5, 0x25); return false;}
    const uint16_t bistWord = (uint16_t)(bistLo | ((uint16_t)bistHi << 8));
    native_led_stats[2] = (int32_t)((0x05u << 16) | bistWord);
    (void)ledI2cWrite(0x24, 0);
    // Vendor aw22xxx_led_init(): reset, enable, set initial 30 mA current, disable.
    if (!ledI2cWrite(0x01, 0x55)) {ledFail(6, 0x01); return false;}
    IOSleep(2);
    if (!ledWriteBits(0x02, (uint8_t)~1u, 1u)) {ledFail(6, 0x02); return false;}
    IOSleep(2);
    if (!ledI2cWrite(0xff, 0) || !ledI2cWrite(0x0b, 4)) {ledFail(6, 0x0b); return false;}
    if (!ledWriteBits(0x02, (uint8_t)~1u, 0u)) {ledFail(6, 0x02); return false;}
    IOSleep(2);
    // First effect applies lamp_init then the selected effect program, then 40 mA imax
    // (the vendor driver calls aw22xxx_imax_cfg with index 9 after every cfg load).
    const int want = __atomic_load_n(&gLedEffect, __ATOMIC_RELAXED);
    if (!ledSendBlob(kLedLampInit, sizeof kLedLampInit)) return false;
    if (!ledSendEffect(want)) return false;
    if (!ledI2cWrite(0xff, 0) || !ledI2cWrite(0x0b, 0x0e)) {ledFail(7, 0x0b); return false;}
    IOSleep(20);
    uint8_t v = 0;
    if (ledI2cRead(0x04, &v)) native_led_stats[11] = v;
    if (ledI2cRead(0x0b, &v)) native_led_stats[12] = v;
    if (ledI2cRead(0x05, &v)) native_led_stats[13] = v;
    if (ledI2cRead(0x02, &v)) native_led_stats[14] = v;
    return true;
}

void ledThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nx-led");
    ledStep(1);
    // Let the touch/audio clock users and the TCS2 rail sequences settle first.
    IOSleep(5500);
    if (!ledPins()) return;
    if (!ledClocks()) return;
    if (!ledGeni()) return;
    ledStep(4);
    if (!ledApply()) return;
    ledStep(8);
    // Stay alive to apply runtime effect requests from the UI/control API.
    for (;;) {
        const int want = __atomic_load_n(&gLedEffect, __ATOMIC_RELAXED);
        if (want != gLedAppliedEffect) {
            if (ledSendBlob(kLedLampInit, sizeof kLedLampInit) && ledSendEffect(want)) {
                if (!ledI2cWrite(0xff, 0) || !ledI2cWrite(0x0b, 0x0e)) ledFail(7, 0x0b);
                IOSleep(100);
            } else {
                ledFail(9, want);
                IOSleep(1000);
            }
        } else {
            IOSleep(100);
        }
    }
}

void nx_led_probe() {
    thread_t thread = nullptr;
    if (kernel_thread_start(ledThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else ledFail(1, -12);
}
