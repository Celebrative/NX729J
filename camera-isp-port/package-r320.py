#!/usr/bin/env python3
"""Package r320: restore the NX729J camera ADT nodes so SpringBoard shows Camera.app.

r319 mistakenly packaged the base ADT without the stock D93 camera properties
while still carrying the r149 provider and camera kernel. The transform is the
same one from work/nx729j-r53/device/camera-isp-port/camera-adt.py.
"""
from __future__ import annotations

import datetime
import hashlib
import json
import os
import shutil
import struct
import subprocess as sp
import sys
import tomllib
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parent
CORE = DEVICE.parent / 'core'
ROOT = HERE.parents[3]
OUT = ROOT / 'out'
PROFILE = 'ios-27.0.1-24A446-iphone16pro'
REVISION = '320'
TAG = 'r' + REVISION
SOURCE_WORK = OUT / 'nx729j-ios27-r319-camera'
SOURCE_PACKAGE = OUT / 'nx729j-ios27-package-r319'
WORK = OUT / f'nx729j-ios27-{TAG}-camera'
PACKAGE = OUT / f'nx729j-ios27-package-{TAG}'
BUILD_OUT = OUT / f'nx729j-ios27-{TAG}-build'
TREE = OUT / 'nx729j-ios27-r300-build/unixnu/nx729j' / PROFILE / 'nx729j_ios27_16k/tree'
UEFI = OUT / 'nx729j-ios27-r65-build/uefi-sheng'
STOCK_DTB = ROOT / 'work/ios27-source/extracted/DeviceTree.d93ap.dtb'
FD_SHA256 = '41e18e559cae8a13abed74494570fc56af5d3b6e1b3c4c6fc8fb1d5cd7170eb9'
EFI = '::/EFI/UniXNU/'
PROVIDER = OUT / 'nx729j-gn5-host/r149-provider/H6ISP.mediacapture'
SOURCE_PROVIDER_CD = '6e87559c02604936aaf52e700fc46d44d5cc74ed'
SOURCE_PROVIDER_SHA = '74d835852204a7ffebe77a2801d3daf5a764ad7b8c83109c01ec99e5340950ac'

sys.path.insert(0, str(CORE / 'scripts'))
from unixnu.devicetree import platform_node


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha(path: Path) -> str:
    return digest(Path(path).read_bytes())


def run(args, **kwargs):
    return sp.run([str(a) for a in args], check=True, **kwargs)


def parse(blob: bytes):
    nodes = {}

    def walk(at: int, parent: str) -> int:
        start = at
        props, count = struct.unpack_from('<II', blob, at)
        at += 8
        values = {}
        for _ in range(props):
            key, n = struct.unpack_from('<32sI', blob, at)
            at += 36
            n &= 0xffffff
            values[key.rstrip(b'\0').decode()] = blob[at:at + n]
            at += (n + 3) & ~3
        name = values['name'].rstrip(b'\0').decode()
        path = parent + '/' + name if start else ''
        assert path not in nodes
        for _ in range(count):
            at = walk(at, path)
        nodes[path] = (start, at, count, values)
        return at

    assert walk(0, '') == len(blob)
    return nodes


def camera_tree(blob: bytes) -> bytes:
    stock = parse(STOCK_DTB.read_bytes())
    old = parse(blob)
    extra = {'/arm-io/isp': ['camera-rear'], '/product/camera': ['camera-ui-version', 'flash']}
    edits = []
    for path, keys in extra.items():
        parent, name = path.rsplit('/', 1)
        if path in old:
            assert all(old[path][3].get(k) == stock[path][3][k] for k in keys), path
            continue
        offset, end, count, _ = old[parent]
        props = {key: struct.unpack('<I', stock[path][3][key])[0] for key in keys}
        edits.append((offset, end, count, platform_node(name, {'u32': props})))
    result = bytearray(blob)
    for offset, end, count, node in sorted(edits, reverse=True):
        struct.pack_into('<I', result, offset + 4, count + 1)
        result[end:end] = node
    new = parse(result)
    assert new.keys() == old.keys() | set(extra)
    assert all(new[p][3] == old[p][3] for p in old)
    for path, keys in extra.items():
        assert all(new[path][3][k] == stock[path][3][k] for k in keys)
    return bytes(result)


def read_payload(fat: Path, name: str) -> bytes:
    return sp.check_output(['mtype', '-i', str(fat), EFI + name])


def write_payload(fat: Path, name: str, data: bytes) -> None:
    local = WORK / ('tmp-' + Path(name).name)
    local.write_bytes(data)
    run(['mcopy', '-o', '-i', fat, local, EFI + name])
    assert read_payload(fat, name) == data, name
    local.unlink()


def segments(path: Path):
    data = path.read_bytes()
    assert struct.unpack_from('<II', data, 0) == (0xfeedfacf, 0x100000c)
    count = struct.unpack_from('<I', data, 16)[0]
    at, out = 32, {}
    for _ in range(count):
        cmd, size = struct.unpack_from('<II', data, at)
        if cmd == 0x19:
            name = data[at + 8:at + 24].rstrip(b'\0').decode(errors='replace')
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from('<QQQQ', data, at + 24)
            out[name] = {'vmaddr': hex(vmaddr), 'vmsize': vmsize,
                         'fileoff': fileoff, 'filesize': filesize}
        at += size
    return out


def main() -> int:
    for label, path in (('source payload', SOURCE_WORK / 'payload.img'),
                        ('source payload manifest', SOURCE_WORK / 'payload.json'),
                        ('source package', SOURCE_PACKAGE / 'manifest.json'),
                        ('stock D93 DTB', STOCK_DTB),
                        ('r149 provider', PROVIDER),
                        ('board dtb', TREE / 'build/nx729j/nx729j.dtb')):
        if not Path(path).is_file():
            raise SystemExit(f'missing {label}: {path}')
    for label, path in (('r320 work directory', WORK), ('r320 package', PACKAGE),
                        ('r320 build directory', BUILD_OUT)):
        if Path(path).exists():
            raise SystemExit(f'{label} already exists: {path}')

    os.environ.update(
        UNIXNU_PAGE_SIZE='16384', UNIXNU_UEFI=str(UEFI), UNIXNU_XNU_ARCH='arm64e',
        UNIXNU_IOS_VERSION='27.0', UNIXNU_LLVM_BIN='/opt/local/libexec/llvm-23/bin',
        PATH=f'{ROOT}/work/lld-build/bin:/opt/local/libexec/llvm-23/bin:' + os.environ.get('PATH', ''),
    )
    WORK.mkdir(parents=True, mode=0o700)
    try:
        run(['cp', '-c', SOURCE_WORK / 'payload.img', WORK / 'payload.img'])
    except sp.CalledProcessError:
        shutil.copyfile(SOURCE_WORK / 'payload.img', WORK / 'payload.img')
    shutil.copy2(SOURCE_WORK / 'payload.json', WORK / 'payload.json')
    fat = WORK / 'payload.img'
    meta = json.loads((WORK / 'payload.json').read_text())

    source_manifest = json.loads((SOURCE_PACKAGE / 'manifest.json').read_text())
    assert source_manifest['payload_sha256'] == sha(SOURCE_WORK / 'payload.img')
    assert source_manifest['image_sha256'] == sha(SOURCE_PACKAGE / 'nx729j-ios27-entry-319.img')
    assert meta['kernel_sha256'] == '199422e53812f70951c19a77f19d363a1a9a63ac1a2a8bd686b9534e19498c97'
    assert meta['payload_kernel_sha256'] == '53b4791d84ff39679e03cf866364c4b31e9a55091773915fc5f6d155342c63ee'
    assert meta['data_ramdisk_sha256'] == '6817da93431a0945a7104122206ed4bdf03764b47d849aea4da7ea311691ff32'
    assert meta['adt_sha256'] == digest(read_payload(fat, 'Payloads/kernel.macho.adt'))
    assert meta['payload_sha256'] == sha(fat)
    assert meta['trust_cache_sha256'] == digest(read_payload(fat, 'Payloads/kernel.macho.trustcache'))
    assert meta['gpu_addon_sha256'] == digest(read_payload(fat, 'Payloads/kernel.macho.gpuaddon'))
    assert 'build-tag=r319' in meta['kernel_args'].split()

    # Restore the stock D93 camera ADT properties used by MobileGestalt
    # (camera-rear, camera-ui-version, flash) that keep Camera.app visible.
    adt = read_payload(fat, 'Payloads/kernel.macho.adt')
    fixed_adt = camera_tree(adt)
    assert fixed_adt != adt
    write_payload(fat, 'Payloads/kernel.macho.adt', fixed_adt)
    nodes = parse(fixed_adt)
    stock = parse(STOCK_DTB.read_bytes())
    for path, keys in {'/arm-io/isp': ['camera-rear'],
                       '/product/camera': ['camera-ui-version', 'flash']}.items():
        for key in keys:
            assert nodes[path][3][key] == stock[path][3][key]
    meta['adt_sha256'] = digest(fixed_adt)

    # Advance the image tag without changing code, args beyond build-tag, Data
    # seed, provider, trust cache, or other protected inputs.
    new_args = meta['kernel_args'].replace('build-tag=r319', 'build-tag=r320')
    assert new_args != meta['kernel_args'] and len(new_args) < 1000
    cfg = read_payload(fat, 'unixnu.toml')
    assert cfg.count(b'r319') == 3
    new_cfg = cfg.replace(b'r319', b'r320')
    parsed_cfg = tomllib.loads(new_cfg.decode())
    assert parsed_cfg['boot']['default'] == parsed_cfg['entry'][0]['id'] == 'xnu'
    assert parsed_cfg['entry'][0]['args'] == new_args
    assert parsed_cfg['entry'][0]['title'].endswith(' r320')
    write_payload(fat, 'unixnu.toml', new_cfg)
    (WORK / 'unixnu.toml').write_bytes(new_cfg)
    meta['kernel_args'] = new_args
    meta['payload_sha256'] = sha(fat)
    meta['payload_bytes'] = fat.stat().st_size
    meta['hardware_tested'] = False
    manifest = WORK / 'payload.json'
    manifest.write_text(json.dumps(meta, indent=2) + '\n')

    # Verify immutable payload inputs remain byte-identical.
    assert digest(read_payload(fat, 'Payloads/kernel.macho.adt')) == meta['adt_sha256']
    assert read_payload(fat, 'Payloads/kernel.macho') == (SOURCE_WORK / 'stage/kernel.macho').read_bytes()
    assert digest(read_payload(fat, 'Payloads/scratch-data.img')) == meta['data_ramdisk_sha256']
    assert digest(read_payload(fat, 'Payloads/kernel.macho.trustcache')) == meta['trust_cache_sha256']
    assert digest(read_payload(fat, 'Payloads/kernel.macho.gpuaddon')) == meta['gpu_addon_sha256']
    image_bytes = read_payload(fat, 'Payloads/kernel.macho')
    for marker in (b'[gn5] register request mediacapture=', b'[gn5] Nx729jGn5Camera published',
                   b'AppleSmartBattery', b'sheng_battmgr_max_capacity_percent',
                   b'ana_rx=%x clsh3=%x pa_ctl1=%x', b'vmm-hide=cameracaptured,Camera',
                   b'log-power=1'):
        assert marker in image_bytes, marker

    run([sys.executable, DEVICE / 'scripts/build-nx729j-embedded-entry.py',
         '--core', CORE, '--uefi', UEFI, '--entry', WORK, '--payload', fat,
         '--manifest', manifest, '--dtb', TREE / 'build/nx729j/nx729j.dtb',
         '--output', PACKAGE, '--revision', REVISION,
         '--image-prefix', 'nx729j-ios27-entry', '--os', PROFILE,
         '--fd-sha256', FD_SHA256], cwd=ROOT)
    result = json.loads((PACKAGE / 'manifest.json').read_text())
    image = PACKAGE / f'nx729j-ios27-entry-{REVISION}.img'
    assert digest(image.read_bytes()) == result['image_sha256']
    assert image.stat().st_size <= 96 * 1024 * 1024, image.stat().st_size
    assert result['payload_sha256'] == meta['payload_sha256']
    assert result['kernel_sha256'] == meta['kernel_sha256']
    assert result['fd_sha256'] == FD_SHA256
    assert digest(PROVIDER.read_bytes()) == SOURCE_PROVIDER_SHA
    check = dict(meta, image=str(image), image_sha256=result['image_sha256'],
                 image_bytes=image.stat().st_size,
                 camera_adt={'/arm-io/isp': {'camera-rear': 1},
                             '/product/camera': {'camera-ui-version': 2, 'flash': 1}},
                 provider_cdhash=SOURCE_PROVIDER_CD, provider_sha256=SOURCE_PROVIDER_SHA,
                 source_package=str(SOURCE_PACKAGE), hardware_tested=False)
    (PACKAGE / 'embedded-check.json').write_text(json.dumps(check, indent=2) + '\n')

    BUILD_OUT.mkdir(parents=True, mode=0o700)
    state = {
        'phase': 'READY: r320 packaged; not flashed',
        'updated_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'kernel_sha256': meta['kernel_sha256'],
        'payload_kernel_sha256': meta['payload_kernel_sha256'],
        'prelink_missing': 2, 'prelink_stubbed': 10,
        'cpu_page_size': 16384, 'gpu_page_size': 4096,
        'native_metal_revision': 'ca30e8578605aa8aee9e7f4ca79190a0812af03f',
        'native_segments': segments(OUT / 'nx729j-ios27-r319-linked/kernel.macho'),
        'image': str(image), 'image_sha256': result['image_sha256'],
        'payload_sha256': meta['payload_sha256'],
        'kernel_args': new_args,
        'adt_sha256': meta['adt_sha256'],
        'data_seed_preserved': True,
        'rollback_images_preserved': True,
        'phone_touched': False,
        'source_package': str(SOURCE_PACKAGE),
        'camera_adt': check['camera_adt'],
        'camera': {'source': 'real', 'provider': 'r149',
                   'provider_sha256': SOURCE_PROVIDER_SHA, 'cdhash': SOURCE_PROVIDER_CD,
                   'vmm_hide': 'cameracaptured,Camera'},
        'runtime': {
            'torch_cdhash': SOURCE_PROVIDER_CD,
            'addon_sha256': meta['gpu_addon_sha256'],
            'trust_sha256': meta['trust_cache_sha256'],
            'camera_provider_cdhash': SOURCE_PROVIDER_CD,
            'camera_provider_sha256': SOURCE_PROVIDER_SHA,
        },
    }
    (BUILD_OUT / 'build-state.json').write_text(json.dumps(state, indent=2) + '\n')
    print(json.dumps({'package': str(PACKAGE), 'image': str(image),
                      'image_sha256': result['image_sha256'],
                      'image_bytes': image.stat().st_size,
                      'kernel_sha256': meta['kernel_sha256'],
                      'payload_sha256': meta['payload_sha256'],
                      'adt_sha256': meta['adt_sha256'],
                      'kernel_args': new_args,
                      'provider_cdhash': SOURCE_PROVIDER_CD}, indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
