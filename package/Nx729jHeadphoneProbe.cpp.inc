// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J 3.5 mm headphone playback (sheng-audio mode 16, also serving the iOS audio service):
//   - TX SoundWire side from Sheng's working WCD938x probe: ldob15 + reset, PRM votes, TX macro/SWR master, codec init registers;
//   - RX SoundWire side as the earlier discovery probe: RX core clock, LPI pins, RX macro clocks, RX master and slave enumeration;
//   - RX macro AIF1 -> RX0/RX1 interpolators -> HPHL/HPHR route and SWR class-H port, from the vendor lpass-cdc-rx-macro driver;
//   - SWR RX master/slave data ports and bank switch, from the vendor kalama-port-config/rx_swr_ch_map and swr-mstr-ctrl;
//   - WCD938x DAC/class-H/PA enable/disable from Nx729jWcd938x.c (vendor wcd938x/wcd-clsh);
//   - DSP AudioReach headphone graphs (CODEC_DMA_RX0) and the ShengAudio service consumed by the HAL plug-in.
//
// native_nx_headphone[16]: [0] stage (negative step on failure), [1] error/last PRM status, [2] TX SCP id, [3] RX PRM status,
// [4] RX master version, [5] RX link status, [6] RX slave status, [7] RX enum DEV_ID_1, [8] RX enum DEV_ID_2, [9] RX SoundWire dev,
// [10] WCD938x init stage, [11] WCD938x HPH stage, [12] RX datapath state (0 none, 1 up, 2 down, negative failed), [13] TX SoundWire
// dev, [14] RX macro path ready, [15] service published.
// native_nx_headphone_swr[8]: [0] action (1 enable, 2 disable), [1] MCP_STATUS before, [2] MCP_STATUS after, [3] frame ctrl written,
// [4] frame ctrl readback, [5] slave SCP bank/control readback (0xff if no answer), [6] bank-switch failures, [7] last result (0 ok,
// negative step: -1 no link/device, -2 slave port write failed, -3 bank did not switch, -4 frame ctrl readback mismatch).

static Region nxRxMacro;
static Swr nxRxSwr;
static uint8_t nxTxDev, nxRxDev;
static NxWcdOps nxWcdOps;
static bool nxRxPortsUp;
static bool nxWcdActive;
static int nxRxDatapathLast;

static void nxStage(uint32_t s) {native_nx_headphone[0] = s; stage((int)s);}
static void nxFail(int step, int error) {
    native_nx_headphone[0] = (uint32_t)-step;
    native_nx_headphone[1] = (uint32_t)error;
    fail(step);
}

static uint8_t nxRxNextId() {nxRxSwr.id = nxRxSwr.id < 14 ? nxRxSwr.id + 1 : 0; return nxRxSwr.id;}
static bool nxSwrRxWrite(uint8_t dev, uint16_t reg, uint8_t value) {
    const uintptr_t m = nxRxSwr.r.va;
    for (unsigned i = 0; i < 100 && ((rd32(m, 0x5050) >> 8) & 0x1f) >= 8; ++i) IODelay(50);
    wr32(m, 0x5020, swrPack(value, dev, nxRxNextId(), reg));
    return true;
}
static bool nxSwrRxRead(uint8_t dev, uint16_t reg, uint8_t *value) {
    const uintptr_t m = nxRxSwr.r.va;
    const uint8_t id = nxRxNextId();
    wr32(m, 0x5024, swrPack(1, dev, id, reg));
    for (unsigned i = 0; i < 200; ++i) {
        if ((rd32(m, 0x5050) >> 16) & 0x1f) {
            const uint32_t v = rd32(m, 0x5040);
            if (((v >> 8) & 0xf) == id) {*value = (uint8_t)v; return true;}
            wr32(m, 0x308, 1);
            break;
        }
        IODelay(50);
    }
    return false;
}
static uint8_t nxSwrDevFromStatus(uintptr_t m) {
    const uint32_t slaves = rd32(m, 0x1090);
    for (unsigned dev = 1; dev < 11; ++dev) if ((slaves >> (2 * dev)) & 3u) return (uint8_t)dev;
    return 0;
}

// WCD938x CSR access: the TX SoundWire command FIFO reaches the codec's TX half, as the microphone path already uses it.
static int nxWcdWriteCb(void *, uint16_t reg, uint8_t value) {
    native_nx_audio_start[1] = 0x10000u | reg;
    return swrWrite(nxTxDev, reg, value) ? 0 : -1;
}
static int nxWcdReadCb(void *, uint16_t reg, uint8_t *value) {
    if (!value) return -1;
    native_nx_audio_start[1] = reg;
    return swrRead(nxTxDev, reg, value) ? 0 : -1;
}
static void nxWcdDelayCb(void *, uint32_t us) {
    if (us >= 1000) IOSleep((us + 999) / 1000);
    else if (us) IODelay(us);
}
static int nxPortWriteCb(void *, uint16_t reg, uint8_t value) {return nxSwrRxWrite(nxRxDev, reg, value) ? 0 : -1;}

// LPASS RX macro register map seen from the kernel: macro offset = vendor register - RX_START_OFFSET (0x1000).
static constexpr uint32_t kNxRxMacroSize = 0x2000;

static bool nxRxRegUpdate(uint32_t reg, uint32_t mask, uint32_t value) {
    if (!nxRxMacro.va) return false;
    wr32(nxRxMacro.va, reg, (rd32(nxRxMacro.va, reg) & ~mask) | (value & mask));
    return true;
}
static void nxRxMacroMute(bool mute) {
    if (!nxRxMacro.va) return;
    uint32_t readback = 0;
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t base = NX_RX_MACRO_RX0_BASE + i * NX_RX_MACRO_RX_PATH_STRIDE;
        nxRxRegUpdate(base + NX_RX_MACRO_PATH_CTL, 0x10, mute ? 0x10 : 0x00);
        nxRxRegUpdate(base + NX_RX_MACRO_MIX_CTL, 0x10, mute ? 0x10 : 0x00);
        readback |= ((rd32(nxRxMacro.va, base + NX_RX_MACRO_PATH_CTL) >> 4) & 1u) << (2 * i);
        readback |= ((rd32(nxRxMacro.va, base + NX_RX_MACRO_MIX_CTL) >> 4) & 1u) << (2 * i + 1);
    }
    __atomic_store_n(&native_nx_headphone_pcm[4], readback, __ATOMIC_RELAXED);
    if (readback != (mute ? 0xfu : 0u)) __atomic_add_fetch(&native_nx_headphone_pcm[5], 1u, __ATOMIC_RELAXED);
}
// Route AIF1 PCM through RX0/RX1 interpolators to HPHL/HPHR with class-H, matching vendor rx-macro DAPM for 48 kHz stereo with
// companders, HD2, idle detection and FIR disabled (the driver defaults). Starts muted; nxRxMacroMute(false) after the WCD PA is up.
static bool nxRxMacroPathConfigure() {
    if (!nxRxMacro.va) return false;
    // MCLK, the single-rate FS counter and the SWR clock reset pulse were already programmed in nxHeadphoneHardware() before
    // the RX SoundWire master started; do not pulse SWR_CTL again here because that would reset a link that is already enumerated.
    // lpass_cdc_rx_macro_reg_init + enable_interp_clk + hphdelay_lutbypass + droop_setting + config_classh for HPHL/HPHR.
    for (unsigned n = 0; n < sizeof nx_rx_macro_common_ops / sizeof nx_rx_macro_common_ops[0]; ++n)
        nxRxRegUpdate(nx_rx_macro_common_ops[n].offset, nx_rx_macro_common_ops[n].mask, nx_rx_macro_common_ops[n].value);
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t base = NX_RX_MACRO_RX0_BASE + i * NX_RX_MACRO_RX_PATH_STRIDE;
        for (unsigned n = 0; n < sizeof nx_rx_macro_path_ops / sizeof nx_rx_macro_path_ops[0]; ++n)
            nxRxRegUpdate(base + nx_rx_macro_path_ops[n].offset, nx_rx_macro_path_ops[n].mask, nx_rx_macro_path_ops[n].value);
    }
    // Primary mixers: INT0 INP0 = RX0 (index 5), INT1 INP0 = RX1 (index 6); other inputs zero.
    wr32(nxRxMacro.va, NX_RX_MACRO_INT0_CFG0, 0x05);
    wr32(nxRxMacro.va, NX_RX_MACRO_INT0_CFG1, 0x00);
    wr32(nxRxMacro.va, NX_RX_MACRO_INT1_CFG0, 0x06);
    wr32(nxRxMacro.va, NX_RX_MACRO_INT1_CFG1, 0x00);
    return true;
}

// RX SoundWire master port configuration (vendor swr-mstr-registers/swrm_copy_data_port_config): master port n is 1-based.
static void nxRxMasterPortConfig(const NxWcdRxPort &p, uint8_t bank, bool enable) {
    const uintptr_t m = nxRxSwr.r.va;
    uint16_t regs[8];
    uint32_t values[8];
    const unsigned n = nx_swr_master_port_plan(&p, bank, enable, regs, values);
    for (unsigned i = 0; i < n; ++i) wr32(m, regs[i], values[i]);
}
static void nxRxBroadcast(uint16_t reg, uint8_t value, uint8_t id) {
    const uintptr_t m = nxRxSwr.r.va;
    for (unsigned i = 0; i < 100 && ((rd32(m, 0x5050) >> 8) & 0x1f) >= 8; ++i) IODelay(50);
    wr32(m, 0x5020, swrPack(value, 0x0f, id, reg));
}
// Enable/disable the active RX HPH data port (the CLSH port is not connected in
// CLS_AB_LOHIFI, matching vendor wcd938x_enable_clsh()) in the inactive SoundWire bank, then frame-shape/bank-switch broadcast as
// swrm_slvdev_datapath_control() does. With ports active the vendor shape is 50 rows x 16 columns at 9.6 MHz master / 4 kHz frame
// sync: ssp_period = 19.2 MHz / (50 * 16 * 4 kHz) = 6 -> FRAME_CTRL 0x0005000f, broadcast 0x0f. With no active ports disable
// returns to 50x2: ssp_period = 19.2 MHz / (50 * 2 * 4 kHz) = 48 -> FRAME_CTRL 0x002f0008, broadcast 0x08. The frame write and
// broadcast go to the inactive bank; MCP_STATUS bit 0 then reads back that bank, the same bit get_inactive_bank_num() uses.
static bool nxRxPortsApply(bool enable) {
    const uintptr_t m = nxRxSwr.r.va;
    if (!m || !nxRxDev) {nxRxDatapathLast = enable ? -1 : -2; native_nx_headphone[12] = (uint32_t)nxRxDatapathLast; return false;}
    const uint32_t statusBefore = rd32(m, NX_SWR_MCP_STATUS);
    const uint8_t bank = nx_swr_inactive_bank(statusBefore);
    const uint32_t frameValue = nx_swr_frame_ctrl(enable);
    const uint8_t frameBroadcast = (uint8_t)(frameValue & 0xffu);
    native_nx_headphone_swr[0] = enable ? 1u : 2u;
    native_nx_headphone_swr[1] = statusBefore;
    // CLS_AB_LOHIFI: vendor wcd938x_enable_clsh() connects the CLSH SoundWire
    // port only for CLS_H_* modes.  Class-AB drives only the HPH port pair
    // (slave port 0 / master port 1); keep the CLSH port disabled.
    constexpr unsigned kActivePorts = 1u;
    if (enable) {
        // Host clock divider control (broadcast) + slave and master data port config in the inactive bank.
        nxSwrRxWrite(0x0f, (uint16_t)NX_SWR_SCP_HOST_CLK_DIV2_CTL_BANK(bank), 0x01);
        NxWcdStage st = NX_WCD_STAGE_NONE;
        for (unsigned i = 0; i < kActivePorts; ++i)
            if (nx_wcd938x_rx_slave_port_enable(&nx_wcd938x_rx_ports[i], nxPortWriteCb, nullptr, &st) != NX_WCD_OK) {
                nxRxDatapathLast = -2;
                native_nx_headphone_swr[6] += 1;
                native_nx_headphone_swr[7] = (uint32_t)-2;
                native_nx_headphone[12] = (uint32_t)nxRxDatapathLast;
                return false;
            }
        for (unsigned i = 0; i < kActivePorts; ++i) nxRxMasterPortConfig(nx_wcd938x_rx_ports[i], bank, true);
    } else {
        NxWcdStage st = NX_WCD_STAGE_NONE;
        for (unsigned i = 0; i < kActivePorts; ++i) nx_wcd938x_rx_slave_port_disable(&nx_wcd938x_rx_ports[i], nxPortWriteCb, nullptr, &st);
        for (unsigned i = 0; i < kActivePorts; ++i) nxRxMasterPortConfig(nx_wcd938x_rx_ports[i], bank, false);
    }
    const uint32_t frameReg = NX_SWR_MCP_FRAME_CTRL_BANK(bank);
    uint32_t frame = rd32(m, frameReg);
    frame = (frame & ~0x00ff07ffu) | frameValue;
    wr32(m, frameReg, frame);
    nxRxBroadcast((uint16_t)NX_SWR_SCP_FRAME_CTRL_BANK(bank), frameBroadcast, 0x0f);
    // Poll for the bank switch instead of assuming a fixed sleep: the link acknowledges the frame control broadcast by changing
    // MCP_STATUS[0]. A failure here means the codec never took the new frame shape, so do not report the datapath as up.
    uint32_t statusAfter = statusBefore;
    for (unsigned i = 0; i < 100; ++i) {
        statusAfter = rd32(m, NX_SWR_MCP_STATUS);
        if ((statusAfter & 1u) == bank) break;
        IODelay(100);
    }
    const uint32_t frameReadback = rd32(m, frameReg) & 0x00ff07ffu;
    uint8_t scp = 0xff;
    if (!nxSwrRxRead(nxRxDev, 0x44, &scp)) scp = 0xff;   // SWR_SCP_CONTROL bank bit 6, diagnostic only
    native_nx_headphone_swr[2] = statusAfter;
    native_nx_headphone_swr[3] = frameValue;
    native_nx_headphone_swr[4] = frameReadback;
    native_nx_headphone_swr[5] = scp;
    if ((statusAfter & 1u) != bank) {
        nxRxDatapathLast = enable ? -3 : -4;
        native_nx_headphone_swr[6] += 1;
        native_nx_headphone_swr[7] = (uint32_t)nxRxDatapathLast;
        native_nx_headphone[12] = (uint32_t)nxRxDatapathLast;
        return false;
    }
    if (frameReadback != frameValue) {
        nxRxDatapathLast = enable ? -4 : -5;
        native_nx_headphone_swr[6] += 1;
        native_nx_headphone_swr[7] = (uint32_t)nxRxDatapathLast;
        native_nx_headphone[12] = (uint32_t)nxRxDatapathLast;
        return false;
    }
    const uint8_t other = bank ? 0 : 1;
    for (unsigned i = 0; i < kActivePorts; ++i) nxRxMasterPortConfig(nx_wcd938x_rx_ports[i], other, enable);
    nxRxDatapathLast = enable ? 1 : 2;
    native_nx_headphone_swr[7] = 0;
    nxRxPortsUp = enable;
    native_nx_headphone[12] = (uint32_t)nxRxDatapathLast;
    return true;
}

static int nxRxDatapathEnableCb(void *) {return nxRxPortsApply(true) ? 0 : -1;}
static int nxRxDatapathDisableCb(void *) {return nxRxPortsApply(false) ? 0 : -1;}

static void nxReadHeadphonePa() {
    uint8_t hph = 0, supplies = 0, classh3 = 0, pa_ctl1 = 0;
    // WCD938x ANA_HPH: bits 7:4 contain the two PGA and PA enables.
    const uint32_t readback = nxWcdOps.read(nxWcdOps.ctx, 0x3009, &hph) == 0 ? hph : 0x100u;
    __atomic_store_n(&native_nx_headphone_pcm[6], readback, __ATOMIC_RELAXED);
    // Class-AB register evidence: ANA_RX_SUPPLIES, CLASSH_MODE_3 and HPH_PA_CTL1.
    __atomic_store_n(&native_nx_headphone_pcm[7],
                     nxWcdOps.read(nxWcdOps.ctx, 0x3008, &supplies) == 0 ? supplies : 0x100u, __ATOMIC_RELAXED);
    __atomic_store_n(&native_nx_headphone_pcm[8],
                     nxWcdOps.read(nxWcdOps.ctx, 0x3099, &classh3) == 0 ? classh3 : 0x100u, __ATOMIC_RELAXED);
    __atomic_store_n(&native_nx_headphone_pcm[9],
                     nxWcdOps.read(nxWcdOps.ctx, 0x30d1, &pa_ctl1) == 0 ? pa_ctl1 : 0x100u, __ATOMIC_RELAXED);
}

// Bring up both SoundWire halves and the codec, leaving the RX link, TX link and RX macro configured (RX path muted).
static bool nxHeadphoneHardware() {
    auto &d = native_nx_headphone;
    nxRxPortsUp = nxWcdActive = false;
    nxRxDatapathLast = 0;
    d[12] = 0;
    nxStage(1);
    // Sheng's WCD938x TX path: rail, reset, PRM votes, TX macro + SWR master, TX slave enumeration (mode 16 returns there).
    if (!micBringUp()) {nxFail(20, 1); return false;}
    nxTxDev = nxSwrDevFromStatus(gSwr.r.va);
    if (!nxTxDev) nxTxDev = 1;
    d[2] = (uint32_t)native_mic_stats[9];
    d[13] = nxTxDev;
    nxStage(2);
    // RX core clock vote (the NX RX resource, same as the discovery probe).
    uint8_t b[GPR_MAX_PACKET];
    const bool rxprm = command(ar_prm_clock_attr(b, sizeof b, AR_PRM_IID, ++gAudio.token, 0x312, 19200000, 1), b, AR_OP_PRM_REQUEST);
    d[3] = rxprm ? 0u : (uint32_t)native_mic_stats[1];
    if (!rxprm) {nxFail(21, 2); return false;}
    Region lpi, slew;
    if (!mapRegion(0x6ac0000, kNxRxMacroSize, nxRxMacro) || !mapRegion(kLpassTlmm, 0x6000, lpi) ||
        !mapRegion(kLpassSlew & ~0xfffULL, 0x1000, slew) || !mapRegion(0x6ad0000, 0x10000, nxRxSwr.r)) {
        nxFail(22, 3); return false;
    }
    nxRxSwr.id = 0;
    nxStage(3);
    // NX DTS rx_swr_clk/data/data1: LPI gpio3/4/5, function 1, 2 mA, slew 1; pin 3 clock, pins 4/5 data.
    uint32_t sv = rd32(slew.va, (uint32_t)(kLpassSlew & 0xfff));
    for (unsigned pin = 3; pin <= 5; ++pin) {
        wr32(lpi.va, pin * 0x1000, 4u | (pin == 3 ? 0u : 2u));
        const unsigned shift = 8 + (pin - 3) * 2;
        sv = (sv & ~(3u << shift)) | (1u << shift);
    }
    wr32(slew.va, (uint32_t)(kLpassSlew & 0xfff), sv);
    // RX macro clocks (the macro registers are at base + register - 0x1000 on this hardware): MCLK on, FS counter single rate,
    // SWR clock reset pulse. These run once before the RX SoundWire master starts.
    nxRxRegUpdate(NX_RX_MACRO_MCLK_CTL, 3, 3);
    nxRxRegUpdate(NX_RX_MACRO_FS_CNT_CTL, 2, 0); nxRxRegUpdate(NX_RX_MACRO_FS_CNT_CTL, 1, 1);
    nxRxRegUpdate(NX_RX_MACRO_SWR_CTL, 2, 2); nxRxRegUpdate(NX_RX_MACRO_SWR_CTL, 1, 1); nxRxRegUpdate(NX_RX_MACRO_SWR_CTL, 2, 0);
    nxStage(4);
    // RX SoundWire master v2 start, as in the discovery probe (which enumerated the WCD938x RX slave at dev 1).
    const uintptr_t m = nxRxSwr.r.va;
    d[4] = rd32(m, 0);
    if ((d[4] >> 24) != 2) {nxFail(23, 4); return false;}
    wr32(m, 8, 1); IOSleep(1); wr32(m, NX_SWR_MCP_FRAME_CTRL_BANK(0), 15); wr32(m, 0x500, 1);
    wr32(m, 0x1048, (rd32(m, 0x1048) & ~(0x1fu << 17)) | (0x1fu << 17));
    wr32(m, 0x18, 1); wr32(m, 0x5060, 1); wr32(m, 0x314, 0x80000007u);
    wr32(m, 4, 1); wr32(m, 4, 2); wr32(m, 0x5008, 0xffffffffu); wr32(m, 0x5004, 0x1ffff); wr32(m, 4, 3);
    for (unsigned i = 0; i < 500 && !(rd32(m, 0x5064) & 1); ++i) IOSleep(1);
    d[5] = rd32(m, 0x5064);
    nxStage(5);
    uint32_t slaves = 0;
    for (unsigned i = 0; i < 200 && !((slaves = rd32(m, 0x1090)) & 0x3fffcu); ++i) IOSleep(5);
    d[6] = slaves;
    if (!(slaves & 0x3fffcu)) {nxFail(24, 5); return false;}
    nxRxDev = nxSwrDevFromStatus(m);
    if (!nxRxDev) {nxFail(25, 6); return false;}
    d[9] = nxRxDev;
    d[7] = rd32(m, 0x534 + 8 * nxRxDev);   // SWRM_ENUMERATOR_SLAVE_DEV_ID_2 (0x01170224)
    d[8] = rd32(m, 0x530 + 8 * nxRxDev);   // SWRM_ENUMERATOR_SLAVE_DEV_ID_1 (0x0d)
    // Probe the RX command FIFO: a WCD938x answer replaces the second id field with its SCP id (0x0224), proving that
    // the FIFO works before the slave data-port writes use it.  Keep the enum value if the read times out.
    {
        uint8_t id0 = 0, id1 = 0;
        if (nxSwrRxRead(nxRxDev, 0x50, &id0) && nxSwrRxRead(nxRxDev, 0x51, &id1)) d[8] = (uint32_t)id0 | ((uint32_t)id1 << 8);
    }
    nxStage(6);
    // WCD938x startup register sequence through the TX SoundWire half.
    nxWcdOps.write = nxWcdWriteCb; nxWcdOps.read = nxWcdReadCb; nxWcdOps.delay_us = nxWcdDelayCb; nxWcdOps.ctx = nullptr;
    nxWcdOps.rx_datapath_enable = nxRxDatapathEnableCb; nxWcdOps.rx_datapath_disable = nxRxDatapathDisableCb;
    NxWcdStage wst = NX_WCD_STAGE_NONE;
    int rc = nx_wcd938x_init_ex(&nxWcdOps, &wst);
    d[10] = (uint32_t)wst;
    if (rc != NX_WCD_OK) {nxFail(30, rc); return false;}
    // RX macro AIF1 -> RX0/RX1 -> HPHL/HPHR path, kept muted until the output starts.
    if (!nxRxMacroPathConfigure()) {nxFail(31, 7); return false;}
    d[14] = 1;
    nxStage(7);
    return true;
}

// HPH PA enable called when the audio server starts an output stream. The RX macro path was configured muted at boot; the
// datapath hook inside nx_wcd938x_hp_enable applies the SoundWire RX ports and switches the bank. AudioReach owns unmute.
// nxWcdActive tracks whether codec/DAC/PA power-up completed, independently of the SoundWire bank state so a partial failure
// can always be torn down and retried from a clean state.
bool nxHeadphoneStart() {
    if (nxRxPortsUp && nxWcdActive) return true;
    if (nxRxPortsUp || nxWcdActive) nxHeadphoneStop();   // clean a stale half-started path before retrying
    nxRxMacroMute(true);
    NxWcdStage st = NX_WCD_STAGE_NONE;
    const int rc = nx_wcd938x_hp_enable_ex(&nxWcdOps, 48000, 2, &st);
    native_nx_headphone[11] = (uint32_t)st;
    if (rc != NX_WCD_OK) {
        // The datapath hook may already have applied the SoundWire ports and the bank switch, or the codec/DAC/PA may have
        // been partially powered. Run the vendor power-down sequence best effort, then force the SoundWire side down if
        // the codec teardown itself failed before reaching its datapath-disable hook.
        nxRxMacroMute(true);
        NxWcdStage cleanup = NX_WCD_STAGE_NONE;
        const int cleanupRc = nx_wcd938x_hp_disable_ex(&nxWcdOps, &cleanup);
        if (cleanupRc != NX_WCD_OK && nxRxDatapathLast != 2) (void)nxRxPortsApply(false);
        nxRxPortsUp = false;
        nxWcdActive = false;
        native_nx_headphone[12] = (uint32_t)nxRxDatapathLast;
        nxFail(40, rc);
        return false;
    }
    nxWcdActive = true;
    nxRxPortsUp = true;
    nxReadHeadphonePa();
    return true;
}
void nxHeadphoneStop() {
    if (!nxRxPortsUp && !nxWcdActive) return;
    nxRxMacroMute(true);
    int rc = NX_WCD_OK;
    NxWcdStage st = NX_WCD_STAGE_NONE;
    if (nxWcdActive) {
        rc = nx_wcd938x_hp_disable_ex(&nxWcdOps, &st);
        native_nx_headphone[11] = (uint32_t)(rc == NX_WCD_OK ? NX_WCD_STAGE_DONE : st);
    }
    if (nxRxPortsUp) {
        if (!nxRxPortsApply(false)) rc = rc == NX_WCD_OK ? NX_WCD_ERR_IO : rc;
    }
    nxReadHeadphonePa();
    nxRxPortsUp = false;
    nxWcdActive = false;
    native_nx_headphone[12] = (uint32_t)nxRxDatapathLast;
    if (rc != NX_WCD_OK && !native_nx_headphone[0]) native_nx_headphone[1] = (uint32_t)rc;
}

static bool nxOpenHeadphoneGraphs() {
    uint8_t b[GPR_MAX_PACKET];
    const ArFormat f = {kRate, 16, kChannels};
    if (!command(ar_open_headphone_device(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) {fail(54); return false;}
    if (!command(ar_config_headphone_device(b, sizeof b, kPort, ++gAudio.token, &f, 3), b, AR_OP_SET_CFG)) {fail(55); return false;}
    if (!command(ar_open_headphone_playback_stream(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) {fail(56); return false;}
    if (!command(ar_config_playback_stream(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) {fail(57); return false;}
    if (!command(ar_config_playback_shmem(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) {fail(58); return false;}
    if (!command(ar_map(b, sizeof b, kPort, ++gAudio.token, gAudio.dspAddr, kBufferBytes), b, AR_OP_MEM_MAP)) {fail(53); return false;}
    return true;
}

void nxHeadphoneMain(uint64_t start) {
    gAudio.headphone = true;
    nxStage(10);
    if (!setupBuffer() || !setupShared()) {nxFail(10, 1); return;}
    if (!setupSmmu()) {nxFail(11, 2); return;}
    nxStage(12);
    static const ShengAdspClient client = {dspState, dspReceive};
    gAudio.channel = sheng_adsp_channel("adsp_apps", kIntentSize, kIntentCount, 0, &client, nullptr);
    if (!gAudio.channel) {nxFail(50, 3); return;}
    if (!waitUp(60000)) {nxFail(51, 4); return;}
    if (!dspReady()) return;
    nxStage(19);
    if (!nxHeadphoneHardware()) return;
    if (!nxOpenHeadphoneGraphs()) return;
    if (!publishService()) {nxFail(58, 5); return;}
    __atomic_store_n(&gAudio.ctl->state, gAudio.ctl->state | ShengAudioOutputReady, __ATOMIC_RELEASE);
    __atomic_store_n(&gAudio.serving, 1u, __ATOMIC_RELEASE);
    native_audio_stats[15] = (int32_t)(nowMs() - start);
    native_nx_headphone[15] = 1;
    nxStage(60);
    serve(0);
}
