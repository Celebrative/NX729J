// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J two-way cellular voice handoff (included by AudioProbe.cpp after
// Nx729jHeadphoneProbe.cpp.inc, in the same anonymous namespace).
//
// Proven pieces reused here:
//   - lock-free call table reader: Nx729jVoiceCall.h;
//   - VCPM parameter ids and VSIDs: AudioReach vcpm_config_api.h / vcpm_api.h
//     (VCPM_MODULE_INSTANCE_ID=4, PARAM_ID_VSID=0x080011bc,
//      PARAM_ID_TX_DEV_PP_CHANNEL_INFO=0x08001310, PARAM_ID_CAL_KEYS=0x0800116b)
//     and xigua's visible XiguaVoiceGraphProbe.inc configuration sequence;
//   - endpoint configs: existing ShengAudioReach builders with xigua's voice
//     instance overrides (I2S sink 0x4023 / param 0x08001019, codec DMA source
//     0x43af / param 0x08001063, MFC 0x41dd and 0x465b / param 0x08001024);
//   - handset mic registers: the proven WCD938x AMIC3/ADC2/TX3 sequence from
//     AudioProbe.cpp micStream() (vendor handset-mic path);
//   - ordinary headphone graphs stay open and are only stopped/restarted, so a
//     failed voice attempt cannot lose the ordinary mapping/graphs.
//
// Hardware-unqualified pieces (must not be mistaken for a working phone call):
//   - AudioReach voice GKVT open blobs (subgraph/container ids, module lists,
//     direction/position properties and any TTY/vocoder modules) are not in
//     xigua's published tree and are not in the NX vendor inputs. The builders
//     below synthesize a structurally valid APM payload from public AudioReach
//     field definitions; xigua's XiguaVoiceGraphInputs.inc-style open/config
//     blobs and persistent register operations still have to replace them.
//   - NX receiver/speaker amplification is TFA98xx on I2C 0x34/0x35 with
//     vendor handset selector 2 / voice-speaker selector 0 (mixer_paths_kalama_mtp.xml,
//     tfa98xx.c TFA9894_STEREO). tfa98xx.cnt / the NXP profiles are absent from
//     the workspace; nxVoiceAmpConfigure() deliberately refuses until a
//     verified profile/selector implementation is supplied.
//   - TFA may be wired to a different MI2S line than Sheng's secondary MI2S SD1
//     used by ar_config_speaker_device(); the interface payload is reused from
//     the existing board builder and is unqualified for NX TFA routing.

extern "C" { volatile int32_t native_nx_voice[16]; }

enum {
    NxVoiceAmpOff = 0,
    NxVoiceAmpOn = 1
};

// AudioReach public constants (module_cmn_api.h / mfc_api.h / ShengAudioReach.h).
constexpr uint32_t kNxVoiceModMfc = 0x07001015u;
constexpr uint32_t kNxVoiceModI2sSink = AR_MOD_I2S_SINK;
constexpr uint32_t kNxVoiceModCodecDmaSource = AR_MOD_CODEC_DMA_SOURCE;
constexpr uint32_t kNxVoiceIidI2s = 0x4023u;
constexpr uint32_t kNxVoiceIidMicDma = 0x43afu;
constexpr uint32_t kNxVoiceIidMfcRx = 0x41ddu;
constexpr uint32_t kNxVoiceIidMfcTx = 0x465bu;
constexpr uint32_t kNxVoiceIidVcpm = 4u;   // VCPM_MODULE_INSTANCE_ID
constexpr uint32_t kNxVoiceParamI2sIntf = 0x08001019u;
constexpr uint32_t kNxVoiceParamCodecDmaIntf = 0x08001063u;
constexpr uint32_t kNxVoiceParamMfcOutputFmt = 0x08001024u;
constexpr uint32_t kNxVoiceParamVsid = 0x080011BCu;
constexpr uint32_t kNxVoiceParamCalKeys = 0x0800116Bu;
constexpr uint32_t kNxVoiceParamTxChannelInfo = 0x08001310u;
constexpr uint32_t kNxVoiceCalKeyVolume = 0x08001166u;
constexpr uint32_t kNxVoiceCalKeyVolBoost = 0x080011B6u;
constexpr uint32_t kNxVoiceCalKeyBwe = 0x08001167u;

// Synthesized SG/container ids. They are outside the ordinary Sheng/NX graph
// ids (0x4001/0x4005/0x4008/0x4e03/0x4e07) and xigua's known module instances.
constexpr uint32_t kNxVoiceSgRx = 0x4F01u;
constexpr uint32_t kNxVoiceSgTx = 0x4F02u;
constexpr uint32_t kNxVoiceCtrRx = 0x4F01u;
constexpr uint32_t kNxVoiceCtrTx = 0x4F02u;

// APM parameter / property ids from AudioReach apm_module_api.h and ShengAudioReach.c.
constexpr uint32_t kNxVoiceParamSgConfig = 0x08001001u;
constexpr uint32_t kNxVoiceParamContainerConfig = 0x08001000u;
constexpr uint32_t kNxVoiceParamModuleList = 0x08001002u;
constexpr uint32_t kNxVoiceParamModuleProp = 0x08001003u;
constexpr uint32_t kNxVoiceParamModuleConn = 0x08001004u;
constexpr uint32_t kNxVoicePropSgPerf = 0x0800100Eu;
constexpr uint32_t kNxVoicePropSgDirection = 0x0800100Fu;
constexpr uint32_t kNxVoicePropSgScenario = 0x08001010u;
constexpr uint32_t kNxVoicePropSgVsid = 0x080010CCu; // APM_SUB_GRAPH_PROP_ID_VSID
constexpr uint32_t kNxVoicePropContCaps = 0x08001011u;
constexpr uint32_t kNxVoicePropContPos = 0x08001012u;
constexpr uint32_t kNxVoicePropContStack = 0x08001013u;
constexpr uint32_t kNxVoicePropContDomain = 0x08001014u;
constexpr uint32_t kNxVoicePropPortInfo = 0x08001015u;
constexpr uint32_t kNxVoiceContainerGc = 0x0B001001u;
constexpr uint32_t kNxVoicePerfLowLatency = 2u;
constexpr uint32_t kNxVoiceDirectionTx = 1u;
constexpr uint32_t kNxVoiceScenarioVoiceCall = 3u;
constexpr uint32_t kNxVoicePosStream = 1u;
constexpr uint32_t kNxVoicePosGlobalDev = 4u;
constexpr uint32_t kNxVoiceStack = 8192u;
constexpr uint32_t kNxVoiceDomainAdsp = 2u;

struct NxVoiceRuntime {
    bool openedRx, openedTx, preparedRx, preparedTx, startedRx, startedTx;
    bool ampOn, micOn, active;
    NxVoiceCall call;
    uint32_t route, vsid;
};
static NxVoiceRuntime nxVoiceRuntime = {};
static Region nxVoiceTxMacro;

static bool nxVoiceMicSetMuted(bool mute)
{
    if (!nxVoiceTxMacro.va)
        return false;
    uint32_t value = rd32(nxVoiceTxMacro.va, 0x400);
    if (mute)
        value |= 0x10u;
    else
        value &= ~0x10u;
    wr32(nxVoiceTxMacro.va, 0x400, value);
    return true;
}

// Codec + TX SoundWire handset-mic sequence copied from AudioProbe.cpp micStream()
// (AMIC3 on micbias 3 -> INP3 -> ADC2 -> slave port 1 / master port 2 -> TX
// decimator 0 from SWR_MIC1, 48 kHz mono). It stops before the ordinary DSP
// capture graphs; the voice graph owns the mic path. The decimator is left
// muted until nxVoiceStart() starts the voice TX graph.
static bool nxVoiceMicPrepare()
{
    if (gAudio.voiceMicReady)
        return true;
    if (gAudio.inputBlocked) {
        native_nx_voice[1] = -10;
        return false;
    }
    if (!gSwr.r.va || !nxTxDev) {
        native_nx_voice[1] = -11;
        return false;
    }
    if (!nxVoiceTxMacro.va && !mapRegion(kTxMacro, 0x1000, nxVoiceTxMacro)) {
        native_nx_voice[1] = -12;
        return false;
    }
    const uint8_t dev = nxTxDev;
    const uintptr_t tx = nxVoiceTxMacro.va;
    const uintptr_t m = gSwr.r.va;
    native_nx_voice[1] = 1;
    bool ok = swrUpdate(dev, 0x3103, 0x0e, 0x0e) && swrUpdate(dev, 0x3103, 0x80, 0x80);
    IOSleep(1);
    ok = ok && swrUpdate(dev, 0x3103, 0x40, 0x40);
    IOSleep(1);
    ok = ok && swrUpdate(dev, 0x312a, 0x10, 0) && swrUpdate(dev, 0x3029, 0xf0, 0x80) &&
         swrUpdate(dev, 0x3001, 0x80, 0x80) && swrUpdate(dev, 0x3001, 0x40, 0x40);
    IOSleep(10);
    ok = ok && swrUpdate(dev, 0x3001, 0x40, 0) && swrUpdate(dev, 0x345b, 0x02, 0x02) &&
         swrUpdate(dev, 0x31e1, 0xff, 0x14) && swrUpdate(dev, 0x31df, 0x1f, 0x08);
    static const uint8_t fb[5] = {0x55, 0x44, 0x11, 0, 0};
    for (unsigned i = 0; i < 5 && ok; ++i)
        ok = swrWrite(dev, (uint16_t)(0x34d0 + i), fb[i]);
    static const uint16_t test_regs[4] = {0x306b, 0x306e, 0x3071, 0x3074};
    for (uint16_t reg : test_regs)
        ok = ok && swrUpdate(dev, reg, 0xe0, 0xe0);
    ok = ok && swrUpdate(dev, 0x308f, 0x01, 0);
    if (!ok) {
        native_nx_voice[1] = -13;
        return false;
    }
    native_nx_voice[1] = 2;
    ok = swrUpdate(dev, 0x3025, 0x3f, 0x23) && swrUpdate(dev, 0x3409, 0xf0, 0xf0) &&
         swrUpdate(dev, 0x3408, 0x10, 0x10) && swrUpdate(dev, 0x3417, 0x01, 0x01) &&
         swrUpdate(dev, 0x3025, 0xc0, 0x40) && swrUpdate(dev, 0x3127, 0x80, 0x80) &&
         swrUpdate(dev, 0x3408, 0x18, 0x18) && swrUpdate(dev, 0x3457, 0x03, 0x02) &&
         swrUpdate(dev, 0x300f, 0x20, 0x20) && swrUpdate(dev, 0x3410, 0xf0, 0x30) &&
         swrUpdate(dev, 0x3409, 0x20, 0x20) && swrUpdate(dev, 0x300f, 0x20, 0) &&
         swrUpdate(dev, 0x300f, 0x1f, 18);
    if (!ok) {
        native_nx_voice[1] = -14;
        return false;
    }
    native_nx_voice[1] = 3;
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10)
        ok = swrWrite(dev, (uint16_t)(0x122 + bank), 1) &&
             swrWrite(dev, (uint16_t)(0x123 + bank), 0) &&
             swrWrite(dev, (uint16_t)(0x124 + bank), 0) &&
             swrWrite(dev, (uint16_t)(0x125 + bank), 0) &&
             swrWrite(dev, (uint16_t)(0x126 + bank), 0xff) &&
             swrWrite(dev, (uint16_t)(0x128 + bank), 2);
    ok = ok && swrWrite(dev, 0x102, 0) && swrWrite(dev, 0x103, 0) && swrWrite(dev, 0x105, 0x02);
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10)
        ok = swrWrite(dev, (uint16_t)(0x120 + bank), 0x02);
    if (!ok) {
        native_nx_voice[1] = -15;
        return false;
    }
    for (uint32_t bank = 0; bank < 2; ++bank) {
        wr32(m, 0x1224 + 0x40 * bank, 0x01u | 0x02u << 24);
        wr32(m, 0x1228 + 0x40 * bank, 0x02);
        wr32(m, 0x1234 + 0x40 * bank, 0xf0);
    }
    wr32(m, 0x122c, 0);
    // TX decimator 0 muted (0x10) and clocked (0x20), exactly as micStream().
    wr32(tx, 0x100, (rd32(tx, 0x100) & ~0xfu) | 2);
    wr32(tx, 0x104, (rd32(tx, 0x104) & ~3u) | 1);
    wr32(tx, 0x404, (rd32(tx, 0x404) & ~(3u << 5 | 3u << 1)) | 2u << 5);
    wr32(tx, 0x400, (rd32(tx, 0x400) & ~0x3fu) | 4 | 0x10);
    wr32(tx, 0x400, rd32(tx, 0x400) | 0x20);
    gAudio.micHardwareReady = true;
    gAudio.voiceMicReady = true;
    native_nx_voice[9] = 1;
    native_nx_voice[1] = 0;
    return true;
}

// One board hook for the NX TFA98xx receiver/speaker amplifier profile.
// Vendor mixer_paths_kalama_mtp.xml selects TFA_CHIP_SELECTOR=2 for handset and
// TFA_CHIP_SELECTOR=0 for voice-speaker; tfa98xx.c maps these to TFA9894 left
// (0x34) / right (0x35) devices and loads profiles from tfa98xx.cnt. Without
// that container and the NX I2C/MI2S hardware bring-up, refuse rather than
// leaving a half-powered amplifier or pretending the route is qualified.
static bool nxVoiceAmpConfigure(uint32_t route)
{
    (void)route;
    return false;
}

static void nxVoiceAmpDisable(uint32_t route)
{
    (void)route;
}

// Build one AudioReach APM parameter-block stream (the OOB payload). Field
// layout follows ShengAudioReach.c graph_open() and AudioReach's public
// apm_module_api.h / apm_graph_properties.h. The SG/container ids and module
// choice are placeholders until the NX/xigua stock voice open blobs are input.
struct NxVoiceWriter {
    uint8_t *p;
    uint32_t n, cap;
    bool bad;
};
static void nvPut8(NxVoiceWriter &w, uint32_t value)
{
    if (w.n >= w.cap) {
        w.bad = true;
        return;
    }
    w.p[w.n++] = static_cast<uint8_t>(value);
}
static void nvPut16(NxVoiceWriter &w, uint32_t value)
{
    nvPut8(w, value);
    nvPut8(w, value >> 8);
}
static void nvPut32(NxVoiceWriter &w, uint32_t value)
{
    nvPut16(w, value);
    nvPut16(w, value >> 16);
}
static uint32_t nvParamBegin(NxVoiceWriter &w, uint32_t iid, uint32_t pid)
{
    const uint32_t at = w.n;
    nvPut32(w, iid);
    nvPut32(w, pid);
    nvPut32(w, 0);
    nvPut32(w, 0);
    return at;
}
static void nvParamEnd(NxVoiceWriter &w, uint32_t at)
{
    const uint32_t body = w.n - at - 16u;
    while ((w.n - at) & 7u)
        nvPut8(w, 0);
    if (!w.bad && at + 12u <= w.n) {
        const uint32_t size = body;
        w.p[at + 8] = static_cast<uint8_t>(size);
        w.p[at + 9] = static_cast<uint8_t>(size >> 8);
        w.p[at + 10] = static_cast<uint8_t>(size >> 16);
        w.p[at + 11] = static_cast<uint8_t>(size >> 24);
    }
}
static void nvProp32(NxVoiceWriter &w, uint32_t id, uint32_t value)
{
    nvPut32(w, id);
    nvPut32(w, 4);
    nvPut32(w, value);
}
static void nvPropCaps(NxVoiceWriter &w, uint32_t id, uint32_t count, uint32_t type)
{
    nvPut32(w, id);
    nvPut32(w, 8);
    nvPut32(w, count);
    nvPut32(w, type);
}

struct NxVoiceModule {
    uint32_t module, iid, inputs, outputs;
};
struct NxVoiceLink {
    uint32_t from, to;
};

static uint32_t nxVoiceBuildOpen(uint8_t *out, uint32_t capacity, uint32_t sgId, uint32_t ctrId,
                                 uint32_t direction, uint32_t position,
                                 const NxVoiceModule *modules, uint32_t moduleCount,
                                 const NxVoiceLink *links, uint32_t linkCount)
{
    NxVoiceWriter w = {out, 0, capacity, false};
    uint32_t at = nvParamBegin(w, AR_APM_IID, kNxVoiceParamSgConfig);
    nvPut32(w, 1);
    nvPut32(w, sgId);
    nvPut32(w, 4);
    nvProp32(w, kNxVoicePropSgPerf, kNxVoicePerfLowLatency);
    nvProp32(w, kNxVoicePropSgDirection, direction);
    nvProp32(w, kNxVoicePropSgScenario, kNxVoiceScenarioVoiceCall);
    nvProp32(w, kNxVoicePropSgVsid, 0xFFFFFFFFu); // DONT_CARE, selected by VCPM_PARAM_ID_VSID
    nvParamEnd(w, at);

    at = nvParamBegin(w, AR_APM_IID, kNxVoiceParamContainerConfig);
    nvPut32(w, 1);
    nvPut32(w, ctrId);
    nvPut32(w, 4);
    nvPropCaps(w, kNxVoicePropContCaps, 1, kNxVoiceContainerGc);
    nvProp32(w, kNxVoicePropContPos, position);
    nvProp32(w, kNxVoicePropContStack, kNxVoiceStack);
    nvProp32(w, kNxVoicePropContDomain, kNxVoiceDomainAdsp);
    nvParamEnd(w, at);

    at = nvParamBegin(w, AR_APM_IID, kNxVoiceParamModuleList);
    nvPut32(w, 1);
    nvPut32(w, sgId);
    nvPut32(w, ctrId);
    nvPut32(w, moduleCount);
    for (uint32_t i = 0; i < moduleCount; ++i) {
        nvPut32(w, modules[i].module);
        nvPut32(w, modules[i].iid);
    }
    nvParamEnd(w, at);

    at = nvParamBegin(w, AR_APM_IID, kNxVoiceParamModuleProp);
    nvPut32(w, moduleCount);
    for (uint32_t i = 0; i < moduleCount; ++i) {
        nvPut32(w, modules[i].iid);
        nvPut32(w, 1);
        nvPut32(w, kNxVoicePropPortInfo);
        nvPut32(w, 8);
        nvPut32(w, modules[i].inputs);
        nvPut32(w, modules[i].outputs);
    }
    nvParamEnd(w, at);

    at = nvParamBegin(w, AR_APM_IID, kNxVoiceParamModuleConn);
    nvPut32(w, linkCount);
    for (uint32_t i = 0; i < linkCount; ++i) {
        nvPut32(w, links[i].from);
        nvPut32(w, 1); // OUT_PORT
        nvPut32(w, links[i].to);
        nvPut32(w, 2); // IN_PORT
    }
    nvParamEnd(w, at);
    if (w.bad || (w.n & 7u) || !ar_oob_parameters(out, w.n))
        return 0u;
    return w.n;
}

static bool nxVoiceOob(uint32_t opcode, const uint8_t *payload, uint32_t bytes)
{
    if (!gAudio.up || !gAudio.handle || !gAudio.bufferVa || bytes > kCfgBytes ||
        !ar_oob_parameters(payload, bytes)) {
        native_nx_voice[8] = -2;
        return false;
    }
    if (gAudio.configuration.poisoned) {
        gAudio.voiceUncertain = true;
        native_nx_voice[8] = -3;
        return false;
    }
    uint8_t packet[GPR_MAX_PACKET];
    const uint32_t length = ar_oob_command(packet, sizeof packet, kPort, nextToken(), opcode,
                                           gAudio.dspAddr + kCfgOffset, gAudio.handle, bytes);
    if (!length || !ar_oob_begin(&gAudio.configuration, packet, length)) {
        native_nx_voice[8] = -4;
        return false;
    }
    gAudio.configuration.bytes = bytes;
    uint8_t *scratch = gAudio.bufferVa + kCfgOffset;
    memcpy(scratch, payload, bytes);
    cacheClean(scratch, bytes);
    ArAnswer answer;
    bool answered = false;
    const bool ok = exchange(length, packet, opcode, answer, &answered);
    if (!answered || !ar_oob_terminal(&gAudio.configuration, &answer)) {
        // Ownership of the mapped scratch lease is unknown: voice is terminal for this boot,
        // ordinary headphone playback does not use this lease and remains available.
        gAudio.configuration.poisoned = 1;
        gAudio.voiceUncertain = true;
        native_nx_voice[8] = -5;
        return false;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    return ok && ar_oob_response(payload, scratch, bytes);
}

static bool nxVoiceGraphOp(uint32_t opcode, uint32_t sg)
{
    uint8_t packet[GPR_MAX_PACKET];
    const uint32_t length = ar_graph_command(packet, sizeof packet, kPort, nextToken(), opcode, sg);
    if (!length || !command(length, packet, opcode)) {
        native_nx_voice[8] = -6;
        return false;
    }
    return true;
}

// Extract one interface parameter from a ShengAudioReach device-config packet,
// override the template module instance with xigua's voice-graph instance and
// send the single-parameter in-band SET_CFG (same transform as
// XiguaVoiceGraphProbe.inc voiceEndpointConfiguration()).
static bool nxVoiceEndpointFromTemplate(const uint8_t *templatePacket, uint32_t templateLength,
                                        uint32_t expectedIid, uint32_t overrideIid,
                                        uint32_t interfacePid)
{
    GprPacket parsed = {};
    if (!templatePacket || gpr_decode(templatePacket, templateLength, &parsed) != GprOk ||
        parsed.opcode != AR_OP_SET_CFG || parsed.dst_port != AR_APM_IID ||
        parsed.payload_bytes < 16u) {
        native_nx_voice[8] = -7;
        return false;
    }
    uint32_t at = parsed.header_bytes + 16u;
    while (at + 16u <= templateLength) {
        uint32_t module = 0, parameter = 0, length = 0, error = 0;
        memcpy(&module, templatePacket + at, 4);
        memcpy(&parameter, templatePacket + at + 4, 4);
        memcpy(&length, templatePacket + at + 8, 4);
        memcpy(&error, templatePacket + at + 12, 4);
        if (error || length > templateLength - at - 16u) {
            native_nx_voice[8] = -8;
            return false;
        }
        if (module == expectedIid && parameter == interfacePid) {
            ArParam param = {overrideIid, interfacePid, length, templatePacket + at + 16u};
            uint8_t packet[GPR_MAX_PACKET];
            const uint32_t packetLength = ar_set_cfg(packet, sizeof packet, kPort, nextToken(),
                                                     AR_APM_IID, &param, 1);
            if (!packetLength || !command(packetLength, packet, AR_OP_SET_CFG)) {
                native_nx_voice[8] = -9;
                return false;
            }
            return true;
        }
        const uint32_t padded = (length + 7u) & ~7u;
        if (padded > templateLength - at - 16u) {
            native_nx_voice[8] = -10;
            return false;
        }
        at += 16u + padded;
    }
    native_nx_voice[8] = -11;
    return false;
}

static void nxVoiceDrain(uint32_t ms)
{
    const uint64_t end = nowMs() + ms;
    while (nowMs() < end) {
        ArAnswer answer;
        if (!nextAnswer(answer, 1))
            break;
        handle(answer);
    }
}

static uint32_t nxVoiceWantedRoute()
{
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
    if (gAudio.ioa2) {
        const uint32_t route = __atomic_load_n(&gAudio.ioa2->wanted_route, __ATOMIC_ACQUIRE);
        if (route == NX_VOICE_ROUTE_SPEAKER || route == NX_VOICE_ROUTE_RECEIVER)
            return route;
    }
#endif
    return NX_VOICE_ROUTE_RECEIVER;
}

static void nxVoiceStop()
{
    nxVoiceMicSetMuted(true);
    nxVoiceRuntime.micOn = false;
    bool ok = true;
    if (nxVoiceRuntime.startedRx)
        ok = nxVoiceGraphOp(AR_OP_GRAPH_STOP, kNxVoiceSgRx) && ok;
    if (nxVoiceRuntime.startedTx)
        ok = nxVoiceGraphOp(AR_OP_GRAPH_STOP, kNxVoiceSgTx) && ok;
    if (nxVoiceRuntime.openedRx)
        ok = nxVoiceGraphOp(AR_OP_GRAPH_CLOSE, kNxVoiceSgRx) && ok;
    if (nxVoiceRuntime.openedTx)
        ok = nxVoiceGraphOp(AR_OP_GRAPH_CLOSE, kNxVoiceSgTx) && ok;
    if (nxVoiceRuntime.ampOn) {
        nxVoiceAmpDisable(nxVoiceRuntime.route);
        nxVoiceRuntime.ampOn = false;
    }
    if (!ok) {
        gAudio.voiceUncertain = true;
        gAudio.voiceReady = false;
        native_nx_voice[8] = -12;
    }
    nxVoiceRuntime = {};
    gAudio.voiceActive = false;
    gAudio.voiceRoute = 0;
    native_nx_voice[10] = static_cast<int32_t>(nx_voice_modem_state());
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
    gAudio.hpParked = false;
#endif
    gAudio.hpRetry = 0;
    gAudio.stopAsked = 0;
    native_nx_voice[0] = 0;
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
    if (gAudio.ioa2) {
        uint32_t route = __atomic_load_n(&gAudio.ioa2->wanted_route, __ATOMIC_ACQUIRE);
        if (route != NX_VOICE_ROUTE_SPEAKER && route != NX_VOICE_ROUTE_RECEIVER)
            route = NX_VOICE_ROUTE_SPEAKER;
        __atomic_store_n(&gAudio.ioa2->active_route, route, __ATOMIC_RELEASE);
    }
#endif
}

static bool nxVoiceStart(const NxVoiceCall *call, uint32_t route)
{
    gAudio.voiceAttempts++;
    native_nx_voice[2] = static_cast<int32_t>(gAudio.voiceAttempts);
    native_nx_voice[3] = static_cast<int32_t>(call->state);
    native_nx_voice[4] = static_cast<int32_t>(call->direction);
    native_nx_voice[5] = static_cast<int32_t>(call->sub);
    native_nx_voice[6] = static_cast<int32_t>(route);
    const uint32_t vsid = nx_voice_vsid(call);
    native_nx_voice[7] = static_cast<int32_t>(vsid);
    native_nx_voice[8] = 0;
    native_nx_voice[10] = static_cast<int32_t>(nx_voice_modem_state());
    const int step = [&]() -> int {
        if (!gAudio.voiceReady || !gAudio.voiceMicReady || !gAudio.up || gAudio.voiceUncertain)
            return 1;
        if (!gAudio.bufferVa || !gAudio.handle)
            return 1;
        // Board amplifier profile gate: must succeed before touching the DSP or stopping
        // ordinary playback, so an unqualified TFA route leaves headphone/media untouched.
        if (!nxVoiceAmpConfigure(route))
            return 2;
        nxVoiceRuntime.ampOn = true;
        if (gAudio.running)
            stopOutput();
        if (gAudio.capturing)
            stopInput();
        if (gAudio.running || gAudio.capturing)
            return 3;
        nxVoiceDrain(5);

        uint8_t payload[1024];
        static const NxVoiceModule rxModules[] = {
            {kNxVoiceModMfc, kNxVoiceIidMfcRx, 1, 1},
            {kNxVoiceModI2sSink, kNxVoiceIidI2s, 1, 0},
        };
        static const NxVoiceLink rxLinks[] = {{kNxVoiceIidMfcRx, kNxVoiceIidI2s}};
        static const NxVoiceModule txModules[] = {
            {kNxVoiceModCodecDmaSource, kNxVoiceIidMicDma, 0, 1},
            {kNxVoiceModMfc, kNxVoiceIidMfcTx, 1, 1},
        };
        static const NxVoiceLink txLinks[] = {{kNxVoiceIidMicDma, kNxVoiceIidMfcTx}};

        uint32_t bytes = nxVoiceBuildOpen(payload, sizeof payload, kNxVoiceSgRx, kNxVoiceCtrRx,
                                          kNxVoiceDirectionTx, kNxVoicePosStream,
                                          rxModules, 2, rxLinks, 1);
        if (!bytes || !nxVoiceOob(AR_OP_GRAPH_OPEN, payload, bytes))
            return 4;
        nxVoiceRuntime.openedRx = true;
        bytes = nxVoiceBuildOpen(payload, sizeof payload, kNxVoiceSgTx, kNxVoiceCtrTx,
                                 kNxVoiceDirectionTx, kNxVoicePosGlobalDev,
                                 txModules, 2, txLinks, 1);
        if (!bytes || !nxVoiceOob(AR_OP_GRAPH_OPEN, payload, bytes))
            return 5;
        nxVoiceRuntime.openedTx = true;

        // VCPM configuration sequence from xigua's voiceHandsetCall().
        const uint32_t vsidBlob[6] = {kNxVoiceIidVcpm, kNxVoiceParamVsid, 4u, 0u, vsid, 0u};
        if (!nxVoiceOob(AR_OP_SET_CFG, reinterpret_cast<const uint8_t *>(vsidBlob), sizeof vsidBlob))
            return 6;

        const ArFormat receiverFormat = {48000u, 24u, 2u};
        uint8_t templatePacket[GPR_MAX_PACKET];
        uint32_t templateLength = ar_config_speaker_device(templatePacket, sizeof templatePacket,
                                                            kPort, nextToken(), &receiverFormat);
        if (!templateLength ||
            !nxVoiceEndpointFromTemplate(templatePacket, templateLength, AR_IID_SPEAKER_I2S,
                                         kNxVoiceIidI2s, kNxVoiceParamI2sIntf))
            return 7;
        const ArFormat microphoneFormat = {48000u, 16u, 1u};
        templateLength = ar_config_mic_device(templatePacket, sizeof templatePacket, kPort,
                                              nextToken(), &microphoneFormat, 1u);
        if (!templateLength ||
            !nxVoiceEndpointFromTemplate(templatePacket, templateLength, AR_IID_MIC_DMA,
                                         kNxVoiceIidMicDma, kNxVoiceParamCodecDmaIntf))
            return 8;

        const uint32_t channels[6] = {kNxVoiceIidVcpm, kNxVoiceParamTxChannelInfo, 8u, 0u, vsid, 1u};
        if (!nxVoiceOob(AR_OP_SET_CFG, reinterpret_cast<const uint8_t *>(channels), sizeof channels))
            return 9;
        const uint32_t mfc[16] = {
            kNxVoiceIidMfcRx, kNxVoiceParamMfcOutputFmt, 12u, 0u,
            48000u, (2u << 16) | 24u, (2u << 16) | 1u, 0u,
            kNxVoiceIidMfcTx, kNxVoiceParamMfcOutputFmt, 12u, 0u,
            48000u, (2u << 16) | 24u, (2u << 16) | 1u, 0u,
        };
        if (!nxVoiceOob(AR_OP_SET_CFG, reinterpret_cast<const uint8_t *>(mfc), sizeof mfc))
            return 10;
        const uint32_t calKeys[12] = {
            kNxVoiceIidVcpm, kNxVoiceParamCalKeys, 32u, 0u,
            vsid, 3u,
            kNxVoiceCalKeyVolume, 3u,
            kNxVoiceCalKeyVolBoost, 0u,
            kNxVoiceCalKeyBwe, 0u,
        };
        if (!nxVoiceOob(AR_OP_SET_CFG, reinterpret_cast<const uint8_t *>(calKeys), sizeof calKeys))
            return 11;

        if (!nxVoiceGraphOp(AR_OP_GRAPH_PREPARE, kNxVoiceSgRx))
            return 12;
        nxVoiceRuntime.preparedRx = true;
        if (!nxVoiceGraphOp(AR_OP_GRAPH_START, kNxVoiceSgRx))
            return 13;
        nxVoiceRuntime.startedRx = true;
        if (!nxVoiceGraphOp(AR_OP_GRAPH_PREPARE, kNxVoiceSgTx))
            return 14;
        nxVoiceRuntime.preparedTx = true;
        if (!nxVoiceGraphOp(AR_OP_GRAPH_START, kNxVoiceSgTx))
            return 15;
        nxVoiceRuntime.startedTx = true;
        if (!nxVoiceMicSetMuted(false))
            return 16;
        nxVoiceRuntime.micOn = true;
        nxVoiceRuntime.call = *call;
        nxVoiceRuntime.route = route;
        nxVoiceRuntime.vsid = vsid;
        native_nx_voice[8] = 0;
        return 0;
    }();
    if (step == 0)
        return true;
    native_nx_voice[1] = -step;
    // Best-effort teardown; nxVoiceStop() marks the voice path terminal if the DSP
    // does not confirm STOP/CLOSE. Ordinary headphone graphs/mapping stay open.
    nxVoiceStop();
    return false;
}

// Called from publishService() before NativeIOA2 publication. Prepares the
// WCD938x handset mic so Receiver/HPMic endpoints can be advertised only when
// the board path is actually present; ordinary Speaker playback never depends
// on this preparation.
static bool nxVoicePrepare()
{
    if (gAudio.voicePrepared)
        return gAudio.voiceReady;
    gAudio.voicePrepared = true;
    gAudio.voiceReady = false;
    uint32_t enabled = 1;
    if (PE_parse_boot_argn("nx-voice", &enabled, sizeof enabled) && enabled == 0u) {
        IOLog("[voice] disabled by nx-voice=0\n");
        return false;
    }
    if (!gAudio.headphone)
        return false;
    if (!gAudio.up || !gAudio.bufferVa || !gAudio.handle || !gSwr.r.va || !nxTxDev) {
        IOLog("[voice] unavailable: audio/mic hardware not ready\n");
        return false;
    }
    if (!nxVoiceMicPrepare()) {
        IOLog("[voice] unavailable: handset mic prepare failed step=%d\n", (int)native_nx_voice[1]);
        return false;
    }
    gAudio.voiceReady = true;
    IOLog("[voice] prepared handset mic (WCD938x AMIC3/ADC2/TX3); receiver/speaker amp TFA98xx profiles unqualified\n");
    return true;
}

static void nxVoiceQuiesce()
{
    if (nxVoiceRuntime.active || nxVoiceRuntime.openedRx || nxVoiceRuntime.openedTx) {
        nxVoiceStop();
        gAudio.voiceRetry = nowMs() + 1000;
    }
    nxVoiceMicSetMuted(true);
}

// Called once per serve() iteration (only when serving userland, not during the
// boot tone). Returns true while the voice graph owns the path so the ordinary
// headphone state machine skips start/stop this iteration. When no call needs
// media it does not touch any ordinary state.
static bool nxVoicePoll()
{
    if (!gAudio.headphone || !gAudio.voiceReady) {
        if (nxVoiceRuntime.active)
            nxVoiceStop();
        return false;
    }
    NxVoiceCall selected = {};
    const bool needed = nx_voice_call_select(&selected);
    if (nxVoiceRuntime.active) {
        NxVoiceCall current = {};
        const int present = nx_voice_call_find(nx_voice_call_key(&nxVoiceRuntime.call), &current);
        if (present < 0)
            return true; // publication in progress; never treat as call end
        if (present == 0 || nx_voice_state_terminal(current.state) ||
            !nx_voice_media_needed(current.state, current.direction)) {
            IOLog("[voice] handoff stop call=%u sub=%u state=%u reason=ended\n",
                  nxVoiceRuntime.call.id, nxVoiceRuntime.call.sub, current.state);
            nxVoiceStop();
            return false;
        }
        if (needed &&
            (selected.id != nxVoiceRuntime.call.id || selected.sub != nxVoiceRuntime.call.sub)) {
            IOLog("[voice] handoff stop call=%u sub=%u reason=switch\n",
                  nxVoiceRuntime.call.id, nxVoiceRuntime.call.sub);
            nxVoiceStop();
            return false;
        }
        const uint32_t route = nxVoiceWantedRoute();
        if (route != nxVoiceRuntime.route) {
            if (!nxVoiceAmpConfigure(route)) {
                gAudio.voiceFailures++;
                gAudio.voiceRetry = nowMs() + 5000;
                IOLog("[voice] handoff stop call=%u route=%u reason=amp-route-failed\n",
                      nxVoiceRuntime.call.id, route);
                nxVoiceStop();
                return false;
            }
            nxVoiceRuntime.route = route;
            gAudio.voiceRoute = route;
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
            if (gAudio.ioa2)
                __atomic_store_n(&gAudio.ioa2->active_route, route, __ATOMIC_RELEASE);
#endif
        }
        return true;
    }
    if (!needed || gAudio.voiceUncertain || !gAudio.up)
        return false;
    const uint64_t now = nowMs();
    if (now < gAudio.voiceRetry)
        return false;
    const uint32_t route = nxVoiceWantedRoute();
    if (nxVoiceStart(&selected, route)) {
        nxVoiceRuntime.active = true;
        gAudio.voiceActive = true;
        gAudio.voiceRoute = route;
        gAudio.voiceRetry = 0;
        native_nx_voice[0] = 1;
        IOLog("[voice] handoff start call=%u sub=%u state=%u dir=%u route=%u vsid=%08x\n",
              selected.id, selected.sub, selected.state, selected.direction, route,
              nx_voice_vsid(&selected));
#if defined(SHENG_NATIVE_IOA2_AUDIO) && SHENG_NATIVE_IOA2_AUDIO && !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
        if (gAudio.ioa2)
            __atomic_store_n(&gAudio.ioa2->active_route, route, __ATOMIC_RELEASE);
#endif
        return true;
    }
    gAudio.voiceFailures++;
    gAudio.voiceRetry = now + 5000;
    native_nx_voice[0] = 2;
    IOLog("[voice] handoff fallback call=%u sub=%u state=%u dir=%u route=%u step=%d attempts=%u failures=%u\n",
          selected.id, selected.sub, selected.state, selected.direction, route,
          (int)native_nx_voice[1], gAudio.voiceAttempts, gAudio.voiceFailures);
    return false;
}
