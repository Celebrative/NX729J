#!/usr/bin/env python3
"""Host checks for the NX729J headphone/audio route (no phone, no kernel build).

1. package/tests/audioreach_host.c + ShengGpr.c + ShengAudioReach.c: AudioReach headphone device/stream graph packets.
2. package/tests/nx_wcd938x_host.c + Nx729jWcd938x.c: WCD938x init/DAC/class-H/PA sequence and RX SoundWire port plan.
3. package/tests/nx_headphone_route_host.c + Nx729jWcd938x.c: RX SoundWire master port/frame/bank plan and RX macro sequence.
4. Builds ShengAudio.driver for arm64e iOS 27 in a temporary directory and checks the generated code:
   no dlsym() result is stripped with xpaci and then called with authenticated blraaz on the same register (the
   audiomxd PAC crash that previously happened in vaSettingsAsk()).

All C tests are compiled with ASan/UBSan and -Werror.
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
PACKAGE = ROOT / 'package'
CC = ['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
      '-fno-sanitize-recover=all', '-I', str(PACKAGE)]


def run(args, **kw):
    return subprocess.run([str(a) for a in args], check=True, text=True, capture_output=True, **kw)


def run_case(name, sources, expect_prefix):
    with tempfile.TemporaryDirectory(prefix=f'nx-audio-{name}-') as td:
        exe = Path(td) / name
        run(CC + [str(s) for s in sources] + ['-o', str(exe)])
        result = subprocess.run([str(exe)], text=True, capture_output=True)
    sys.stderr.write(result.stderr)
    if result.returncode != 0 or not result.stdout.startswith(expect_prefix):
        raise SystemExit(f'{name} failed (rc={result.returncode}): {result.stdout!r}')
    print(result.stdout.strip())


def disassembly_regression(binary):
    """Refuse any xpaci xN followed by an authenticated call through the same stripped register."""
    text = run(['xcrun', '--sdk', 'iphoneos', 'otool', '-tvV', binary]).stdout
    function = None
    functions = {}
    for line in text.splitlines():
        m = re.match(r'^([A-Za-z_][A-Za-z0-9_.$]*):$', line.strip())
        if m:
            function = m.group(1)
            functions[function] = []
        elif function:
            functions[function].append(line)
    checked = 0
    for name in ('_vaSettingsAsk', '_Initialize'):
        if name not in functions:
            raise SystemExit(f'HAL disassembly is missing {name}')
        stripped = {}
        for line in functions[name]:
            m = re.search(r'\bxpaci\s+(x\d+)\b', line)
            if m:
                stripped[m.group(1)] = line.strip()
            m = re.search(r'\bblraaz\s+(x\d+)\b', line)
            if m:
                if m.group(1) in stripped:
                    raise SystemExit(f'PAC regression in {name}: {stripped[m.group(1)]} then {line.strip()}')
                checked += 1
    if checked == 0:
        raise SystemExit('HAL disassembly has no indirect authenticated calls to check')
    print(f'HAL arm64e check: {checked} authenticated dlsym call(s), no stripped-pointer call')


def srzl_source_check():
    """r20: the serialization-listener repair must not deadlock on rctx/category or stop after 30 s silently."""
    hal = (ROOT / 'hal/ShengAudioPlugIn.c').read_text()
    bootlog = (PACKAGE / 'BootLog.c').read_text()
    required = (
        'halVirtualAudioPluginDiag', 'halSerializationRead', 'halHasProperty', 'halIsSettable', 'halGetPropertySize',
        'const volatile uint32_t *)(cmsm + 0x74)', 'for (uint32_t i = 0;; ++i)', 'diag->va_iterations', 'diag->va_step',
        'diag->va_gcmsm_plugin', 'diag->va_readback_status', 'diag->va_exit_reason', 'halGetU32(va, \'vain\'',
        'kVaSrzlStNotReady', 'kVaSrzlStNoProperty', '.tv_sec = 1, .tv_nsec = 0', 'va_sleep_failures',
        'va_has_srzl', 'va_vain_value', 'diag->va_srzl_attempts',
        'vaSettingsSample', 'va_settings_guard', 'va_settings_kind', 'va_settings_format', 'va_throw_hook',
        'va_throw_offset', 'va_throw_type', 'va_throw_code', 'vaHookThrowAuth', 'ptrauth_sign_unauthenticated',
        '__cxa_throw', 'vaCoreProbe', 'va_vad_default', 'va_vad_actuator', 'va_hog_device', 'va_hog_actuator',
    )
    missing = [n for n in required if n not in hal]
    if missing:
        raise SystemExit(f'srzl repair regression: missing {missing}')
    forbidden = ('if (!session || !serialDone || rctxStatus || !category) continue;', 'for (int i = 0; i < 120; ++i)',
                 'const long ns = i < 120 ? 250L * 1000 * 1000 : 1000L * 1000 * 1000;')
    present = [n for n in forbidden if n in hal]
    if present:
        raise SystemExit(f'srzl repair regression: old blocking code present {present}')
    if '[audio-route] st=%d srzl=%u/%u sstat=%d rwbu=%d' not in bootlog or \
       '[audio-route2] vain=%d/%x has=%d/%d sz=%d/%u att=%u sf=%u' not in bootlog or \
       '[audio-route3] img=%d set=%u/%x/%x hook=%d th=%u@%x/%x/%x dev=%u/%x/%x hog=%d/%d' not in bootlog:
        raise SystemExit('BootLog [audio-route]/[audio-route2]/[audio-route3] diagnostics are missing the r22/r23 fields')
    print('srzl repair source check: vain init gate, uncontaminated custom-property calls and full diagnostics PASS')


def abi_layout_check():
    """r23: the diagnostic block must not overlap the property trace (r22's 2560 overlapped sf with the trace count)."""
    with tempfile.TemporaryDirectory(prefix='nx-audio-abi-') as td:
        src = Path(td) / 'layout.c'
        src.write_text('#include "ShengAudioAbi.h"\n'
                       '#include <stddef.h>\n'
                       '_Static_assert(SHENG_AUDIO_DIAG_OFFSET + sizeof(ShengAudioDiag) <= SHENG_AUDIO_TRACE_OFFSET, "diag overlaps trace");\n'
                       '_Static_assert(SHENG_AUDIO_TRACE_OFFSET + sizeof(ShengAudioTrace) <= SHENG_AUDIO_CONTROL_BYTES, "trace past control page");\n'
                       '_Static_assert(offsetof(ShengAudioActuatorControl, events) + sizeof(((ShengAudioActuatorControl *)0)->events) <= SHENG_AUDIO_ACT_HEADER_BYTES, "actuator events overlap the ring");\n'
                       'int main(void){return 0;}\n')
        run(CC + ['-I', str(PACKAGE), '-fsyntax-only', str(src)])
    print('audio ABI layout check: ShengAudioDiag clear of ShengAudioTrace and trace inside control page PASS')


def hal_check():
    srzl_source_check()
    abi_layout_check()
    with tempfile.TemporaryDirectory(prefix='nx-audio-hal-') as td:
        out = Path(td)
        run([sys.executable, str(HERE / 'build-sheng-audio-hal.py'), out, 'arm64e-apple-ios27.0'])
        binary = out / 'ShengAudio.driver/ShengAudio'
        if not binary.is_file():
            raise SystemExit('HAL build produced no executable')
        disassembly_regression(binary)
        trust = json.loads((out / 'trust.json').read_text())
        print(f'HAL build: {binary.name} arm64e iOS 27 CDHash {trust["cdhash"]}, PAC/dlsym regression check PASS')


def r92_haptics_timing_source_check():
    """The actuator bridge must leave the blocking audio thread and keep a shared timing history."""
    probe = (PACKAGE / 'AudioProbe.cpp').read_text()
    bridge = (PACKAGE / 'ShengAudioHaptics.c').read_text()
    hal = (ROOT / 'hal/ShengAudioPlugIn.c').read_text()
    bootlog = (PACKAGE / 'BootLog.c').read_text()
    required_probe = (
        'void hapBridgeThread(void *, wait_result_t)',
        'IOLockSleepDeadline(gAudio.lock, (event_t)&gAudio.hapWakeSeq',
        'wakeHapticsLoop()',
        'gAudio.hapticsReady && !gAudio.hapThreadStarted',
        'kernel_thread_start(hapBridgeThread',
        'SHENG_AUDIO_EV_SPK_PARK', 'SHENG_AUDIO_EV_SPK_PCM',
        'SHENG_AUDIO_EV_REQ_ACT_START',
        'extern "C" uint32_t sheng_audio_event_copy',
    )
    required_bridge = (
        'hap_event(h, SHENG_AUDIO_EV_HAP_STREAM_BEGIN', 'hap_event(h, SHENG_AUDIO_EV_HAP_LATE_SKIP',
        'hap_event(h, SHENG_AUDIO_EV_HAP_RUN_END', 'sound <= now ? ticks_us(e, now - sound) : -1',
    )
    required_hal = (
        'static void actEvent(', 'SHENG_AUDIO_EV_ACT_IO_START', 'SHENG_AUDIO_EV_ACT_LOUD',
        'SHENG_AUDIO_EV_ACT_QUIET', 'SHENG_AUDIO_EV_ACT_IO_STOP',
    )
    required_log = ('[audio event]', '[audio haptics event]', '[audio actuator event]', 'audio_event_name')
    missing = ([f'AudioProbe:{s}' for s in required_probe if s not in probe] +
               [f'bridge:{s}' for s in required_bridge if s not in bridge] +
               [f'HAL:{s}' for s in required_hal if s not in hal] +
               [f'BootLog:{s}' for s in required_log if s not in bootlog])
    if missing or 'now - sound < second' in bridge:
        raise SystemExit(f'r92 haptics isolation/timing check failed: missing={missing} or old one-second latency gate present')
    print('r92 haptics isolation/timing source check: independent bridge thread, shared monotonic events and full latency accounting PASS')


def r52_ring_timing_source_check():
    """r52: NativeIOA2 headphone playback must not zero-prime 40 ms without advancing the ring cursor."""
    probe = (PACKAGE / 'AudioProbe.cpp').read_text()
    bootlog = (PACKAGE / 'BootLog.c').read_text()
    required = (
        'const bool priming = gAudio.headphone && !nativeHeadphone && gAudio.next - gAudio.first < kInFlight;',
        'uint32_t native_nx_headphone_signal[8];',
        'if (produced > gAudio.ioa2OutPos + NATIVE_IOA2_RING_FRAMES)',
        'if (gAudio.ioa2OutPos + kPeriodFrames > produced)',
        'if (ioa2Output && !priming && (!nativeHeadphone || consumedRing)) gAudio.ioa2OutPos += kPeriodFrames;',
        'if (end < pos + lead) { gAudio.hpIdlePos = pos; return false; }',
    )
    missing = [n for n in required if n not in probe]
    if missing or 'lead=%u..%u' not in bootlog:
        raise SystemExit(f'r52 NativeIOA2 headphone timing check failed: missing {missing or ["BootLog lead"]}')
    print('r52 NativeIOA2 ring timing source check: no NativeIOA2 zero priming, bounded lead, overrun/underrun guards PASS')


def main():
    run_case('audioreach', [PACKAGE / 'tests/audioreach_host.c', PACKAGE / 'ShengGpr.c', PACKAGE / 'ShengAudioReach.c'],
             'PASS audioreach:')
    run_case('nx_wcd938x', [PACKAGE / 'tests/nx_wcd938x_host.c', PACKAGE / 'Nx729jWcd938x.c'], 'nx_wcd938x_host:')
    run_case('headphone_route', [PACKAGE / 'tests/nx_headphone_route_host.c', PACKAGE / 'Nx729jWcd938x.c'],
             'nx_headphone_route_host:')
    run_case('haptic_bridge', [PACKAGE / 'tests/sheng_audio_haptics_host.c', PACKAGE / 'ShengAudioHaptics.c'],
             'PASS: ShengAudio haptic bridge')
    r52_ring_timing_source_check()
    r92_haptics_timing_source_check()
    hal_check()
    print('PASS: NX729J audio host checks')


if __name__ == '__main__':
    main()
