// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J cooling fan and game-switch probe.
//
// Hardware facts from the live NX729J device tree:
//   fan: PM8550 SID 1, LPG channel at 0xeb00 (25 kHz, 40 us period), output on
//        PM8550 GPIO9 (block base 0x9000, function1), tach on TLMM GPIO174,
//        supply ldob16 (3.312 V).
//   switch: gpio-keys_nubia/game_sw on TLMM GPIO17 ("gpios") and GPIO85
//        ("gpion"), reported as EV_SW/SW_PEN_INSERTED in the vendor kernel.
//
// The HyperOS 3 port's rm_fan_helper mapped that switch to fan level 4.
// This probe configures the PM8550 LPG channel and GPIO9 with PWM off and cuts
// the fan AVDD rail (ldob16) at boot, so the fan stays off through the early
// boot stripes. It polls the two switch pins and starts the conservative level
// 2 only when the game switch is in its active position (raw 2: gpio17=0,
// gpio85=1; the resting/off position seen at boot is raw 1), or a manual
// sysctl override / sheng-fan=2 asks for it. No new boot argument is required;
// the existing sheng-buttons=1 enables it.
// sheng-fan=0 disables it, sheng-fan=2 forces the default level, and
// sheng-fan=3 forces off for diagnostics. Manual override levels remain 0..4.
//
// native_fan_stats:
//   [0] stage (positive progress, negative failed step)
//   [1] raw pins: gpio17 | gpio85<<1 | tach<<2 | active<<3
//   [2] applied level (0..4)
//   [3] switch state changes applied
//   [4] rail result (1 command database found, 2 verified off, 3 verified on, 4 PWM off with rail held by another voter)
//   [5] PM8550 LPG subtype read back
//   [6] LPG register writes accepted
//   [7] LPG register writes failed
//   [8] PM8550 GPIO9 register writes accepted
//   [9] APIDs: GPIO9 | LPG << 8
//   [10] last error/readback code
//   [11] PM8550 GPIO9 MODE_CTL readback | DIG_OUT_SOURCE_CTL << 8
//   [12] PM8550 LPG SIZE_CLK readback
//   [13] PM8550 LPG ENABLE_CONTROL readback
//   [14] PM8550 LPG PWM_VALUE readback
//   [15] tach register readback
//   [16..18] live, last on and last off L16: status:enable:actual millivolts
//   [19..23] last tach burst edges, cumulative edges, boosts, faults, pull:divider:type
constexpr uint64_t kFanCmdDb = 0x81c60000ULL;
constexpr uint64_t kFanCmdDbSize = 0x20000;
constexpr uint64_t kFanRsc = 0x17a20000ULL;
constexpr uint8_t kFanPm8550Sid = 1;
constexpr uint32_t kFanGpioPpid = 0x190;   // SID 1, high address 0x90 (GPIO9 block)
constexpr uint32_t kFanLpgPpid = 0x1eb;    // SID 1, high address 0xeb (LPG0)
constexpr uint16_t kFanGpioBase = 0x9000;
constexpr uint16_t kFanLpgBase = 0xeb00;
constexpr unsigned kFanSwitchA = 17;
constexpr unsigned kFanSwitchB = 85;
constexpr unsigned kFanTachPin = 174;
constexpr uint32_t kFanLevel = 2;

Window gFanTlmmA = {}, gFanTlmmB = {}, gFanTlmmTach = {};
int gFanGpioApid = -1, gFanLpgApid = -1, gFanLdoApid = -1;
uint8_t gFanLpgSubtype = 0;
int gFanApplied = -1;
volatile uint32_t gFanControlApplied = 0;
// Runtime controls for the NX control API / side-switch function:
// gFanOverride: -1 follow the side switch (or switch mode), 0..4 manual level (set by UI/sysctl);
// gSideSwitchMode: 0 = fan switch (vendor default), 1 = iOS ring/silent switch (HID Consumer/Telephony bit 4);
// gRingerRing: last reported ring/silent state (1 ring, 0 silent).
volatile int32_t gFanOverride = -1;
volatile int32_t gSideSwitchMode = 0;
/* gRingerRing is defined in ButtonProbe.cpp before buttonsThread uses it. */
void nx_buttons_ringer_changed(int ring);   // ButtonProbe.cpp: sends report 2 with bit 4 (ring/silent)

void fanStep(int step) {native_fan_stats[0] = step;}
void fanFail(int step, int code) {native_fan_stats[0] = -step; native_fan_stats[10] = code;}

uint32_t fanRead32(volatile uint32_t *base, uint32_t offset) {return base[offset / 4];}
void fanWrite32(volatile uint32_t *base, uint32_t offset, uint32_t value) {
    base[offset / 4] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

int fanFindApid(uint32_t ppid) {
    for (uint32_t i = 0; i < gApids; ++i) {
        const uint32_t map = gCore.va[(BR_APID_MAP + 4 * i) / 4];
        if (!map || ((map >> 8) & 0xfff) != ppid) continue;
        if (((map >> 24) & 1) && (gCnfg.va[(BR_CNFG_OWNER + 4 * i) / 4] & 7u) == gArb.ee) return (int)i;
    }
    return -1;
}

int fanPmicRead(int apid, uint16_t addr, uint8_t *value) {
    if (apid < 0) return 1;
    return br_read8(gObs.va, &gArb, apid, (uint8_t)(addr & 0xff), value);
}

int fanPmicWrite(int apid, uint16_t addr, uint8_t value) {
    if (apid < 0) return 1;
    const int rc = br_write8(gChn.va, apid, (uint8_t)(addr & 0xff), value);
    if (rc) native_fan_stats[7] = native_fan_stats[7] + 1;
    else native_fan_stats[6] = native_fan_stats[6] + 1;
    return rc;
}

void fanRelease(Window &w) {
    if (w.map) {w.map->release(); w.map = nullptr;}
    w.va = nullptr;
}

// ldob16 is the fan's 3.312 V AVDD rail (pm_humu_l16). Vote it through the
// apps RSC's active TCS2, following the same QcomRpmh sequence as the NX
// headphone and touch probes. The delay at thread start avoids racing the
// audio probe's brief TCS2 use at boot.
Window gFanRscWindow = {};
QcomRpmhResource gFanLdob16 = {};
QcomRscLayout gFanRscLayout = {};
bool gFanRailMapped = false;

// PM8550 LDOs are at C1..D1, not 40..50. The recovery driver's L16
// off/on/off readbacks at SID 1 D008/D046/D043:D042 were 03:00:0000,
// 87:80:0cf0, 03:00:0000. D040 is only the requested voltage.
bool fanRailMatches(bool enabled) {
    uint8_t st, en, lo, hi;
    if (fanPmicRead(gFanLdoApid, 0x08, &st) || fanPmicRead(gFanLdoApid, 0x46, &en) ||
        fanPmicRead(gFanLdoApid, 0x42, &lo) || fanPmicRead(gFanLdoApid, 0x43, &hi)) {
        native_fan_stats[16] = -1;
        return false;
    }
    const unsigned mv = lo | (unsigned(hi) << 8);
    native_fan_stats[16] = int32_t((uint32_t(st) << 24) | (uint32_t(en) << 16) | mv);
    return enabled ? ((st & en & 0x80) && mv == 3312) : (!((st | en) & 0x80) && !mv);
}

bool fanRailSend(bool enabled) {
    volatile uint32_t *const r = gFanRscWindow.va;
    const uint32_t base = gFanLdob16.address;
    // Reassert the complete active vote on every start. Never write the
    // regulator directly over SPMI; the physical peripheral is read-only here.
    const uint32_t addresses[] = {base + 8, base, base + 4};
    const uint32_t values[] = {7, 3312, enabled ? 1u : 0u};
    const unsigned first = enabled ? 0 : 2;
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(&gFanRscLayout, 2, addresses + first, values + first, 3 - first, writes, 16);
    if (!n) {fanFail(2, -6); return false;}
    // Same shared TCS2 as QcomSdx70Mpss::sendRscActive. SPI 5 services
    // TCS1 only. Some DRV windows read zero, so verify at the PMIC.
    const uint32_t en = fanRead32(r, 0xd00);
    if (en & 4u) fanWrite32(r, 0xd00, en & ~4u);
    const uint32_t tcs = 0xd00 + 2 * gFanRscLayout.tcs_stride;
    for (unsigned i = 0; i < 1000 && !(fanRead32(r, tcs + gFanRscLayout.status) & 1u); ++i) IODelay(10);
    for (unsigned i = 0; i < n; ++i) fanWrite32(r, 0xd00 + writes[i].offset, writes[i].value);
    for (unsigned i = 0; i < 50; ++i) {
        IOSleep(1);
        if (fanRead32(r, 0xd00 + gFanRscLayout.irq_status) & 4u) break;
        bool done = fanRead32(r, tcs + gFanRscLayout.status) & 1u;
        for (unsigned c = 0; done && c < 3 - first; ++c)
            done = fanRead32(r, tcs + c * gFanRscLayout.cmd_stride + gFanRscLayout.cmd_data + 4) & (1u << 16);
        if (done || (i >= 1 && fanRailMatches(enabled))) break;
    }
    const unsigned m = qcom_rpmh_finish(&gFanRscLayout, 2, writes, 16);
    for (unsigned i = 0; i < m; ++i) fanWrite32(r, 0xd00 + writes[i].offset, writes[i].value);
    for (unsigned i = 0; i < 10; ++i) {
        if (fanRailMatches(enabled)) return true;
        IOSleep(1);
    }
    return false;
}

bool fanRailSet(bool enabled) {
    // TCS2 is shared with the audio/USB rail votes and the baseband power
    // wake owner. Serialize every TCS2 transaction with Sheng's AppsSmmuLock.
    AppsSmmuLock tcsOwner;
    if (!tcsOwner.ready()) {fanFail(2, -16); return false;}
    if (!gFanRailMapped) {
        struct CmdDbCopy {
            uint8_t *bytes = static_cast<uint8_t *>(IOMallocData(kFanCmdDbSize));
            ~CmdDbCopy() {if (bytes) IOFreeData(bytes, kFanCmdDbSize);}
        } copy;
        uint8_t *const db = copy.bytes;
        if (!db) {fanFail(2, -12); return false;}
        Window dbw = {};
        if (!mapWindow(dbw, kFanCmdDb, kFanCmdDbSize)) {fanFail(2, -13); return false;}
        for (uint64_t i = 0; i < kFanCmdDbSize; i += 4) {
            const uint32_t w = fanRead32(dbw.va, (uint32_t)i);
            memcpy(db + i, &w, 4);
        }
        fanRelease(dbw);
        if (qcom_cmd_db_find(db, kFanCmdDbSize, "ldob16", &gFanLdob16)) {fanFail(2, -2); return false;}
        native_fan_stats[4] = 1;
        if (!mapWindow(gFanRscWindow, kFanRsc, 0x10000)) {fanFail(2, -14); return false;}
        const uint32_t drv = gFanRscWindow.va[0];
        gFanRscLayout = qcom_rsc_layout(drv ? drv : 0x30000u);
        gFanRailMapped = true;
    }
    native_fan_stats[4] = 1;
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        if (attempt) IOSleep(2);
        if (fanRailSend(enabled)) {
            native_fan_stats[4] = enabled ? 3 : 2;
            native_fan_stats[enabled ? 17 : 18] = native_fan_stats[16];
            return true;
        }
    }
    native_fan_stats[enabled ? 17 : 18] = native_fan_stats[16];
    fanFail(2, enabled ? -5 : -7);
    return false;
}

bool fanLpgWrite(uint16_t off, uint8_t value);
bool fanLpgRead(uint16_t off, uint8_t *value);
bool fanLpgConfigure();

bool fanPins() {
    const uint32_t inputPullUp = tb_pin_cfg(0, TB_DRIVE_6MA) | 3u;
    if (!mapWindow(gFanTlmmA, TB_TLMM_BASE + tb_tlmm_ctl(kFanSwitchA), 0x1000) ||
        !mapWindow(gFanTlmmB, TB_TLMM_BASE + tb_tlmm_ctl(kFanSwitchB), 0x1000) ||
        !mapWindow(gFanTlmmTach, TB_TLMM_BASE + tb_tlmm_ctl(kFanTachPin), 0x1000)) {
        fanFail(3, -15);
        return false;
    }
    fanWrite32(gFanTlmmA.va, 0, inputPullUp);
    fanWrite32(gFanTlmmB.va, 0, inputPullUp);
    fanWrite32(gFanTlmmTach.va, 0, tb_pin_cfg(0, 7) | 3u); // vendor GPIO174: 16 mA, input/pull-up
    return true;
}

bool fanPmic() {
    gFanGpioApid = fanFindApid(kFanGpioPpid);
    gFanLpgApid = fanFindApid(kFanLpgPpid);
    native_fan_stats[9] = (int32_t)((uint32_t)(gFanGpioApid & 0xff) | (uint32_t)(gFanLpgApid & 0xff) << 8);
    if (gFanGpioApid < 0 || gFanLpgApid < 0) {fanFail(4, -2); return false;}
    // Like WifiProbe's pmicApid(), observation does not require IRQ ownership.
    for (uint32_t i = 0; i < gApids; ++i) {
        const uint32_t map = gCore.va[(BR_APID_MAP + 4 * i) / 4];
        if (((map >> 8) & 0xfff) != 0x1d0) continue;
        uint8_t type, sub;
        if (!fanPmicRead(i, 4, &type) && !fanPmicRead(i, 5, &sub) && type == 4 && sub == 0x93) {
            gFanLdoApid = int(i);
            break;
        }
    }
    if (gFanLdoApid < 0) {fanFail(4, -8); return false;}

    // PM8550 GPIO9 is an LV/MV GPIO: MODE_CTL (0x40) only selects the
    // direction (1 = digital output); function select and output-high live in
    // LV_MV_DIG_OUT_SOURCE_CTL (0x44): func1 = index 2, output-high = bit 7
    // -> 0x82. Register layout from Linux pinctrl-spmi-gpio.
    static const struct {uint16_t off; uint8_t value;} gpio[] = {
        {0x41, 0x00},   // DIG_VIN_CTL: power-source 0
        {0x42, 0x04},   // DIG_PULL_CTL: vendor GPIO9 pull-down
        {0x45, 0x03},   // DIG_OUT_CTL: push-pull, high drive
        {0x40, 0x01},   // MODE_CTL: digital output
        {0x44, 0x82},   // LV/MV DIG_OUT_SOURCE_CTL: func1 (LPG PWM), output high
        {0x46, 0x80},   // EN_CTL: master enable
    };
    unsigned accepted = 0;
    for (const auto &g : gpio) {
        if (fanPmicWrite(gFanGpioApid, (uint16_t)(kFanGpioBase + g.off), g.value)) {fanFail(4, g.off); return false;}
        accepted++;
    }
    (void)accepted;
    uint8_t mode = 0, source = 0, subtype = 0;
    if (fanPmicRead(gFanGpioApid, (uint16_t)(kFanGpioBase + 0x40), &mode)) {fanFail(4, -4); return false;}
    if (fanPmicRead(gFanGpioApid, (uint16_t)(kFanGpioBase + 0x44), &source)) {fanFail(4, -5); return false;}
    native_fan_stats[8] = 1;
    native_fan_stats[11] = (int32_t)((uint32_t)mode | ((uint32_t)source << 8));
    if (fanPmicRead(gFanLpgApid, (uint16_t)(kFanLpgBase + 0x05), &subtype)) {fanFail(5, -5); return false;}
    gFanLpgSubtype = subtype;
    native_fan_stats[5] = subtype;
    if (!fanLpgConfigure()) return false;
    return true;
}

bool fanLpgWrite(uint16_t off, uint8_t value) {
    return fanPmicWrite(gFanLpgApid, (uint16_t)(kFanLpgBase + off), value) == 0;
}

bool fanLpgRead(uint16_t off, uint8_t *value) {
    return fanPmicRead(gFanLpgApid, (uint16_t)(kFanLpgBase + off), value) == 0;
}

// Program the single PM8550 LPG channel for a 25 kHz fan PWM. The high-res
// subtype is the normal PM8550 configuration (8-bit resolution, 19.2 MHz
// clock, divide by 3: 256 * 3 / 19.2 MHz = 40 us, exactly 25 kHz).
bool fanLpgConfigure() {
    uint8_t typeConfig = 0;
    if (!fanLpgRead(0x43, &typeConfig)) {fanFail(6, -6); return false;}
    if (!fanLpgWrite(0x40, 0)) {fanFail(6, 0x40); return false;}
    if (gFanLpgSubtype == 0x0c) {          // LPG_SUBTYPE_HI_RES_PWM
        if (!fanLpgWrite(0x41, 0x03)) {fanFail(6, 0x41); return false;}   // 19.2 MHz, 8-bit resolution
        if (!fanLpgWrite(0x42, 0x20)) {fanFail(6, 0x42); return false;}   // pre-div 3, exponent 0
    } else if (gFanLpgSubtype == 0x0b) {   // LPG_SUBTYPE_PWM: Linux lpg_calc_freq picks 6-bit, 19.2 MHz, pre-div 3, exp 2 (~39.4 us)
        if (!fanLpgWrite(0x41, 0x03)) {fanFail(6, 0x41); return false;}   // 19.2 MHz, 6-bit resolution
        if (!fanLpgWrite(0x42, 0x22)) {fanFail(6, 0x42); return false;}   // pre-div 3, exponent 2
    } else {
        // Unknown LPG type: leave the fan off and report the subtype.
        fanFail(6, 0x100 | gFanLpgSubtype);
        return false;
    }
    if (!fanLpgWrite(0x43, (uint8_t)(typeConfig & ~0x20u))) {fanFail(6, 0x43); return false;}
    return true;
}

bool fanSetLevel(int level) {
    if (level < 0) level = 0;
    if (level > 4) level = 4;
    uint16_t duty = 0;
    if (level) {
        if (gFanLpgSubtype == 0x0c) duty = (uint16_t)((uint32_t)level * 51u);  // 20/40/60/80 % of 255
        else if (gFanLpgSubtype == 0x0b) {
            // Vendor fan_level_set requests period=40000 ns, duty=level*8000 ns.
            // Linux lpg_calc_duty: duty * 19.2MHz / (1e9 * prediv3 * (1<<2)).
            duty = (uint16_t)(((uint64_t)level * 8000ull * 19200000ull) / (1000000000ull * 3ull * 4ull));
        } else return false;
    }
    // Follow Linux leds-qcom-lpg lpg_apply(): disable glitch removal,
    // program pattern/frequency/value/control, write the PWM sync register,
    // re-write the value for the PWM-mode erratum, then restore glitch removal.
    uint8_t typeConfig = 0;
    if (!fanLpgRead(0x43, &typeConfig)) {fanFail(7, 0x43); return false;}
    if (!fanLpgWrite(0x43, (uint8_t)(typeConfig & ~0x20u)) || !fanLpgWrite(0x40, 0)) {fanFail(7, 0x40); return false;}
    if (gFanLpgSubtype == 0x0c) {
        if (!fanLpgWrite(0x41, 0x03) || !fanLpgWrite(0x42, 0x20)) {fanFail(7, 0x41); return false;}
    } else if (gFanLpgSubtype == 0x0b) {
        if (!fanLpgWrite(0x41, 0x03) || !fanLpgWrite(0x42, 0x22)) {fanFail(7, 0x41); return false;}
    } else {
        fanFail(7, 0x100 | gFanLpgSubtype);
        return false;
    }
    if (!fanLpgWrite(0x44, (uint8_t)(duty & 0xff)) || !fanLpgWrite(0x45, (uint8_t)(duty >> 8)) ||
        !fanLpgWrite(0x46, level ? 0xa4 : 0x24)) {
        fanFail(7, level);
        return false;
    }
    if (level && (!fanLpgWrite(0x44, (uint8_t)(duty & 0xff)) || !fanLpgWrite(0x45, (uint8_t)(duty >> 8)))) {
        fanFail(7, 0x100 | level);
        return false;
    }
    if (!fanLpgWrite(0x47, 0x01) ||
        !fanLpgWrite(0x43, level ? (uint8_t)(typeConfig | 0x20u) : (uint8_t)(typeConfig & ~0x20u))) {
        fanFail(7, 0x47);
        return false;
    }
    uint8_t sizeClk, ctrl, lo, hi, div, pull, type;
    if (!fanLpgRead(0x41, &sizeClk) || !fanLpgRead(0x42, &div) || !fanLpgRead(0x43, &type) ||
        !fanLpgRead(0x46, &ctrl) || !fanLpgRead(0x44, &lo) || !fanLpgRead(0x45, &hi) ||
        fanPmicRead(gFanGpioApid, 0x42, &pull)) {fanFail(7, -9); return false;}
    native_fan_stats[12] = sizeClk;
    native_fan_stats[13] = ctrl;
    native_fan_stats[14] = lo | (hi << 8);
    native_fan_stats[23] = (pull << 16) | (div << 8) | type;
    if ((ctrl & 0x80) != (level ? 0x80 : 0) || native_fan_stats[14] != duty ||
        (level && (pull != 4 || sizeClk != 3 || div != (gFanLpgSubtype == 0x0b ? 0x22 : 0x20)))) {
        fanFail(7, -10); return false;
    }
    gFanApplied = level;
    gFanControlApplied = (uint32_t)level;
    native_fan_stats[2] = level;
    return true;
}

// Sample in short bursts only when running. Count transitions, not RPM:
// scheduling jitter can miss pulses. Preserve the last burst across switch-off.
unsigned fanTachEdges() {
    unsigned prev = fanRead32(gFanTlmmTach.va, 4) & 1u, edges = 0;
    for (unsigned i = 0; i < 160; ++i) {
        IOSleep(1);
        const unsigned pin = fanRead32(gFanTlmmTach.va, 4) & 1u;
        edges += pin != prev;
        prev = pin;
    }
    native_fan_stats[19] = int32_t(edges);
    native_fan_stats[20] = int32_t(uint32_t(native_fan_stats[20]) + edges);
    return edges;
}

bool fanStop() {
    // L16 is shared with the FM tuner and another subsystem can enable it
    // while this driver believes the fan is off. Disabling the LPG output
    // still stops the motor; do not retry the rail forever or leave stage=-2.
    const bool railOff = fanRailSet(false);
    const bool pwmOff = fanSetLevel(0);
    if (pwmOff) {
        gFanApplied = 0;
        gFanControlApplied = 0;
        native_fan_stats[4] = railOff ? 2 : 4;
        native_fan_stats[10] = 0;
        fanStep(4);
        return true;
    }
    gFanApplied = -1;
    return false;
}

void fanThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nx-fan");
    fanStep(1);
    unsigned mode = 1;
    if (PE_parse_boot_argn("sheng-fan", &mode, sizeof mode)) {
        if (mode == 0) {fanStep(9); return;}
    }
    fanStep(2);
    if (!fanPins()) return;
    fanStep(3);
    // ButtonProbe::setup() runs on a separate thread and owns the SPMI maps/gApids used by fanFindApid(). Wait (bounded) until its
    // arbiter state is published; otherwise a scheduling race leaves gApids==0 and the fan/switch thread exits at stage -4.
    for (unsigned waited = 0; waited < 10000; waited += 10) {
        if (__atomic_load_n(&gButtonsArbReady, __ATOMIC_ACQUIRE)) break;
        const int32_t bstage = __atomic_load_n(&native_buttons_stats[0], __ATOMIC_ACQUIRE);
        if (bstage < 0) {fanFail(4, native_buttons_stats[8]); return;}
        IOSleep(10);
    }
    if (!__atomic_load_n(&gButtonsArbReady, __ATOMIC_ACQUIRE)) {fanFail(4, -2); return;}
    if (!fanPmic()) return;
    fanStep(4);
    // Immediate boot default: wait (bounded) for the audio probe's brief TCS2 vote, then cut the fan rail before stopping
    // the PWM, matching the vendor driver's nb_fan_power_set()/fan_level_set(0) order.
    for (unsigned waited = 0; waited < 5000; waited += 10) {
        const int32_t astage = __atomic_load_n(&native_audio_stats[0], __ATOMIC_RELAXED);
        if (astage >= 60 || astage < 0) break;
        IOSleep(10);
    }
    (void)fanStop();
    uint32_t lastSwitch = 0xff, stableSwitch = 0xff, changes = 0;
    unsigned stableCount = 0;
    int lastRinger = -1;
    int lastDemand = -1;
    unsigned attempts = 0, ticks = 0, quiet = 0;
    for (;;) {
        const uint32_t a = fanRead32(gFanTlmmA.va, 4) & 1u;
        const uint32_t b = fanRead32(gFanTlmmB.va, 4) & 1u;
        const uint32_t tach = fanRead32(gFanTlmmTach.va, 4) & 1u;
        const uint32_t sw = a | b << 1;
        const uint32_t raw = sw | tach << 2;
        native_fan_stats[1] = (int32_t)(raw | ((gFanControlApplied ? 1u : 0u) << 3));
        native_fan_stats[15] = (int32_t)tach;
        // Stabilise only the two switch lines: the tachometer toggles while the fan spins and must not hide a switch change.
        if (sw != lastSwitch) {
            lastSwitch = sw;
            stableCount = 0;
        } else if (stableCount < 4) {
            stableCount++;
        }
        if (stableCount == 4 && sw != stableSwitch) stableSwitch = sw;
        // The switch is a two-line Nubia input with complementary contacts. At the resting/off hardware position the vendor
        // input driver logged state=0 and the pins read gpio17=1,gpio85=0 (raw 1); the active position is the opposite
        // (raw 2). Recompute the level every tick so sysctl overrides and side-switch mode take effect while stationary.
        // The raw bits stay in the log for qualification.
        if (stableSwitch != 0xff) {
            const bool active = (stableSwitch == 2u);
            const int overrideLevel = __atomic_load_n(&gFanOverride, __ATOMIC_RELAXED);
            const int switchMode = __atomic_load_n(&gSideSwitchMode, __ATOMIC_RELAXED);
            const int level = (mode == 2 || mode == 3) ? (mode == 2 ? (int)kFanLevel : 0) :
                              overrideLevel >= 0 && overrideLevel <= 4 ? overrideLevel :
                              (switchMode == 1 ? 0 : (active ? (int)kFanLevel : 0));
            if (level != lastDemand) {lastDemand = level; attempts = ticks = quiet = 0;}
            if (level != gFanApplied && (!level || attempts < 3)) {
                bool ok = false;
                if (level) {
                    ++attempts;
                    if (fanRailSet(true)) {
                        IOSleep(10);
                        ok = fanSetLevel(level);
                    }
                } else ok = fanStop();
                if (ok) {
                    fanStep(4);
                    native_fan_stats[10] = 0;
                    ++changes;
                } else {
                    native_fan_stats[22] = native_fan_stats[22] + 1;
                    if (level) (void)fanStop();
                    IOSleep(200);
                }
                native_fan_stats[3] = (int32_t)changes;
            } else if (level && gFanApplied == level && ++ticks >= (quiet ? 4u : 10u)) {
                ticks = 0;
                if (!fanRailMatches(true)) {
                    native_fan_stats[22] = native_fan_stats[22] + 1;
                    (void)fanStop();
                    fanFail(8, -12);
                    ticks = quiet = 0;
                } else {
                    const unsigned edges = fanTachEdges();
                    if (edges >= 2) quiet = 0;
                    else if (!quiet) {
                        // Do not cut a verified PWM output solely because the
                        // tachometer reports no pulses. Some hubs only pulse
                        // above a threshold or need a longer start. Give a
                        // stalled rotor one bounded kick at the vendor's
                        // highest level, then keep the requested level until
                        // the switch changes or PWM/rail readback fails.
                        quiet = 1;
                        if (level < 4) {
                            native_fan_stats[21] = native_fan_stats[21] + 1;
                            bool ok = fanSetLevel(4);
                            if (ok) {IOSleep(250); ok = fanSetLevel(level);}
                            if (!ok) {
                                native_fan_stats[22] = native_fan_stats[22] + 1;
                                (void)fanStop();
                                fanFail(8, -13);
                                ticks = quiet = 0;
                            }
                        }
                    }
                }
            } else if (!level && ++ticks >= 40) {
                ticks = 0;
                if (!fanRailMatches(false)) (void)fanStop();
            }
            // In ringer mode the physical switch drives iOS silent mode, not the fan. Report ring (1) / silent (0) to HID whenever
            // the switch mode or the switch position changes.
            const int ring = switchMode == 1 ? (active ? 0 : 1) : 1;
            if (ring != lastRinger) {
                lastRinger = ring;
                __atomic_store_n(&gRingerRing, ring, __ATOMIC_RELAXED);
                nx_buttons_ringer_changed(ring);
            }
        }
        IOSleep(50);
    }
}

void nx_fan_probe() {
    thread_t thread = nullptr;
    if (kernel_thread_start(fanThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else fanFail(1, -12);
}
