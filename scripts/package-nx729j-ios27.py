#!/usr/bin/env python3
"""Package the host-built NX729J iOS 27.0.1 (iPhone17,1 24A446) payload and embedded boot image.

Never touches the phone or any partition. Uses the iOS kernel, staged iOS runtime, preserved iOS Data seed,
local iPhone17,1 IPSW and generated hardware DTB; reuses the existing private platform seed from the preserved
iPadOS payload when UNIXNU_UNIQUE_CHIP_ID is not supplied.
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
DEVICE = Path(__file__).resolve().parents[1]
CORE = ROOT / 'work/UniXNU-core-sheng-baseline'
IOS = CORE / 'out/nx729j/ios-27.0.1-24A446-iphone16pro/nx729j_ios27'
OLD_PAYLOAD = ROOT / 'work/UniXNU-sheng-reference/out/nx729j/ipados-27.0.1-24A446/nx729j_ipados27/payload/payload.img'
PROFILE = 'ios-27.0.1-24A446-iphone16pro'
FD_SHA256 = '85babf3842a881f9e88012e0bc79837446b1b9a8a36a5b70e34875efdf90b77e'


def run(args, env=None):
    subprocess.run([str(x) for x in args], cwd=ROOT, env=env, check=True)


def private_seed():
    value = os.environ.get('UNIXNU_UNIQUE_CHIP_ID')
    if value:
        return value
    if not OLD_PAYLOAD.is_file():
        raise SystemExit('set UNIXNU_UNIQUE_CHIP_ID; preserved payload with the platform seed is missing')
    with tempfile.TemporaryDirectory() as td:
        adt = Path(td) / 'old.adt'
        subprocess.run(['/opt/local/bin/mcopy', '-i', str(OLD_PAYLOAD),
                        '::/EFI/UniXNU/Payloads/kernel.macho.adt', str(adt)], check=True, capture_output=True)
        raw = adt.read_bytes()
        at = raw.index(b'unique-chip-id\0')
        if struct.unpack_from('<I', raw, at + 32)[0] != 8:
            raise SystemExit('unexpected platform seed property width in preserved payload')
        return f'{struct.unpack_from("<Q", raw, at + 36)[0]:x}'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, default=ROOT / 'out/nx729j-ios27-package')
    parser.add_argument('--revision', type=int, default=1)
    parser.add_argument('--package-only', action='store_true', help='only build the payload, not the boot image')
    parser.add_argument('--runtime-staged', type=Path, default=IOS / 'runtime-staged',
                        help='staged runtime directory with gpuaddon.bin and owner-trust.bundle')
    args = parser.parse_args()
    kernel = IOS / 'kernel/kernel.macho'
    staged = args.runtime_staged if args.runtime_staged.is_absolute() else (ROOT / args.runtime_staged)
    staged = staged.resolve()
    seed = ROOT / 'work/ios27-source/data/data.dbr'
    ipsw = ROOT / 'work/ios27-source/iPhone17,1_27.0.1_24A446_Restore.ipsw'
    # Embedded boot-image handoff uses the generated NX729J firmware DTB, not payload's small hardware.dtb.
    dtb = IOS / 'tree/build/nx729j/nx729j.dtb'
    dtb_tool = IOS / 'tree/scripts/build-nx729j-dtb.py'
    for path in (kernel, staged / 'gpuaddon.bin', staged / 'owner-trust.bundle', seed, ipsw, CORE / 'unixnu'):
        if not path.exists():
            raise SystemExit(f'missing iOS packaging input: {path}')
    if not dtb.is_file():
        if not dtb_tool.is_file():
            raise SystemExit(f'missing NX729J DTB and builder: {dtb}')
        env = dict(os.environ, UNIXNU_UEFI=str(ROOT / 'work/uefi-sheng'))
        run([sys.executable, dtb_tool], env=env)
    env = dict(os.environ, PATH=str(ROOT / 'work/lld-build/bin') + ':/opt/local/libexec/llvm-23/bin:/opt/local/bin:'
               + os.environ.get('PATH', ''), UNIXNU_LLVM_BIN='/opt/local/libexec/llvm-23/bin',
               UNIXNU_UNIQUE_CHIP_ID=private_seed())
    run([sys.executable, CORE / 'unixnu', 'build', 'payload', '-D', DEVICE, '--os', PROFILE,
         '--uefi', ROOT / 'work/uefi-sheng', '--kernel', kernel, '--data-ramdisk', seed,
         '--gpu-addon', staged / 'gpuaddon.bin', '--owner-trust-cache', staged / 'owner-trust.bundle',
         '--ipsw', ipsw], env=env)
    payload = IOS / 'payload/payload.json'
    if not payload.is_file():
        raise SystemExit('payload build produced no payload.json')
    if args.package_only:
        print(f'payload ready: {IOS / "payload/payload.img"}')
        return
    output = args.output if args.output.is_absolute() else ROOT / args.output
    run([sys.executable, DEVICE / 'scripts/build-nx729j-embedded-entry.py', '--core', CORE,
         '--uefi', ROOT / 'work/uefi-sheng', '--entry', IOS / 'payload',
         '--payload', IOS / 'payload/payload.img', '--manifest', payload,
         '--dtb', dtb, '--output', output, '--revision', args.revision,
         '--image-prefix', 'nx729j-ios27-entry', '--os', PROFILE, '--fd-sha256', FD_SHA256], env=env)
    report = json.loads((output / 'manifest.json').read_text())
    print(json.dumps({'image': str(output / f'nx729j-ios27-entry-{args.revision:02d}.img'),
                      'image_sha256': report['image_sha256'], 'phone_tested': False}, indent=2))


if __name__ == '__main__':
    main()
