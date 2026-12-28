#!/usr/bin/env python3
"""Build the sheng audio server plug-in (hal/ShengAudioPlugIn.c) as an iOS driver bundle, signed ad hoc.

  build-sheng-audio-hal.py OUTDIR [TARGET] [--actuator-only]

TARGET is the clang target of the audio server (default arm64-apple-ios17.0; iPadOS 27's audio server is arm64e-apple-ios27.0).
--actuator-only (or SHENG_AUDIO_HAL_ACTUATOR_ONLY=1) compiles the NativeIOA2 transition profile: until the kernel service
maps its control page, the plug-in advertises no Speaker device, and afterwards it follows ShengAudioOptionActuatorOnly,
so NativeIOA2Audio owns playback through stock audiomxd while this plug-in keeps only the Actuator haptics device.

Writes OUTDIR/ShengAudio.driver and OUTDIR/trust.json (the executable's CDHash, for the owner trust cache). The iOS SDK has no
audio server plug-in headers; the macOS SDK's CoreAudio headers declare the same interface and are used for the build only."""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package' if (ROOT / 'package').is_dir() else ROOT / 'kits/sheng'
actuator_only = '--actuator-only' in sys.argv[1:] or os.environ.get('SHENG_AUDIO_HAL_ACTUATOR_ONLY') == '1'
pagesize = os.environ.get('UNIXNU_PAGE_SIZE', '4096')
if pagesize not in ('4096', '16384'):
    sys.exit('UNIXNU_PAGE_SIZE must be 4096 or 16384')
positional = [arg for arg in sys.argv[1:] if arg != '--actuator-only']
if len(positional) not in (1, 2):
    sys.exit(__doc__)
out = Path(positional[0]).resolve()
target = positional[1] if len(positional) == 2 else 'arm64e-apple-ios27.0'
ios = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
mac = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
bundle = out / 'ShengAudio.driver'
shutil.rmtree(bundle, ignore_errors=True)
bundle.mkdir(parents=True)
with tempfile.TemporaryDirectory() as tmp:
    headers = Path(tmp) / 'CoreAudio'
    headers.mkdir()
    for name in ('AudioServerPlugIn.h', 'AudioHardwareBase.h', 'AudioHardware.h', 'AudioHardwareDeprecated.h'):
        (headers / name).symlink_to(Path(mac) / 'System/Library/Frameworks/CoreAudio.framework/Headers' / name)
    executable = bundle / 'ShengAudio'
    profile = ['-DSHENG_AUDIO_ACTUATOR_ONLY_DEFAULT=1'] if actuator_only else []
    subprocess.run(['xcrun', 'clang', '-target', target, '-isysroot', ios, '-I', tmp, '-I', str(PACKAGE), *profile, '-O2', '-g0',
                    '-Wall', '-Wextra', '-Werror', '-bundle', '-fvisibility=hidden', '-framework', 'CoreFoundation', '-framework', 'IOKit',
                    str(ROOT / 'hal/ShengAudioPlugIn.c'), '-o', str(executable)], check=True)
shutil.copy(ROOT / 'hal/Info.plist', bundle / 'Info.plist')
subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', pagesize, '--identifier', 'org.unixnu.sheng.audio', str(bundle)], check=True)
subprocess.run(['codesign', '--verify', '--strict', str(bundle)], check=True)
detail = subprocess.run(['codesign', '--display', '--verbose=4', str(bundle)], capture_output=True, text=True, check=True).stderr
cdhash = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M).group(1)
if not re.search(r'^Page size=' + pagesize + r'$', detail, re.M):
    sys.exit('audio HAL signature has an unexpected page size')
(out / 'trust.json').write_text(json.dumps({'cdhash': cdhash, 'actuator_only_default': actuator_only,
                                         'page_size': int(pagesize)}, indent=2) + '\n')
print(f'{bundle} CDHash {cdhash}' + (' [actuator-only transition profile]' if actuator_only else ''))
