#!/usr/bin/env python3
"""Owner overlays for sealed system files, built from the mounted OS image ([payload.runtime] overlay_tool).

Reused from UniXNU-aston/scripts/aston-runtime-overlays.py. configd's InterfaceNamer publishes Plugin:InterfaceNamer once
IOKit is quiet with IONetworkStack open, once the interfaces of the previous boot are named, or when its timer runs out:
WaitStackTimeout (300 s) while IONetworkStack is missing, WaitQuietTimeout (240 s) after it appears.
SCNetworkInterfaceCopyAll() waits for that key without a timeout of its own, and Settings calls it on its main thread at
launch. This kernel has no IONetworkingFamily, so Settings hangs until 300 s after configd starts unless the plugin's
Info.plist shortens the wait. The iPhone17,1 iOS 27 InterfaceNamer Info.plist carries neither key; the overlay adds both.

The overlay is the plugin's own Info.plist with both timeouts shortened; the kernel mounts it over
/System/Library/SystemConfiguration/InterfaceNamer.bundle (patches/xnu/sheng-ipados27/nx-interface-namer-overlay.patch).
configd reads the plugin's Info.plist through CFBundle; the plugin code is built into configd.

The same addon carries the stock SILManager indicator manifest assets under preboot/Cryptexes/ExclaveOS/System/ExclaveKit/
System/Library/PrivateFrameworks/SILManagerAssets.framework. The kernel's existing native_cryptex_os_view() unions the owner
Data directory /private/var/ngpu/preboot over /private/preboot before launchd starts, so SILManager finds them at its
hard-coded iPhone OS ExclaveOS path; without them SILManagerIndicatorTypeIDFromName() returns -1 for every valid name and
QuartzCore raises CASecureIndicatorLayerInvalidName during SpringBoard startup.

NX729J also stages its owner-rendered CoreGlyphsPriority glyph resources at coreglyphs/. The kernel's
nx-coreglyph-runtime.patch unions that directory over the sealed CoreGlyphsPriority bundle; this is resources only,
with no executable or trust-cache entry.

usage: nx729j-runtime-overlays.py OUT --os-root ROOT
Writes OUT/ifnamer/Info.plist, OUT/preboot/Cryptexes/ExclaveOS/.../SILManagerAssets.framework/*, OUT/coreglyphs/* and
OUT/report.json ({"directories": {addon prefix: directory below OUT}}).
"""
import argparse
import hashlib
import json
import plistlib
from pathlib import Path

PLUGIN = 'System/Library/SystemConfiguration/InterfaceNamer.bundle/Info.plist'
TIMEOUTS = {'WaitStackTimeout': 5.0, 'WaitQuietTimeout': 10.0}
SIL_FRAMEWORK = 'System/Library/PrivateFrameworks/SILManager.framework'
SIL_ASSET_DIR = 'preboot/Cryptexes/ExclaveOS/System/ExclaveKit/System/Library/PrivateFrameworks/SILManagerAssets.framework'
SIL_ASSETS = ('cam_mic.plist', 'cam_mic.bin', 'cam_mic_constraints.plist', 'cursor.plist', 'cursor.bin')
SIL_REQUIRED_INDICATORS = {'Camera', 'Microphone', 'MicrophoneAccessibility'}
CORE_GLYPHS_SOURCE = Path(__file__).resolve().parents[1] / 'package/CoreGlyphsPriority'
CORE_GLYPHS_FILES = 271


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('out', type=Path)
    parser.add_argument('--os-root', required=True, type=Path)
    args = parser.parse_args()
    source = args.os_root / PLUGIN
    raw = source.read_bytes()
    fmt = plistlib.FMT_BINARY if raw.startswith(b'bplist') else plistlib.FMT_XML
    info = plistlib.loads(raw)
    if info.get('CFBundleIdentifier') != 'com.apple.SystemConfiguration.InterfaceNamer':
        raise SystemExit(f'{source}: not the InterfaceNamer plugin ({info.get("CFBundleIdentifier")!r})')
    before = {key: info.get(key) for key in TIMEOUTS}
    info.update(TIMEOUTS)
    target = args.out / 'ifnamer/Info.plist'
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(plistlib.dumps(info, fmt=fmt, sort_keys=False))
    if plistlib.loads(target.read_bytes()) != info:
        raise SystemExit('rewritten Info.plist does not read back')

    framework = args.os_root / SIL_FRAMEWORK
    for name in SIL_ASSETS:
        if not (framework / name).is_file():
            raise SystemExit(f'{framework / name}: missing stock SILManager asset')
    manifest = plistlib.loads((framework / 'cam_mic.plist').read_bytes())
    indicators = {entry.get('name') for entry in manifest.get('indicators', []) if isinstance(entry, dict)}
    if not SIL_REQUIRED_INDICATORS.issubset(indicators):
        raise SystemExit(f'{framework / "cam_mic.plist"}: missing indicator names {sorted(SIL_REQUIRED_INDICATORS - indicators)}')
    if manifest.get('blobmd5') != hashlib.md5((framework / 'cam_mic.bin').read_bytes()).digest():
        raise SystemExit(f'{framework / "cam_mic.bin"}: MD5 does not match cam_mic.plist blobmd5')
    if not plistlib.loads((framework / 'cursor.plist').read_bytes()).get('cursors'):
        raise SystemExit(f'{framework / "cursor.plist"}: no cursor entries')
    asset_dir = args.out / SIL_ASSET_DIR
    asset_dir.mkdir(parents=True, exist_ok=True)
    for name in SIL_ASSETS:
        dest = asset_dir / name
        dest.write_bytes((framework / name).read_bytes())
        if dest.read_bytes() != (framework / name).read_bytes():
            raise SystemExit(f'{dest}: copy verification failed')
        addon_name = f'preboot/{dest.relative_to(args.out / "preboot").as_posix()}\0'
        if len(addon_name.encode()) > 160:
            raise SystemExit(f'{addon_name.rstrip(chr(0))}: exceeds owner addon name limit')

    glyphs = sorted(path for path in CORE_GLYPHS_SOURCE.rglob('*') if path.is_file() or path.is_symlink())
    if any(path.is_symlink() for path in glyphs) or len(glyphs) != CORE_GLYPHS_FILES:
        raise SystemExit(f'{CORE_GLYPHS_SOURCE}: expected {CORE_GLYPHS_FILES} regular glyph files, found {len(glyphs)}')
    for source_glyph in glyphs:
        relative = source_glyph.relative_to(CORE_GLYPHS_SOURCE)
        if not relative.parts or any(part in ('', '.', '..') for part in relative.parts):
            raise SystemExit(f'{source_glyph}: invalid glyph resource path')
        addon_name = f'coreglyphs/{relative.as_posix()}\0'
        if len(addon_name.encode()) > 160:
            raise SystemExit(f'{addon_name.rstrip(chr(0))}: exceeds owner addon name limit')
        dest = args.out / 'coreglyphs' / relative
        dest.parent.mkdir(parents=True, exist_ok=True)
        data = source_glyph.read_bytes()
        dest.write_bytes(data)
        if dest.read_bytes() != data:
            raise SystemExit(f'{dest}: glyph copy verification failed')
    for required in ('Assets.car', 'emoji.face.grinning@3x.png'):
        if not (args.out / 'coreglyphs' / required).is_file():
            raise SystemExit(f'{CORE_GLYPHS_SOURCE}: missing required glyph resource {required}')

    (args.out / 'report.json').write_text(json.dumps({'directories': {
        'ifnamer': 'ifnamer', 'preboot': 'preboot', 'coreglyphs': 'coreglyphs'}}, indent=1) + '\n')
    print(f'InterfaceNamer timeouts {before} -> {TIMEOUTS} ({"binary" if fmt == plistlib.FMT_BINARY else "XML"} plist)')
    print(f'SILManager manifest assets staged under {SIL_ASSET_DIR} ({len(SIL_ASSETS)} stock framework files)')
    print(f'CoreGlyphsPriority resources staged at coreglyphs/ ({len(glyphs)} files)')


if __name__ == '__main__':
    main()
