#!/usr/bin/env python3
"""Rebuild the signed 24A446 root hash tables from unchanged raw DMG disks on macOS."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import struct
import subprocess


def raw_disk(dmg):
    result = subprocess.run(['hdiutil', 'attach', '-nomount', '-readonly', '-noverify',
                             '-noautofsck', str(dmg)], capture_output=True, text=True, check=True)
    for line in result.stdout.splitlines():
        match = re.match(r'(/dev/disk\d+)\s', line)
        if match:
            return match.group(1)
    raise RuntimeError(f'No whole disk for {dmg}')


def make(name, dmg, policy, output):
    header = (policy / 'manifest.header.bin').read_bytes()
    verification = json.loads((policy / 'verification.json').read_text())
    anchor = (policy / 'trusted-key.bin').read_bytes()
    if len(header) != 544 or header[:8] != b'VROOT01\0' or hashlib.sha256(anchor).digest() != header[120:152]:
        raise RuntimeError(f'{name}: signed header or anchor invalid')
    image_bytes, blocks = struct.unpack_from('<QQ', header, 24)
    if blocks != (image_bytes + 4095) // 4096 or header[56:88].hex() != verification['image_sha256']:
        raise RuntimeError(f'{name}: header geometry or image pin changed')
    info = plistlib.loads(subprocess.run(['hdiutil', 'imageinfo', '-plist', str(dmg)],
                                         capture_output=True, check=True).stdout)
    if info['Size Information']['Total Bytes'] != image_bytes:
        raise RuntimeError(f'{name}: raw DMG size differs from signed header')
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = output.with_suffix('.building')
    device = raw_disk(dmg)
    image_hash, table_hash = hashlib.sha256(), hashlib.sha256()
    try:
        with open(device.replace('/dev/disk', '/dev/rdisk'), 'rb', buffering=0) as raw, temporary.open('wb') as target:
            target.write(header)
            remaining = image_bytes
            while remaining:
                count = min(4096, remaining)
                data = raw.read(count)
                if len(data) != count:
                    raise RuntimeError(f'{name}: short raw-disk read')
                digest = hashlib.sha256(data).digest()
                image_hash.update(data)
                table_hash.update(digest)
                target.write(digest)
                remaining -= count
        if image_hash.digest() != header[56:88] or table_hash.digest() != header[88:120]:
            raise RuntimeError(f'{name}: image or block table differs from signed policy')
        os.replace(temporary, output)
        print(f'{name}: verified {blocks} blocks; {output}', flush=True)
    finally:
        subprocess.run(['hdiutil', 'detach', device], capture_output=True)
        temporary.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--os-dmg', type=Path, required=True)
    parser.add_argument('--systemos-dmg', type=Path, required=True)
    parser.add_argument('--policy-dir', type=Path, required=True)
    parser.add_argument('--output-dir', type=Path, required=True)
    args = parser.parse_args()
    for name, dmg in (('OS', args.os_dmg), ('SystemOS', args.systemos_dmg)):
        make(name, dmg, args.policy_dir / name, args.output_dir / name / 'manifest.bin')


if __name__ == '__main__':
    main()
