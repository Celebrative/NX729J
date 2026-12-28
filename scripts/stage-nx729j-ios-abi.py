#!/usr/bin/env python3
"""Stage the iPhone17,1 iOS 27.0.1 (24A446) accelerator ABI before build-adreno740-accelerator.py.

build-adreno740-accelerator.py reads build/gpu-analysis/ioaccelerator-base-abi-24A446.json and otherwise seeds it from
UniXNU's scripts/data record, which holds iPad17,3 addresses. The iPhone17 fileset (same decompressed kernelcache on
iPhone17,1 and iPhone17,2) uses the reviewed d94ap record ported by UniXNU-ishtar. The selection follows the profile's
root OS volume UUID; iPadOS builds leave the shipped record unchanged.
"""
import json
import os
import shutil
import sys
from pathlib import Path

ROOT = Path.cwd()
IOS_ROOT_UUID = 'C3A4D926-411E-4365-9855-1B66A5CE0263'
KERNELCACHE = 'fa07057bf34f33af1ec26681ad0c87c13e5aaa548a300740eddb0e92876e5f95'
root_os = os.environ.get('UNIXNU_ROOT_OS_UUID', '').upper()
if root_os != IOS_ROOT_UUID:
    print(f'stage-nx729j-ios-abi: root OS {root_os or "(unset)"} is not the iPhone17,1 24A446 profile; keeping shipped ABI')
    sys.exit(0)
scripts = Path(__file__).resolve().parent
for name in ('legacy-display-24A446-d94ap.json', 'hid-device-24A446-d94ap.json',
             'ioaccelerator-base-abi-24A446-d94ap.json'):
    record = json.loads((scripts / name).read_text())
    if record.get('kernelcache_sha256') != KERNELCACHE:
        sys.exit(f'{name} names kernelcache {record.get("kernelcache_sha256")}, not {KERNELCACHE}')
source = scripts / 'ioaccelerator-base-abi-24A446-d94ap.json'
target = ROOT / 'build/gpu-analysis/ioaccelerator-base-abi-24A446.json'
target.parent.mkdir(parents=True, exist_ok=True)
shutil.copyfile(source, target)
print(f'stage-nx729j-ios-abi: staged {source.name} as {target.relative_to(ROOT)}')
