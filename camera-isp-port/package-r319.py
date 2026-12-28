#!/usr/bin/env python3
"""Package the r149 real-source GN5 camera and its linked kernel into the r319 cellular build.

Runs after scripts/run-nx729j-ios27-r53.py has produced the base r319 package and
camera-isp-port/check-dma.py --link-r319 has produced out/nx729j-ios27-r319-linked.
The base package is preserved as out/nx729j-ios27-package-r319-base.
"""
from __future__ import annotations

import datetime
import hashlib
import json
import os
import re
import runpy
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
REVISION = '319'
TAG = 'r' + REVISION
WORK = OUT / f'nx729j-ios27-{TAG}-camera'
PACKAGE = OUT / f'nx729j-ios27-package-{TAG}'
BASE_PACKAGE = OUT / f'nx729j-ios27-package-{TAG}-base'
NEW_PACKAGE = WORK / 'package-new'
LINKED = OUT / f'nx729j-ios27-{TAG}-linked'
PROVIDER = OUT / 'nx729j-gn5-host/r149-provider/H6ISP.mediacapture'
BUILD_UNIXNU = OUT / 'nx729j-ios27-r300-build/unixnu'
BASE = BUILD_UNIXNU / 'nx729j' / PROFILE / 'nx729j_ios27_16k'
TREE = BASE / 'tree'
PAYLOAD_SRC = BASE / 'payload'
UEFI = OUT / 'nx729j-ios27-r65-build/uefi-sheng'
FD_SHA256 = '41e18e559cae8a13abed74494570fc56af5d3b6e1b3c4c6fc8fb1d5cd7170eb9'
PROVIDER_KEY = 'mediacapture/H6ISP.mediacapture'
EFI = '::/EFI/UniXNU/'
BUILD_STATE = OUT / f'nx729j-ios27-{TAG}-build/build-state.json'


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha(path: Path) -> str:
    return digest(Path(path).read_bytes())


def run(args, **kwargs):
    return sp.run([str(a) for a in args], check=True, **kwargs)


def segments(path: Path):
    data = path.read_bytes()
    if struct.unpack_from('<II', data, 0) != (0xfeedfacf, 0x100000c):
        raise SystemExit(f'{path}: not an arm64e Mach-O kernel')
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
    for label, path in (('base package', PACKAGE), ('base payload', PAYLOAD_SRC / 'payload.img'),
                        ('base manifest', PAYLOAD_SRC / 'payload.json'),
                        ('linked kernel', LINKED / 'kernel.macho'),
                        ('r149 provider', PROVIDER),
                        ('board dtb', TREE / 'build/nx729j/nx729j.dtb')):
        if not Path(path).exists():
            raise SystemExit(f'missing {label}: {path}')
    for label, path in (('base package backup', BASE_PACKAGE), ('camera work directory', WORK)):
        if Path(path).exists():
            raise SystemExit(f'{label} already exists: {path}')
    if not os.access(PAYLOAD_SRC / 'payload.img', os.R_OK):
        raise SystemExit('base payload is not readable')

    os.environ.update(
        UNIXNU_PAGE_SIZE='16384', UNIXNU_UEFI=str(UEFI), UNIXNU_XNU_ARCH='arm64e',
        UNIXNU_IOS_VERSION='27.0', UNIXNU_LLVM_BIN='/opt/local/libexec/llvm-23/bin',
        PATH=f'{ROOT}/work/lld-build/bin:/opt/local/libexec/llvm-23/bin:' + os.environ.get('PATH', ''),
    )
    WORK.mkdir(parents=True, mode=0o700)
    # APFS clone keeps the base payload untouched while the camera copy is modified.
    try:
        run(['cp', '-c', PAYLOAD_SRC / 'payload.img', WORK / 'payload.img'])
    except sp.CalledProcessError:
        shutil.copyfile(PAYLOAD_SRC / 'payload.img', WORK / 'payload.img')
    shutil.copy2(PAYLOAD_SRC / 'payload.json', WORK / 'payload.json')
    if (PAYLOAD_SRC / 'unixnu.toml').is_file():
        shutil.copy2(PAYLOAD_SRC / 'unixnu.toml', WORK / 'unixnu.toml')
    fat = WORK / 'payload.img'
    meta = json.loads((WORK / 'payload.json').read_text())

    # Verify and retain the complete base-package identity before re-embedding.
    base_image = PACKAGE / f'nx729j-ios27-entry-{REVISION}.img'
    base_manifest = json.loads((PACKAGE / 'manifest.json').read_text())
    assert sha(base_image) == base_manifest['image_sha256']
    assert base_manifest['payload_sha256'] == sha(PAYLOAD_SRC / 'payload.img')
    assert base_manifest['kernel_sha256'] == sha(BASE / 'kernel/kernel.macho')
    assert base_manifest['fd_sha256'] == FD_SHA256
    assert meta['kernel_sha256'] == sha(BASE / 'kernel/kernel.macho')
    assert meta['payload_sha256'] == sha(PAYLOAD_SRC / 'payload.img')
    assert meta['data_ramdisk_sha256'] == '6817da93431a0945a7104122206ed4bdf03764b47d849aea4da7ea311691ff32'
    assert meta['kernel_args'] == ' '.join(tomllib.loads((DEVICE / 'board.toml').read_text())['payload']['kernel_args'])
    assert len(meta['kernel_args']) < 1000 and f'build-tag={TAG}' in meta['kernel_args'].split()
    base_trust_bytes = sp.check_output(['mtype', '-i', str(fat), EFI + 'Payloads/kernel.macho.trustcache'])
    base_addon_bytes = sp.check_output(['mtype', '-i', str(fat), EFI + 'Payloads/kernel.macho.gpuaddon'])
    assert digest(base_trust_bytes) == meta['trust_cache_sha256']
    assert digest(base_addon_bytes) == meta['gpu_addon_sha256']
    for name, key in [('Payloads/kernel.macho.adt', 'adt_sha256'),
                      ('Payloads/scratch-data.img', 'data_ramdisk_sha256')]:
        assert digest(read_payload(fat, name)) == meta[key], key
    assert read_payload(fat, 'Payloads/kernel.macho.vroot') == (
        TREE / 'build/sheng-source-storage/root-policies.bin').read_bytes()
    config = tomllib.loads(read_payload(fat, 'unixnu.toml').decode())
    assert config['entry'][0]['args'] == meta['kernel_args']

    # Link verification and sealing of the camera-injected kernel.
    report = json.loads((LINKED / 'kernel.json').read_text())
    baseline = json.loads((BASE / 'kernel/kernel.json').read_text())
    for key in ('missing', 'stubbed', 'page_size'):
        assert report[key] == baseline[key], key
    assert report['page_size'] == 16384
    missing = sum(sum(v.values()) for v in report.get('missing', {}).values())
    stubbed = sum(sum(v.values()) for v in report.get('stubbed', {}).values())
    assert (missing, stubbed) == (2, 10), (missing, stubbed)
    linked_kernel = LINKED / 'kernel.macho'
    stage = WORK / 'stage'
    stage.mkdir()
    staged = stage / 'kernel.macho'
    shutil.copyfile(linked_kernel, staged)
    for script, args in [('patch-xnu-entry-probe', ['--panic-screen', '--no-reset']),
                         ('seal-source-crypto-kernel', ['--kernel-args',
                                                        meta['kernel_args'] + ' data-reset=1 data-reset=2'])]:
        run([sys.executable, TREE / 'scripts' / (script + '.py'), staged, *args], cwd=TREE)
    blob = staged.read_bytes()
    markers = (b'[gn5] register request mediacapture=',
               b'[gn5] Nx729jGn5Camera published',
               b'[gn5] first settled RAW10',
               b'Nx729jGn5Camera',
               b'AppleSmartBattery',
               b'sheng_battmgr_max_capacity_percent',
               b'sheng_battmgr_adapter_description',
               b'ana_rx=%x clsh3=%x pa_ctl1=%x',
               b'vmm-hide=cameracaptured,Camera',
               b'log-power=1')
    for marker in markers:
        assert marker in blob, marker

    # r149 provider identity and addon/trust replacement.
    run(['codesign', '--verify', '--strict', PROVIDER])
    sig = sp.run(['codesign', '-dvvvv', str(PROVIDER)], capture_output=True, text=True, check=True).stderr
    assert 'Page size=16384' in sig, sig[-500:]
    match = re.search(r'^CDHash=([0-9a-f]{40})$', sig, re.M)
    assert match, sig[-500:]
    provider_cd = match.group(1)
    provider_bytes = PROVIDER.read_bytes()
    runtime = runpy.run_path(str(TREE / 'scripts/build-nx729j-runtime.py'))
    base_addon_file = WORK / 'base-addon.bin'
    base_addon_file.write_bytes(base_addon_bytes)
    old = runtime['read_addon'](base_addon_file)
    assert sum(1 for name, _, _ in old if name == PROVIDER_KEY) == 1
    new = []
    old_provider = None
    for name, mode, data in old:
        if name == PROVIDER_KEY:
            old_provider = data
            assert mode == 0o755, oct(mode)
            new.append((name, mode, provider_bytes))
        else:
            new.append((name, mode, data))
    assert old_provider is not None and old_provider != provider_bytes
    addon = WORK / 'kernel.macho.gpuaddon'
    runtime['write_addon'](addon, new)
    assert runtime['read_addon'](addon) == new
    assert digest(old_provider) != digest(provider_bytes)

    base_trust_file = WORK / 'base-trust.bundle'
    base_trust_file.write_bytes(base_trust_bytes)
    old_mods, known = runtime['trust_modules'](base_trust_bytes)
    assert provider_cd not in known, 'r149 provider CDHash unexpectedly already trusted'
    trust = WORK / 'kernel.macho.trustcache'
    run([sys.executable, TREE / 'scripts/trust-append-module.py',
         base_trust_file, trust, provider_cd])
    new_mods, now_known = runtime['trust_modules'](trust.read_bytes())
    assert new_mods[:len(old_mods)] == old_mods
    assert now_known == known | {provider_cd}

    # Replace kernel/addon/trust only; ADT, Data seed, vroot and boot args stay intact.
    install_payload(fat, staged, 'Payloads/kernel.macho')
    install_payload(fat, staged.with_suffix('.macho.crypto-hmac.json'),
                    'Payloads/kernel.macho.crypto-hmac.json')
    install_payload(fat, addon, 'Payloads/kernel.macho.gpuaddon')
    install_payload(fat, trust, 'Payloads/kernel.macho.trustcache')
    for name, key in [('Payloads/kernel.macho.adt', 'adt_sha256'),
                      ('Payloads/scratch-data.img', 'data_ramdisk_sha256')]:
        assert digest(read_payload(fat, name)) == meta[key], key
    assert read_payload(fat, 'Payloads/kernel.macho.vroot') == (
        TREE / 'build/sheng-source-storage/root-policies.bin').read_bytes()

    meta.update(kernel_sha256=digest(linked_kernel.read_bytes()),
                payload_kernel_sha256=digest(blob),
                payload_sha256=sha(fat), payload_bytes=fat.stat().st_size,
                gpu_addon_sha256=digest(addon.read_bytes()),
                trust_cache_sha256=digest(trust.read_bytes()),
                hardware_tested=False)
    manifest = WORK / 'payload.json'
    manifest.write_text(json.dumps(meta, indent=2) + '\n')

    run([sys.executable, DEVICE / 'scripts/build-nx729j-embedded-entry.py',
         '--core', CORE, '--uefi', UEFI, '--entry', WORK, '--payload', fat,
         '--manifest', manifest, '--dtb', TREE / 'build/nx729j/nx729j.dtb',
         '--output', NEW_PACKAGE, '--revision', REVISION,
         '--image-prefix', 'nx729j-ios27-entry', '--os', PROFILE,
         '--fd-sha256', FD_SHA256], cwd=ROOT)
    result = json.loads((NEW_PACKAGE / 'manifest.json').read_text())
    image = NEW_PACKAGE / f'nx729j-ios27-entry-{REVISION}.img'
    assert digest(image.read_bytes()) == result['image_sha256']
    assert image.stat().st_size <= 96 * 1024 * 1024, image.stat().st_size
    assert result['payload_sha256'] == meta['payload_sha256']
    assert result['kernel_sha256'] == meta['kernel_sha256']
    assert result['fd_sha256'] == FD_SHA256

    (NEW_PACKAGE / 'embedded-check.json').write_text(json.dumps(dict(
        meta, cdhash=provider_cd, provider_sha256=digest(provider_bytes),
        camera_linked_kernel_sha256=digest(linked_kernel.read_bytes()),
        image_sha256=result['image_sha256'], prelink_missing=missing,
        prelink_stubbed=stubbed, provider_source='real',
        vmm_hide='cameracaptured,Camera', base_package=str(BASE_PACKAGE),
    ), indent=2) + '\n')

    # Preserve the no-camera base package, then publish the camera package.
    PACKAGE.rename(BASE_PACKAGE)
    NEW_PACKAGE.rename(PACKAGE)
    state = json.loads(BUILD_STATE.read_text())
    assert state['phase'].startswith('READY:'), state['phase']
    state.update(
        phase=f'READY: {TAG} camera packaged; not flashed',
        updated_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        kernel_sha256=digest(linked_kernel.read_bytes()),
        payload_sha256=meta['payload_sha256'],
        payload_kernel_sha256=meta['payload_kernel_sha256'],
        native_segments=segments(linked_kernel),
        image=str(PACKAGE / image.name),
        image_sha256=result['image_sha256'],
        data_seed_preserved=True,
        phone_touched=False,
        camera={'source': 'real', 'provider': 'r149',
                'provider_sha256': digest(provider_bytes), 'cdhash': provider_cd,
                'vmm_hide': 'cameracaptured,Camera'},
        base_package=str(BASE_PACKAGE),
    )
    state['runtime'] = dict(state.get('runtime', {}),
                            torch_cdhash=provider_cd,
                            addon_sha256=meta['gpu_addon_sha256'],
                            trust_sha256=meta['trust_cache_sha256'],
                            camera_provider_cdhash=provider_cd,
                            camera_provider_sha256=digest(provider_bytes))
    BUILD_STATE.write_text(json.dumps(state, indent=2) + '\n')
    print(json.dumps({'package': str(PACKAGE), 'base_package': str(BASE_PACKAGE),
                      'image': str(PACKAGE / image.name),
                      'image_sha256': result['image_sha256'],
                      'kernel_sha256': meta['kernel_sha256'],
                      'payload_sha256': meta['payload_sha256'],
                      'payload_kernel_sha256': meta['payload_kernel_sha256'],
                      'addon_sha256': meta['gpu_addon_sha256'],
                      'trust_sha256': meta['trust_cache_sha256'],
                      'provider_cdhash': provider_cd,
                      'provider_sha256': digest(provider_bytes)}, indent=2))
    return 0


def read_payload(fat: Path, name: str) -> bytes:
    return sp.check_output(['mtype', '-i', str(fat), EFI + name])


def install_payload(fat: Path, local: Path, name: str) -> None:
    run(['mcopy', '-o', '-i', fat, local, EFI + name])
    assert read_payload(fat, name) == Path(local).read_bytes(), name


if __name__ == '__main__':
    raise SystemExit(main())
