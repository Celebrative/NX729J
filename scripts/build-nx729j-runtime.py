#!/usr/bin/env python3
"""Board wrapper for the upstream iOS 27 runtime builder, adding the NX729J-only pieces.

The upstream `scripts/build-boot-runtime.py` builds the common runtime (source-built NativeAdrenoMetal,
overlay_tool, Wi-Fi, Bluetooth, AppSync, Apple auth compatibility, video firmware, launchd cache and
owner trust).  This wrapper runs that builder unchanged after preparing an NX729J copy of the pinned
NativeMetal source with the two board adaptations the upstream iOS build does not carry:

  * flat iOS bundle publish-marker resolution beside the bundle;
  * the NX729J display-preparation hook (plain BGRA / QuartzCore EDR / framebuffer branch), compiled
    from package/Nx729jNativeMetalIos27Glue.mm;

and then layers the preserved NX729J runtime additions on the generated addon/trust bundle:
  * the NX729J iOS flashlight plug-in `mediacapture/H6ISP.mediacapture`;
  * `wifi-bin/unixnu-systemgroup-init` + one-shot `daemons/org.unixnu.systemgroup-init.plist`;
  * validation of the SystemOS Mav24 firmware and the signed `qcom-cellular`
    pdp_ip0/SCDynamicStore agent (`wifi-bin/qcom-cellular`, `daemons/org.unixnu.qcom.cellular.plist`);
  * `daemons/com.apple.jetsamproperties.D93.plist` (Spotlight 800 MB / iconservicesagent 128 MB);
  * the AppSync dylib rebuilt from the same upstream AppSync sources with the NX729J SpringBoard
    ControlCenter and dock-update guards;
  * the merged launchd cache (owner job + preserved environment overrides) and its owner trust entries.

It accepts the same `--request FILE` as the upstream builder and updates `generated.json` to the final
`nx729j-gpuaddon.bin` / `nx729j-owner-trust.bundle`.  Host-only: never touches the phone or its Data seed.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib
from pathlib import Path

# The upstream runtime request names the assembled core/build tree; when this
# script is run from there (the normal unixnu invocation: tree/scripts/...), the
# parent of scripts/ is that tree.  Fall back to the source checkout's core
# sibling for standalone host use.
_HERE = Path(__file__).resolve()
if (_HERE.parents[1] / 'scripts/build-boot-runtime.py').is_file():
    TREE = _HERE.parents[1]
elif (_HERE.parents[2] / 'core/scripts/build-boot-runtime.py').is_file():
    TREE = _HERE.parents[2] / 'core'
else:
    TREE = _HERE.parents[1]
HERE = Path(__file__).resolve().parent

OWNER_LABEL = 'org.unixnu.systemgroup-init'
OWNER_PLIST = 'daemons/' + OWNER_LABEL + '.plist'
OWNER_KEY = '/System/Library/LaunchDaemons/' + OWNER_LABEL + '.plist'
HELPER_ADDON = 'wifi-bin/unixnu-systemgroup-init'
CELL_LABEL = 'org.unixnu.qcom.cellular'
CELL_PLIST = 'daemons/' + CELL_LABEL + '.plist'
CELL_KEY = '/System/Library/LaunchDaemons/' + CELL_LABEL + '.plist'
CELL_ADDON = 'wifi-bin/qcom-cellular'
CELL_CHIP_ID = '0x002AF0E1u'
JETSAM_NAME = 'daemons/com.apple.jetsamproperties.D93.plist'
TORCH_NAME = 'H6ISP.mediacapture'
TORCH_ADDON = 'mediacapture/' + TORCH_NAME
APPSYNC_DYLIB = 'appsync/lib/UniXNUAppSync.dylib'
CAM_LABEL = 'com.apple.cameracaptured'
BACK_LABEL = 'com.apple.backboardd'
ICON_LABEL = 'com.apple.iconservices.iconservicesagent'
CAM_ENV = {'CI_ENABLE_METAL_GPU': '0', 'FORCE_SOFTWARE_RENDERER': '0',
           'CI_SKIP_PREWARMING_SDOF_RENDERING': '1'}
BACK_ENV = {'NATIVE_METAL_DISABLE_CAPTURE_SYNC': '1',
            'NATIVE_METAL_SCHEDULED_PRESENT': '1'}
ICON_ENV = {'FORCE_SOFTWARE_RENDERER': '0', 'CI_ENABLE_METAL_GPU': '0'}
FIXED_OWNER_JOB = {
    'Label': OWNER_LABEL,
    'ProgramArguments': ['/usr/libexec/unixnu-systemgroup-init'],
    'RunAtLoad': True,
    'KeepAlive': False,
    'ThrottleInterval': 0,
    'ProcessType': 'Background',
    'UserName': 'root',
    'Umask': 0o022,
    'StandardOutPath': '/var/log/unixnu-bg-services.log',
    'StandardErrorPath': '/var/log/unixnu-bg-services.log',
}
FIXED_CELLULAR_JOB = {
    'Label': CELL_LABEL,
    'ProgramArguments': ['/usr/libexec/qcom-cellular'],
    'RunAtLoad': True,
    'KeepAlive': True,
    'ThrottleInterval': 1,
    'ProcessType': 'Interactive',
    'UserName': 'root',
    'Umask': 0o022,
    'StandardOutPath': '/var/log/qcom-cellular.log',
    'StandardErrorPath': '/var/log/qcom-cellular.log',
}
# Same ad-hoc entitlement set as up-fuxi's build-fuxi-runtime.py for the shared
# upstream QcomCellularAgent: global SCDynamicStore writes for configd IPMonitor,
# plus CoreTelephony/CommCenter queries for the --radio-status child.
CELL_ENTITLEMENTS = {
    'com.apple.private.security.no-container': True,
    'platform-application': True,
    'com.apple.SystemConfiguration.SCDynamicStore-write-access': True,
    'com.apple.coretelephony.Identity.get': True,
    'com.apple.CommCenter.fine-grained': ['spi'],
}
DYLIB_FORBIDDEN = ('objc_getClassList', 'objc_copyClassList', 'objc_copyClassNamesForImage')
HELPER_JETSAM_DEFAULTS = (800, 128)


def fail(message: str) -> None:
    raise SystemExit('build-nx729j-runtime: ' + message)


def sha(path: Path) -> str:
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def read_addon(path: Path):
    data = Path(path).read_bytes()
    if data[:8] != b'NGPUADD2' or struct.unpack_from('<Q', data, 16)[0] != len(data):
        fail(f'{path} is not an NGPUADD2 addon')
    at, entries = 24, []
    for _ in range(struct.unpack_from('<I', data, 8)[0]):
        length, mode, size, packed = struct.unpack_from('<IIQQ', data, at)
        at += 24
        name = data[at:at + length - 1].decode()
        at += (length + 7) & ~7
        body = zlib.decompress(data[at:at + packed])
        at += (packed + 7) & ~7
        if len(body) != size:
            fail(f'{path}: bad size for {name}')
        entries.append((name, mode, body))
    if at != len(data):
        fail(f'{path}: trailing bytes')
    if len({n for n, _, _ in entries}) != len(entries):
        fail(f'{path}: duplicate addon entries')
    return entries


def write_addon(path: Path, entries) -> None:
    def pad(data: bytes) -> bytes:
        return data + bytes(-len(data) % 8)

    body = b''
    for name, mode, data in entries:
        raw = name.encode() + b'\0'
        if len(raw) > 160:
            fail(f'addon path too long: {name}')
        packed = zlib.compress(data, 9)
        body += struct.pack('<IIQQ', len(raw), mode, len(data), len(packed)) + pad(raw) + pad(packed)
    Path(path).write_bytes(b'NGPUADD2' + struct.pack('<IIQ', len(entries), 0, 24 + len(body)) + body)


def trust_modules(data: bytes):
    count = struct.unpack_from('<I', data)[0]
    starts = list(struct.unpack_from(f'<{count}I', data, 4)) + [len(data)]
    modules = [data[starts[i]:starts[i + 1]] for i in range(count)]
    known = set()
    for module in modules:
        version, _, entries = struct.unpack_from('<I16sI', module)
        stride = {0: 20, 1: 22, 2: 24}.get(version)
        if stride is None or len(module) != 24 + entries * stride:
            fail('invalid owner trust module')
        known.update(module[24 + i * stride:44 + i * stride].hex() for i in range(entries))
    return modules, known


def load_upstream():
    path = TREE / 'scripts/build-boot-runtime.py'
    if not path.is_file():
        fail(f'missing upstream runtime builder {path}')
    spec = importlib.util.spec_from_file_location('upstream_boot_runtime', path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def prepare_native_metal(device: Path, out: Path) -> dict:
    source = (TREE / 'drivers/NativeMetal').resolve()
    if not (source / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm').is_file():
        fail(f'NativeMetal source missing: {source}')
    glue = device / 'package/Nx729jNativeMetalIos27Glue.mm'
    if not glue.is_file():
        fail(f'missing NX NativeMetal display glue: {glue}')
    prepared = TREE / 'build/nx729j/NativeMetal-source'
    if prepared.exists():
        shutil.rmtree(prepared)
    prepared.mkdir(parents=True)
    for name in ('objc', 'cpp', 'schema', 'rust'):
        src = source / name
        if src.is_dir():
            shutil.copytree(src, prepared / name,
                            ignore=shutil.ignore_patterns('.git', 'target', '__pycache__', '*.o'))
    for name in ('Cargo.toml', 'Cargo.lock'):
        if (source / name).is_file():
            shutil.copy2(source / name, prepared / name)
    if (source / '.cargo').is_dir():
        shutil.copytree(source / '.cargo', prepared / '.cargo')
    revision = subprocess.run(['git', '-C', str(source), 'rev-parse', 'HEAD'], text=True,
                              capture_output=True)
    if revision.returncode == 0:
        (prepared / '.driver-rev').write_text(revision.stdout.strip() + '\n')
    objc = prepared / 'objc/NativeAdrenoMetalV2'
    mm = objc / 'NativeAdrenoMetalV2.mm'
    text = mm.read_text()
    # 1. Declaration and display-preparation hook at NativeAdrenoMetalDevice init.
    decl = 'extern "C" void nx729j_ios27_native_metal_prepare(void);\n'
    anchor = 'static BOOL nm_check_publish_marker(void) {'
    if decl not in text:
        if text.count(anchor) != 1:
            fail('NativeMetal publish-marker anchor changed')
        text = text.replace(anchor, decl + anchor, 1)
    old_marker = '''    // .../GPUBundles/NativeAdrenoMetal.bundle/Contents/MacOS/NativeAdrenoMetal
    NSString *bundleDir = [[[exePath stringByDeletingLastPathComponent]
        stringByDeletingLastPathComponent] stringByDeletingLastPathComponent];'''
    new_marker = '''    NSString *exeDir = [exePath stringByDeletingLastPathComponent];
    // macOS: .../GPUBundles/NativeAdrenoMetal.bundle/Contents/MacOS/NativeAdrenoMetal
    // iOS flat bundle: .../addons/NativeAdrenoMetal.bundle/NativeAdrenoMetal
    NSString *bundleDir = [[exeDir lastPathComponent] isEqualToString:@"MacOS"]
        ? [[exeDir stringByDeletingLastPathComponent] stringByDeletingLastPathComponent]
        : exeDir;'''
    if old_marker in text and 'NSString *bundleDir = [exePath stringByDeletingLastPathComponent];' not in text:
        text = text.replace(old_marker, new_marker, 1)
    elif new_marker not in text and 'NSString *bundleDir = [exePath stringByDeletingLastPathComponent];' not in text:
        fail('NativeMetal publish-marker block unexpectedly changed')
    old_init = '''@implementation NativeAdrenoMetalDevice

- (instancetype)initWithAcceleratorPort:(io_service_t)port {
    // Keep this IOGPUMetalDevice discovery shell alive forever because -[IOGPUMetalDevice dealloc]'''
    new_init = '''@implementation NativeAdrenoMetalDevice

- (instancetype)initWithAcceleratorPort:(io_service_t)port {
    nx729j_ios27_native_metal_prepare();
    // Keep this IOGPUMetalDevice discovery shell alive forever because -[IOGPUMetalDevice dealloc]'''
    init_prefix = '''@implementation NativeAdrenoMetalDevice

- (instancetype)initWithAcceleratorPort:(io_service_t)port {
'''
    init_patched_prefix = init_prefix + '    nx729j_ios27_native_metal_prepare();\n'
    if old_init in text:
        text = text.replace(old_init, new_init, 1)
    elif init_patched_prefix in text:
        pass
    elif init_prefix in text:
        text = text.replace(init_prefix, init_patched_prefix, 1)
    else:
        fail('NativeMetal accelerator init anchor changed')
    mm.write_text(text)
    shutil.copy2(glue, objc / 'Nx729jNativeMetalIos27Glue.mm')
    report = {'source': str(source), 'prepared': str(prepared),
              'revision': revision.stdout.strip() if revision.returncode == 0 else None,
              'mm_sha256': sha(mm), 'glue_sha256': sha(glue)}
    (TREE / 'build/nx729j/native-metal-source.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'NX NativeMetal source prepared: {prepared}', flush=True)
    return report


def helper_group_lists(source: Path):
    text = source.read_text()
    groups = {}
    for key, name in (('system', 'kSystemGroups'), ('app', 'kAppGroups')):
        match = re.search(r'static const char \*const ' + name + r'\[\] = \{(.*?)\};', text, re.S)
        if not match:
            fail(f'cannot find {name} in {source}')
        values = re.findall(r'"([^"]+)"', match.group(1))
        if not values or len(values) != len(set(values)):
            fail(f'{name} is empty or has duplicates')
        groups[key] = values
    return groups



def verify_mav24_firmware(os_root: Path) -> dict:
    source = '/usr/standalone/update/Mav24.Release.bbfw'
    bbfw = os_root / source.lstrip('/')
    with zipfile.ZipFile(bbfw) as archive:
        names = archive.namelist()
        if len(set(names)) != len(names) or not {'Info.plist', 'xbl_cfg.elf', 'qdsp6sw.mbn', 'bbcfg.mbn'} <= set(names):
            fail('invalid stock Mav24 archive inventory')
        damaged = archive.testzip()
        if damaged is not None:
            fail(f'stock Mav24 archive entry failed CRC: {damaged}')
    return {'source': source, 'sha256': sha(bbfw), 'entries': len(names)}


def build_mav24_addon_tree(bbfw: Path) -> dict:
    """Seed the exact directory the agent repairs from the stock archive.
    Leave the two large images for streaming extraction on the phone."""
    stage_path = HERE / 'stage-nx729j-mav24-firmware.py'
    spec = importlib.util.spec_from_file_location('nx_mav24_stage', stage_path)
    stage = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(stage)
    with zipfile.ZipFile(bbfw) as archive:
        stage.check_inventory(archive)
        files = {name: archive.read(name) for name in stage.EXPECTED_BBFW - stage.STREAM_ON_DEVICE}
    if 'Options.plist' in files and len(files['Options.plist']) != 0:
        fail('stock Mav24 Options.plist unexpectedly non-empty')
    entries = {f'mav24-stock/Baseband/Mav24/{name}': (0o644, body)
               for name, body in sorted(files.items())}
    return {'entries': entries, 'report': {
        'source_bbfw_sha256': sha(bbfw), 'files': len(entries),
        'raw_bytes': sum(len(body) for _, body in entries.values()),
        'placeholders': [], 'stream_on_device': sorted(stage.STREAM_ON_DEVICE),
        'genuine_small_files': sorted(files),
    }}

def build_cellular_agent(device: Path, work: Path, pagesize: int) -> dict:
    """Build the upstream pdp_ip0/SCDynamicStore cellular agent for this phone's Mav24."""
    candidates = [TREE / 'drivers/QcomSdx70Baseband']
    if os.environ.get('UNIXNU_NX_SDX70'):
        candidates.insert(0, Path(os.environ['UNIXNU_NX_SDX70']))
    if os.environ.get('UNIXNU_BUILD_CORE'):
        candidates.append(Path(os.environ['UNIXNU_BUILD_CORE']) / 'drivers/QcomSdx70Baseband')
    candidates.append(device.parent / 'core/drivers/QcomSdx70Baseband')
    sdx70 = next((p for p in candidates if (p / 'userspace/QcomCellularAgent.mm').is_file()), None)
    if sdx70 is None:
        fail(f'missing upstream cellular agent source under: {", ".join(str(p) for p in candidates)}')
    source = sdx70 / 'userspace/QcomCellularAgent.mm'
    commcenter = sdx70 / 'commcenter'
    if not source.is_file():
        fail(f'missing upstream cellular agent source: {source}')
    out = work / 'qcom-cellular'
    out.mkdir()
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    binary = out / 'qcom-cellular'
    command = [
        'xcrun', 'clang++', '-target', 'arm64e-apple-ios27.0', '-isysroot', sdk,
        '-fobjc-arc', '-O2', '-Wall', '-Wextra', '-Werror',
        '-DQCOM_CELLULAR_LINK_IOKIT=1',
        '-I', str(commcenter), '-I', str(source.parent), '-DQCOM_NX_MAV24_ONLY=1',
        str(source), '-framework', 'Foundation', '-framework', 'CoreFoundation',
        '-framework', 'CoreTelephony', '-framework', 'SystemConfiguration',
        '-framework', 'IOKit', '-lz',
        '-Wl,-no_warn_inits', '-o', str(binary),
    ]
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode:
        fail('cellular agent compile failed:\n' + (result.stdout + result.stderr)[-8000:])
    entitlements = out / 'entitlements.plist'
    entitlements.write_bytes(plistlib.dumps(CELL_ENTITLEMENTS))
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
                    '--digest-algorithm', 'sha256', '--identifier', CELL_LABEL,
                    '--entitlements', str(entitlements), str(binary)], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(binary)], check=True)
    detail = subprocess.run(['codesign', '-d', '--verbose=4', str(binary)], check=True,
                            capture_output=True, text=True)
    text = detail.stdout + detail.stderr
    ident = re.search(r'^Identifier=(.+)$', text, re.M)
    cdhash = re.search(r'^CDHash=([0-9a-f]{40})$', text, re.M)
    if not ident or ident.group(1) != CELL_LABEL or not cdhash:
        fail('unexpected cellular agent signature')
    embedded = subprocess.run(['codesign', '-d', '--entitlements', ':-', '--xml', str(binary)],
                              check=True, capture_output=True, text=True)
    try:
        signed_entitlements = plistlib.loads(embedded.stdout.encode())
    except Exception as error:
        fail(f'unreadable cellular agent entitlements: {error}')
    if signed_entitlements != CELL_ENTITLEMENTS:
        fail(f'cellular agent entitlements mismatch: {signed_entitlements!r}')
    report = {
        'path': binary, 'cdhash': cdhash.group(1), 'sha256': sha(binary),
        'source': str(source), 'source_sha256': sha(source),
        'chip_id': CELL_CHIP_ID, 'identifier': CELL_LABEL,
        'label': CELL_LABEL, 'launchd_job': FIXED_CELLULAR_JOB,
        'entitlements': signed_entitlements, 'entitlements_sha256': sha(entitlements),
        'entitlements_verified': True,
    }
    print(f'NX cellular agent built: {binary} cdhash={cdhash.group(1)}', flush=True)
    return report

def build_helper(device: Path, work: Path, pagesize: int) -> dict:
    source = device / 'scripts/unixnu_systemgroup_init.c'
    if not source.is_file():
        fail(f'missing helper source: {source}')
    if 'MCM did not create app group' not in source.read_text():
        fail('helper source lacks the MCM-only AppGroup fix')
    groups = helper_group_lists(source)
    out = work / 'helper'
    out.mkdir()
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    binary = out / 'unixnu-systemgroup-init'
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios27.0',
                    '-isysroot', sdk, '-O2', '-Wall', '-Wextra', '-Werror', '-framework', 'CoreFoundation',
                    str(source), '-o', str(binary)], check=True)
    entitlements = out / 'entitlements.plist'
    entitlements.write_bytes(plistlib.dumps({
        'com.apple.private.security.no-container': True,
        'com.apple.security.exception.files.absolute-path.read-write': [
            '/private/var/containers/', '/private/var/mobile/Containers/'],
        'com.apple.private.MobileContainerManager.lookup': True,
        'com.apple.private.MobileContainerManager.allowed': True,
        'com.apple.security.system-groups': groups['system'],
        'com.apple.security.system-group-containers': groups['system'],
        'com.apple.security.application-groups': groups['app'],
    }))
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
                    '--identifier', 'org.unixnu.systemgroup-init',
                    '--entitlements', str(entitlements), str(binary)], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(binary)], check=True)
    detail = subprocess.run(['codesign', '--display', '--verbose=4', str(binary)], check=True,
                            capture_output=True, text=True).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        fail('helper has no CDHash')
    return {'path': binary, 'cdhash': match.group(1), 'sha256': sha(binary), 'source_sha256': sha(source),
            'groups': {'system': len(groups['system']), 'app': len(groups['app'])},
            'entitlements': json.loads(json.dumps(plistlib.loads(entitlements.read_bytes())))}


def build_torch(device: Path, work: Path, pagesize: int) -> dict:
    out = work / 'torch'
    subprocess.run([sys.executable, str(device / 'scripts/build-nx729j-torch-plugin.py'), '--out', str(out),
                    '--pagesize', str(pagesize)],
                   check=True)
    trust = json.loads((out / 'trust.json').read_text())
    file = out / TORCH_NAME
    if not file.is_file() or sha(file) != trust.get('executable_sha256'):
        fail('torch plug-in build report mismatch')
    return {'path': file, 'cdhash': trust['cdhash'], 'sha256': sha(file), 'trust': trust}


def build_audio_hal(device: Path, work: Path, pagesize: int) -> dict:
    # CoreAudio HAL plug-in exposing the NX729J AW86927 actuator to CoreHaptics.  The preserved r52 source carries the
    # actuator-only transition profile and the 24A446 VirtualAudio/D93 routing fixes; the target is this image's
    # arm64e iOS 27 audio server, with the selected kernel's signature page size.
    out = work / 'audio-hal'
    result = subprocess.run([sys.executable, str(device / 'scripts/build-sheng-audio-hal.py'), str(out),
                             'arm64e-apple-ios27.0', '--actuator-only'],
                            env=dict(os.environ, UNIXNU_PAGE_SIZE=str(pagesize)),
                            capture_output=True, text=True)
    if result.returncode:
        fail('audio HAL build failed:\n' + (result.stdout + result.stderr)[-8000:])
    trust = json.loads((out / 'trust.json').read_text())
    if (not trust.get('actuator_only_default') or trust.get('page_size') != pagesize or
            not re.fullmatch(r'[0-9a-f]{40}', trust.get('cdhash', ''))):
        fail('audio HAL build report mismatch')
    bundle = out / 'ShengAudio.driver'
    entries = {}
    for path in sorted(bundle.rglob('*')):
        if path.is_file():
            relative = path.relative_to(bundle).as_posix()
            mode = 0o755 if relative == 'ShengAudio' else 0o644
            entries['audio/ShengAudio.driver/' + relative] = (mode, path.read_bytes())
    required = {'audio/ShengAudio.driver/Info.plist', 'audio/ShengAudio.driver/ShengAudio',
                'audio/ShengAudio.driver/_CodeSignature/CodeResources'}
    if set(entries) != required:
        fail(f'unexpected audio HAL bundle file set: {sorted(entries)}')
    return {'cdhash': trust['cdhash'], 'actuator_only_default': True, 'entries': entries,
            'page_size': pagesize,
            'source_sha256': sha(device / 'hal/ShengAudioPlugIn.c'),
            'script_sha256': sha(device / 'scripts/build-sheng-audio-hal.py')}


def build_appsync_dylib(device: Path, work: Path, pagesize: int) -> dict:
    sources = [TREE / 'scripts/appsync' / name for name in ('AppSync.m', 'Signing.m', 'BacklightMode.m')]
    guards = [device / 'package/Nx729jControlCenterGuard.m', device / 'package/Nx729jDockUpdateGuard.m']
    for path in sources + guards:
        if not path.is_file():
            fail(f'missing AppSync source: {path}')
    out = work / 'appsync'
    (out / 'lib').mkdir(parents=True)
    target = out / 'lib/UniXNUAppSync.dylib'
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    cmd = ['xcrun', 'clang', '-target', 'arm64e-apple-ios27.0', '-isysroot', sdk, '-fobjc-arc',
           '-O2', '-Wall', '-Wextra', '-Werror', '-framework', 'Foundation',
           *[str(s) for s in sources + guards], '-dynamiclib',
           '-install_name', '/usr/lib/UniXNUAppSync.dylib',
           '-Wl,-no_warn_inits', '-Wl,-reexport_framework,Foundation',
           '-Wl,-compatibility_version,3000', '-Wl,-current_version,5027.0.69',
           '-o', str(target)]
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode or 'warning:' in result.stdout + result.stderr:
        fail('AppSync dylib compile failed:\n' + (result.stdout + result.stderr)[-8000:])
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
                    '--digest-algorithm', 'sha256', '--identifier', 'org.unixnu.appsync',
                    str(target)], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(target)], check=True)
    detail = subprocess.run(['codesign', '-d', '--verbose=4', str(target)], check=True,
                            capture_output=True, text=True)
    text = detail.stdout + detail.stderr
    ident = re.search(r'^Identifier=(.+)$', text, re.M)
    cdhash = re.search(r'^CDHash=([0-9a-f]{40})$', text, re.M)
    if not ident or ident.group(1) != 'org.unixnu.appsync' or not cdhash:
        fail('unexpected AppSync dylib signature')
    undef = subprocess.run(['xcrun', 'nm', '-u', str(target)], check=True,
                           capture_output=True, text=True).stdout
    for forbidden in DYLIB_FORBIDDEN:
        if forbidden in undef:
            fail(f'AppSync dylib references forbidden {forbidden}')
    return {'path': target, 'cdhash': cdhash.group(1), 'sha256': sha(target),
            'sources': {str(p): sha(p) for p in sources + guards}}


def edit_jetsam(os_root: Path, target: Path) -> dict:
    original_path = os_root / 'System/Library/LaunchDaemons/com.apple.jetsamproperties.D93.plist'
    if not original_path.is_file():
        fail(f'missing OS jetsam properties {original_path}')
    original = original_path.read_bytes()
    doc = plistlib.loads(original)
    try:
        spot = doc['Version4']['SystemApp']['Override']['com.apple.Spotlight']
        icon = doc['Version4']['Daemon']['Override'][ICON_LABEL]
    except KeyError as exc:
        fail(f'unexpected jetsam properties layout: missing {exc}')
    spotlight_mb, iconservices_inactive_mb = HELPER_JETSAM_DEFAULTS
    changes = [
        ('Version4.SystemApp.Override.com.apple.Spotlight.ActiveSoftMemoryLimit',
         spot, 'ActiveSoftMemoryLimit', spotlight_mb),
        ('Version4.Daemon.Override.com.apple.iconservices.iconservicesagent.InactiveHardMemoryLimit',
         icon, 'InactiveHardMemoryLimit', iconservices_inactive_mb),
    ]
    changed = {}
    for key, holder, field, value in changes:
        if field not in holder:
            fail(f'jetsam key absent: {key}')
        changed[key] = {'from': holder[field], 'to': value}
        holder[field] = value
    target.write_bytes(plistlib.dumps(doc, fmt=plistlib.FMT_BINARY, sort_keys=False))
    if plistlib.loads(target.read_bytes()) != doc:
        fail('jetsam plist did not round-trip')
    return {'source': str(original_path), 'source_sha256': hashlib.sha256(original).hexdigest(),
            'output_sha256': sha(target), 'changes': changed}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--request', type=Path, required=True)
    args = parser.parse_args()
    request_path = args.request.resolve()
    request = json.loads(request_path.read_text())
    global TREE
    if request.get('tree'):
        TREE = Path(request['tree']).resolve()
    if not (TREE / 'scripts/build-boot-runtime.py').is_file():
        fail(f'upstream runtime tree missing build-boot-runtime.py: {TREE}')
    out = Path(request['output']).resolve()
    device = Path(request.get('device') or os.environ.get('UNIXNU_DEVICE') or '').resolve()
    if not (device / 'package').is_dir():
        fail(f'device repository missing: {device}')
    out.mkdir(parents=True, exist_ok=True)

    # Tool environment: this Mac uses MacPorts LLVM and local lld; keep the upstream builders working.
    workspace = device.parents[2]
    path_parts = [str(workspace / 'work/lld-build/bin'), '/opt/local/libexec/llvm-23/bin',
                  '/opt/local/bin', '/Users/j/.cargo/bin', os.environ.get('PATH', '')]
    env = dict(os.environ, PATH=':'.join(path_parts))
    os.environ.update(env)

    native_report = prepare_native_metal(device, out)
    os.environ['NATIVE_METAL_DIR'] = native_report['prepared']
    env['NATIVE_METAL_DIR'] = native_report['prepared']

    print('Running upstream build-boot-runtime.py for the common iOS 27 runtime', flush=True)
    core_builder = TREE / 'scripts/build-boot-runtime.py'
    subprocess.run([sys.executable, str(core_builder), '--request', str(request_path)],
                   env=env, check=True)
    generated_path = out / 'generated.json'
    if not generated_path.is_file():
        fail('upstream runtime builder did not write generated.json')
    base_generated = json.loads(generated_path.read_text())
    base_addon = Path(base_generated['gpu_addon']).resolve()
    base_trust = Path(base_generated['trust_cache']).resolve()
    if not base_addon.is_file() or not base_trust.is_file():
        fail('upstream runtime builder did not produce addon/trust outputs')
    upstream = load_upstream()
    pagesize = upstream.resolve_pagesize(request)

    with tempfile.TemporaryDirectory(prefix='nx729j-stage-', dir=out) as td:
        work = Path(td)
        # Read the OS root for the jetsam override.
        mount_work = work / 'os-mount-parent'
        mount_work.mkdir()
        with upstream.os_mount(Path(request['os_image']), mount_work) as os_root:
            jetsam_path = work / 'jetsam.plist'
            jetsam_report = edit_jetsam(os_root, jetsam_path)
            mav24 = verify_mav24_firmware(os_root)
            mav24_tree = build_mav24_addon_tree(os_root / mav24['source'].lstrip('/'))

        helper = build_helper(device, work, pagesize)
        torch = build_torch(device, work, pagesize)
        audio_hal = build_audio_hal(device, work, pagesize)
        appsync = build_appsync_dylib(device, work, pagesize)
        cellular = build_cellular_agent(device, work, pagesize)

        # Launchd cache: add the owner helper + cellular agent jobs and preserve/ensure environment overrides.
        before = read_addon(base_addon)
        by_name = {name: (mode, body) for name, mode, body in before}
        for required in ('xpc/launchd.plist', 'xpc/launchd.plist.sig', APPSYNC_DYLIB):
            if required not in by_name:
                fail(f'base runtime addon missing {required}')
        cache_doc = plistlib.loads(by_name['xpc/launchd.plist'][1])
        # Preserve the stock D93AP cellular services advertised by CommCenter.
        # r224/r225 blocked because the stubbed CommCenter could not progress its
        # NAS/QMI observers; the upstream #22/#23 fixes resolve that starvation.
        # Removing these services leaves Cellular with only its header.
        cc_key = '/System/Library/LaunchDaemons/com.apple.CommCenter.plist'
        plan_services = ['com.apple.commcenter.carrierspace.xpc', 'com.apple.CellularPlanDaemon.xpc']
        cc = cache_doc['LaunchDaemons'][cc_key]
        if cc.get('_LimitLoadToDeviceTree') != 'baseband' or any(
                cc['MachServices'].get(service) is not True for service in plan_services):
            fail('unexpected D93AP cellular launchd service layout')
        for key in (OWNER_KEY, CELL_KEY):
            if key in cache_doc.get('LaunchDaemons', {}):
                del cache_doc['LaunchDaemons'][key]
        source_file = work / 'base-launchd.plist'
        source_file.write_bytes(plistlib.dumps(cache_doc, fmt=plistlib.FMT_BINARY, sort_keys=False))
        daemons = work / 'daemons'
        daemons.mkdir()
        (daemons / (OWNER_LABEL + '.plist')).write_bytes(
            plistlib.dumps(FIXED_OWNER_JOB, fmt=plistlib.FMT_XML, sort_keys=False))
        (daemons / (CELL_LABEL + '.plist')).write_bytes(
            plistlib.dumps(FIXED_CELLULAR_JOB, fmt=plistlib.FMT_XML, sort_keys=False))
        merged = work / 'launchd.plist'
        cache_report = upstream.merge_launchd_cache(
            source_file, daemons, merged,
            job_environment={CAM_LABEL: CAM_ENV, BACK_LABEL: BACK_ENV, ICON_LABEL: ICON_ENV})
        if cache_report['added_jobs'] != sorted([OWNER_KEY, CELL_KEY]):
            fail(f"unexpected added launchd jobs: {cache_report['added_jobs']}")
        cache_report.update(upstream.sign_launchd_cache(merged, pagesize=pagesize))
        new_cache_cdhash = upstream.verified_cdhash(merged, merged.with_suffix('.plist.sig'))
        cache_report['cdhash'] = new_cache_cdhash
        merged_bytes = merged.read_bytes()
        if plistlib.loads(merged_bytes)['LaunchDaemons'][cc_key] != cc:
            fail('unexpected CommCenter job change during cache merge')
        cache_report['nx_retained_services'] = plan_services
        sig_bytes = merged.with_suffix('.plist.sig').read_bytes()

        replacements = {
            'xpc/launchd.plist': (0o644, merged_bytes),
            'xpc/launchd.plist.sig': (0o644, sig_bytes),
            APPSYNC_DYLIB: (0o755, appsync['path'].read_bytes()),
        }
        additions = {
            TORCH_ADDON: (0o755, torch['path'].read_bytes()),
            HELPER_ADDON: (0o755, helper['path'].read_bytes()),
            CELL_ADDON: (0o755, cellular['path'].read_bytes()),
            OWNER_PLIST: (0o644, (daemons / (OWNER_LABEL + '.plist')).read_bytes()),
            CELL_PLIST: (0o644, (daemons / (CELL_LABEL + '.plist')).read_bytes()),
            JETSAM_NAME: (0o644, jetsam_path.read_bytes()),
            **mav24_tree['entries'],
            **audio_hal['entries'],
        }
        for name in replacements:
            if name not in by_name:
                fail(f'base runtime addon missing replace target {name}')
        after, changed, added = [], [], []
        for name, mode, body in before:
            if name in replacements:
                new_mode, new_body = replacements[name]
                if new_body != body:
                    changed.append(name)
                after.append((name, new_mode, new_body))
            elif name in additions:
                new_mode, new_body = additions[name]
                if new_body != body:
                    changed.append(name)
                after.append((name, new_mode, new_body))
            else:
                after.append((name, mode, body))
        for name, (mode, body) in additions.items():
            if name not in by_name:
                after.append((name, mode, body))
                added.append(name)
        # Verify every preserved entry is byte-identical.
        for name, mode, body in before:
            if name in replacements or name in additions:
                continue
            kept = next((x for x in after if x[0] == name), None)
            if kept != (name, mode, body):
                fail(f'preserved addon entry changed: {name}')

        # Trust bundle: preserve every base module and append only missing CDHashes.
        base_trust_bytes = base_trust.read_bytes()
        base_mods, known = trust_modules(base_trust_bytes)
        new_cdhashes = {torch['cdhash'], helper['cdhash'], appsync['cdhash'], audio_hal['cdhash'],
                        cellular['cdhash'], new_cache_cdhash}
        needed = sorted(new_cdhashes - known)
        trust_tmp = work / 'owner-trust.bundle'
        if needed:
            subprocess.run([sys.executable, str(TREE / 'scripts/trust-append-module.py'),
                            str(base_trust), str(trust_tmp), *needed], check=True)
        else:
            shutil.copy2(base_trust, trust_tmp)
        new_trust = trust_tmp.read_bytes()
        new_mods, now_known = trust_modules(new_trust)
        if new_mods[:len(base_mods)] != base_mods:
            fail('original owner trust modules were modified')
        for digest in sorted(new_cdhashes):
            if digest not in now_known:
                fail(f'new CDHash missing from owner trust: {digest}')

        stage = work / 'final'
        stage.mkdir()
        write_addon(stage / 'gpuaddon.bin', after)
        decoded = read_addon(stage / 'gpuaddon.bin')
        if [(n, m) for n, m, _ in decoded] != [(n, m) for n, m, _ in after]:
            fail('addon readback metadata mismatch')
        if any(decoded[i][2] != after[i][2] for i in range(len(after))):
            fail('addon readback body mismatch')
        (stage / 'owner-trust.bundle').write_bytes(new_trust)

        final_addon = out / 'nx729j-gpuaddon.bin'
        final_trust = out / 'nx729j-owner-trust.bundle'
        os.replace(stage / 'gpuaddon.bin', final_addon)
        os.replace(stage / 'owner-trust.bundle', final_trust)
        generated = dict(base_generated, gpu_addon=str(final_addon), trust_cache=str(final_trust))
        generated_path.write_text(json.dumps(generated, indent=2) + '\n')
        report = {
            'schema': 'nx729j-ios27-r53-runtime-v1',
            'base_addon': str(base_addon), 'base_trust': str(base_trust),
            'base_addon_sha256': sha(base_addon), 'base_trust_sha256': sha(base_trust),
            'replaced_addon_entries': sorted(replacements),
            'changed_addon_entries': sorted(changed),
            'added_addon_entries': sorted(added),
            'preserved_addon_entries': len(before) - len(changed) - len(set(changed) & set(additions)),
            'original_addon_entries': len(before), 'final_addon_entries': len(after),
            'native_metal_source': native_report,
            'torch': {'cdhash': torch['cdhash'], 'sha256': torch['sha256'], 'trust': torch['trust']},
            'audio_hal': {k: v for k, v in audio_hal.items() if k not in ('entries', 'path')},
            'mav24': mav24,
            'mav24_addon_tree': mav24_tree['report'],
            'cellular_agent': {k: v for k, v in cellular.items() if k != 'path'},
            'cellular_bbfw': {'source': mav24['source'], 'sha256': mav24['sha256']},
            'helper': {k: v for k, v in helper.items() if k != 'path'},
            'appsync': {k: v for k, v in appsync.items() if k != 'path'},
            'jetsam': jetsam_report,
            'launchd_cache': cache_report,
            'launchd_job_environment': {CAM_LABEL: CAM_ENV, BACK_LABEL: BACK_ENV,
                                        ICON_LABEL: ICON_ENV},
            'owner_job': {'key': OWNER_KEY, 'job': FIXED_OWNER_JOB},
            'cellular_job': {'key': CELL_KEY, 'job': FIXED_CELLULAR_JOB},
            'original_trust_modules': len(base_mods), 'final_trust_modules': len(new_mods),
            'appended_cdhashes': needed,
            'files': {'gpuaddon.bin': sha(final_addon), 'owner-trust.bundle': sha(final_trust)},
            'data_seed_changed': False, 'phone_touched': False,
        }
        (out / 'nx729j-runtime.json').write_text(json.dumps(report, indent=2) + '\n')
        print(json.dumps({'passed': True, 'output': str(out),
                          'addon_sha256': report['files']['gpuaddon.bin'],
                          'trust_sha256': report['files']['owner-trust.bundle'],
                          'added': sorted(added), 'changed': sorted(changed),
                          'trust_modules': f'{len(base_mods)} -> {len(new_mods)}',
                          'audio_cdhash': audio_hal['cdhash'],
                          'appended_cdhashes': needed}, indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
