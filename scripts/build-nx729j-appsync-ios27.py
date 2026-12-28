#!/usr/bin/env python3
"""Build the NX729J-updated UniXNUAppSync.dylib for iPhone17,1 iOS 27.0.1 (24A446).

Reuses the upstream UniXNU/scripts/appsync sources (AppSync.m, Signing.m, BacklightMode.m)
and adds the NX729J SpringBoard ControlCenter intent guard source. The output is signed
with the same identifier/layout as the upstream builds so it can replace only
appsync/lib/UniXNUAppSync.dylib in an already-staged runtime; all other AppSync files stay
byte-identical. Never touches the phone.
"""
from __future__ import annotations
import argparse
import hashlib
import json
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
UPSTREAM = ROOT / 'work/UniXNU/scripts/appsync'
GUARD = ROOT / 'work/device-current/package/Nx729jControlCenterGuard.m'
DYLIB = '/usr/lib/UniXNUAppSync.dylib'
TARGET = 'arm64e-apple-ios27.0'


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', type=Path, required=True)
    args = ap.parse_args()
    out = args.out.resolve()
    if out.exists():
        raise SystemExit(f'refusing to overwrite existing output {out}')
    sources = [UPSTREAM / 'AppSync.m', UPSTREAM / 'Signing.m', UPSTREAM / 'BacklightMode.m', GUARD]
    for path in sources:
        if not path.is_file():
            raise SystemExit(f'missing source {path}')
    sdk = subprocess.run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], check=True,
                         capture_output=True, text=True).stdout.strip()
    out.mkdir(parents=True)
    lib = out / 'lib'
    lib.mkdir()
    target = lib / 'UniXNUAppSync.dylib'
    cmd = ['xcrun', 'clang', '-target', TARGET, '-isysroot', sdk, '-fobjc-arc', '-O2',
           '-Wall', '-Wextra', '-Werror', '-framework', 'Foundation',
           *[str(s) for s in sources], '-dynamiclib', '-install_name', DYLIB,
           '-Wl,-no_warn_inits', '-Wl,-reexport_framework,Foundation',
           '-Wl,-compatibility_version,3000', '-Wl,-current_version,5027.0.69',
           '-o', str(target)]
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode or 'warning:' in result.stdout + result.stderr:
        raise SystemExit((result.stdout + result.stderr)[-8000:])
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', '4096',
                    '--digest-algorithm', 'sha256', '--identifier', 'org.unixnu.appsync', str(target)], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(target)], check=True)
    detail = subprocess.run(['codesign', '-d', '--verbose=4', str(target)], check=True,
                            capture_output=True, text=True)
    text = detail.stdout + detail.stderr
    ident = re.search(r'^Identifier=(.+)$', text, re.M)
    cdhash = re.search(r'^CDHash=([0-9a-f]{40})$', text, re.M)
    if not ident or ident.group(1) != 'org.unixnu.appsync' or not cdhash:
        raise SystemExit('unexpected signature:\n' + text)
    report = {
        'schema': 'nx729j-ios27-appsync-guard-v1',
        'sources': {str(p.relative_to(ROOT)): sha(p) for p in sources},
        'file': 'lib/UniXNUAppSync.dylib',
        'sha256': sha(target),
        'cdhash': cdhash.group(1),
        'identifier': ident.group(1),
        'target': TARGET,
        'os_build': '24A446',
    }
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
