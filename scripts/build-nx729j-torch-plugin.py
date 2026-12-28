#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copyright (c) 2026, UniXNU contributors. All rights reserved.
"""Build the NX729J iOS flashlight plug-in (ios/TorchPlugin.m) for iPadOS 27.0.1 (24A446) arm64e.

Adapted from UniXNU-Pagani-Drivers/drivers/PaganiTorch/scripts/build-pagani-torch-plugin.py. Writes
DIR/H6ISP.mediacapture and DIR/trust.json (its CDHash for the owner trust cache).

  build-nx729j-torch-plugin.py [--out DIR] [--source DIR]

Checks: an arm64e MH_DYLIB for iOS 27.0 with the install name of the path CMCapture opens; H6ISPCaptureDeviceCreate NOT exported
(with it the vendor would believe in a capture device; TorchIos.h); the constructor present; the names of TorchPlugin.h equal to
TorchIos.h's; a verified ad hoc signature with the selected page size and the identifier org.unixnu.pagani.torch."""
import argparse
import hashlib
import json
import re
import struct
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'package/PaganiTorch'
DEFAULT_OUT = Path('out/nx729j-torch/plugin')
IDENTIFIER = 'org.unixnu.pagani.torch'
NAME = 'H6ISP.mediacapture'
INSTALL_NAME = '/System/Library/MediaCapture/' + NAME
TARGET = 'arm64e-apple-ios27.0'
PAIRS = (('PGT_PLUGIN_SERVICE', 'PGT_IOS_SERVICE'), ('PGT_PLUGIN_PROCESS', 'PGT_IOS_PROCESS'),
         ('PGT_PLUGIN_PROCESS_IOS27', 'PGT_IOS_PROCESS_IOS27'),
         ('PGT_PLUGIN_SELECTOR', 'PGT_IOS_SELECTOR_SET'))


def fail(message):
    raise SystemExit('build-nx729j-torch-plugin: ' + message)


def define(text, name):
    found = re.search(r'#define\s+' + name + r'\s+(\S+)', text)
    if not found:
        fail(f'{name} is not defined')
    return found.group(1)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--out', type=Path, default=DEFAULT_OUT)
    parser.add_argument('--source', type=Path, default=SOURCE)
    parser.add_argument('--pagesize', type=int, choices=(4096, 16384), default=4096)
    args = parser.parse_args()
    source = args.source.resolve()
    plugin_m, plugin_h, ios_h = (source / 'ios/TorchPlugin.m'), (source / 'ios/TorchPlugin.h'), (source / 'TorchIos.h')
    for path in (plugin_m, plugin_h, ios_h):
        if not path.is_file():
            fail(f'missing {path}')
    for ours, theirs in PAIRS:
        if define(plugin_h.read_text(), ours) != define(ios_h.read_text(), theirs):
            fail(f'{ours} differs from TorchIos.h {theirs}')
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    sdk = subprocess.run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], check=True, capture_output=True, text=True).stdout.strip()
    target = out / NAME
    target.unlink(missing_ok=True)
    result = subprocess.run(['xcrun', 'clang', '-target', TARGET, '-isysroot', sdk, '-I', str(source / 'ios'), '-O2', '-g0',
                             '-Wall', '-Wextra', '-Werror', '-fno-objc-arc', '-fvisibility=hidden', '-dynamiclib',
                             '-Wl,-no_warn_inits', '-install_name', INSTALL_NAME, '-framework', 'Foundation',
                             '-framework', 'CoreFoundation', '-framework', 'IOKit', '-lobjc', str(plugin_m), '-o', str(target)],
                            capture_output=True, text=True)
    output = (result.stdout + result.stderr).strip()
    if result.returncode or 'warning:' in output:
        fail(output[-6000:])
    data = target.read_bytes()
    magic, cpu, subtype, kind = struct.unpack_from('<4I', data)
    if (magic, cpu, subtype & 0xffffff, kind) != (0xfeedfacf, 0x100000c, 2, 6):
        fail(f'not an arm64e MH_DYLIB (magic={magic:#x} cpu={cpu:#x} subtype={subtype:#x} kind={kind})')
    try:
        target.chmod(0o755)
    except OSError:
        pass
    exported = subprocess.run(['xcrun', 'nm', '-gU', str(target)], capture_output=True, text=True).stdout
    if 'CaptureDeviceCreate' in exported:
        fail('the plug-in must not export a CaptureDeviceCreate function')
    symbols = subprocess.run(['xcrun', 'nm', '-a', str(target)], capture_output=True, text=True).stdout
    if '_pgt_plugin_load' not in symbols:
        fail('the plug-in constructor is not present')
    load = subprocess.run(['xcrun', 'otool', '-l', str(target)], check=True, capture_output=True, text=True).stdout
    if INSTALL_NAME not in load or 'minos 27.0' not in load or 'platform 2' not in load:
        fail('wrong install name, platform or minimum OS')
    if 'sectname __init_offsets' not in load:
        fail('the arm64e initializer offsets section is not present')
    linked = subprocess.run(['xcrun', 'otool', '-L', str(target)], check=True, capture_output=True, text=True).stdout
    outside = [line.split()[0] for line in linked.splitlines()[1:] if not line.split()[0].startswith(('/System/', '/usr/lib/'))]
    if outside:
        fail('links outside the system: ' + ', '.join(outside))
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', str(args.pagesize), '--identifier', IDENTIFIER, str(target)],
                   check=True, capture_output=True)
    subprocess.run(['codesign', '--verify', '--strict', str(target)], check=True)
    detail = subprocess.run(['codesign', '--display', '--verbose=4', str(target)], capture_output=True, text=True, check=True).stderr
    cdhash = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    page = re.search(r'^Page size=(\d+)$', detail, re.M)
    ident = re.search(r'^Identifier=(.+)$', detail, re.M)
    if not cdhash or not page or int(page.group(1)) != args.pagesize or not ident or ident.group(1) != IDENTIFIER:
        fail('the signature is not the one asked for:\n' + detail)
    (out / 'trust.json').write_text(json.dumps({
        'cdhash': cdhash.group(1), 'identifier': IDENTIFIER, 'page_size': args.pagesize, 'install_name': INSTALL_NAME,
        'target': TARGET, 'os_build': '24A446',
        'executable_sha256': hashlib.sha256(target.read_bytes()).hexdigest(),
        'source_sha256': {str(p.relative_to(source)): hashlib.sha256(p.read_bytes()).hexdigest()
                          for p in (plugin_m, plugin_h, ios_h)}}, indent=2) + '\n')
    print(f'PASS: {target} CDHash {cdhash.group(1)} (arm64e MH_DYLIB, iOS 27.0, {len(data)} bytes, nothing exported for the vendor)')


if __name__ == '__main__':
    main()
