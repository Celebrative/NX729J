#!/usr/bin/env python3
"""Finalize r321 from the preserved r320 payload and the r321 camera-linked kernel.

The fresh r321 runtime rebuild regenerated NativeAdrenoMetal/wpa_supplicant binaries
byte-differently from r320.  Per the r320 handoff, preserve the r320 runtime addon,
owner trust, camera ADT, firmware, Data seed and r149 provider, and replace only the
sealed kernel plus the image build tag.
"""
from __future__ import annotations

import datetime
import hashlib
import json
import os
import re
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
REVISION = '321'
TAG = 'r' + REVISION
WORK = OUT / 'nx729j-ios27-r321-camera-r320'
PACKAGE = OUT / 'nx729j-ios27-package-r321'
NEW_PACKAGE = WORK / 'package-new'
R320_PAYLOAD = OUT / 'nx729j-ios27-r320-camera/payload.img'
R320_META = OUT / 'nx729j-ios27-r320-camera/payload.json'
STAGE = OUT / 'nx729j-ios27-r321-camera/stage'
LINKED = OUT / 'nx729j-ios27-r321-linked/kernel.macho'
PROVIDER = OUT / 'nx729j-gn5-host/r149-provider/H6ISP.mediacapture'
TREE = OUT / 'nx729j-ios27-r300-build/unixnu/nx729j' / PROFILE / 'nx729j_ios27_16k/tree'
UEFI = OUT / 'nx729j-ios27-r65-build/uefi-sheng'
FD_SHA256 = '41e18e559cae8a13abed74494570fc56af5d3b6e1b3c4c6fc8fb1d5cd7170eb9'
EFI = '::/EFI/UniXNU/'
R320_IMAGE_SHA = '0bd64d7526fc5e9e507fa96b2aaa18e05a4be0994a134b50c06c043feae15d72'
R320_PAYLOAD_SHA = 'd89dc7d6ab757805c841ec6aee083e55ae936936d5345fbc9f468e687757e100'
R320_ADT_SHA = '006646e2cbdfa5d63c89bcb08f8e11ca7b72bfef6720cd55ca734d33669ec70f'
R320_ADDON_SHA = 'acba0808a8be91fd342bb952de124df8104cf29961aae5157a765bf154d749ea'
R320_TRUST_SHA = '0c16f2f6ee109c41fb8bdf16cfc40cfd1d7bc7c7a91c1a538e0fcdf50c8cf368'
PROVIDER_SHA = '74d835852204a7ffebe77a2801d3daf5a764ad7b8c83109c01ec99e5340950ac'
PROVIDER_CD = '6e87559c02604936aaf52e700fc46d44d5cc74ed'
DATA_SEED_SHA = '6817da93431a0945a7104122206ed4bdf03764b47d849aea4da7ea311691ff32'
LINKED_KERNEL_SHA = '9d0b9b86f537e09961f3536ff68c59fed6a908af95cbb35d21756ce6d556dd1c'
STAGED_KERNEL_SHA = '7226f933c0e039463d6920fd341f929858f8bd0a4aefebd373b70187e02a2abd'
BUILD_STATE = OUT / f'nx729j-ios27-{TAG}-build/build-state.json'


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha(path: Path) -> str:
    return digest(Path(path).read_bytes())


def run(args, **kwargs):
    return sp.run([str(a) for a in args], check=True, **kwargs)


def read_payload(fat: Path, name: str) -> bytes:
    return sp.check_output(['mtype', '-i', str(fat), EFI + name])


def install_payload(fat: Path, local: Path, name: str) -> None:
    run(['mcopy', '-o', '-i', fat, local, EFI + name])
    assert read_payload(fat, name) == Path(local).read_bytes(), name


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
    for label, path in (('r320 payload', R320_PAYLOAD), ('r320 manifest', R320_META),
                        ('r321 staged kernel', STAGE / 'kernel.macho'),
                        ('r321 staged crypto', STAGE / 'kernel.macho.crypto-hmac.json'),
                        ('r321 linked kernel', LINKED),
                        ('r149 provider', PROVIDER),
                        ('board dtb', TREE / 'build/nx729j/nx729j.dtb')):
        if not Path(path).is_file():
            raise SystemExit(f'missing {label}: {path}')
    if Path(WORK).exists() or Path(NEW_PACKAGE).exists():
        raise SystemExit(f'work directory already exists: {WORK}')
    if not Path(PACKAGE).is_dir():
        raise SystemExit(f'missing package directory to replace: {PACKAGE}')
    assert sha(R320_PAYLOAD) == R320_PAYLOAD_SHA
    assert sha(LINKED) == LINKED_KERNEL_SHA
    assert sha(STAGE / 'kernel.macho') == STAGED_KERNEL_SHA
    assert sha(PROVIDER) == PROVIDER_SHA
    assert digest((OUT / 'nx729j-ios27-package-r320/nx729j-ios27-entry-320.img').read_bytes()) == R320_IMAGE_SHA
    r320_meta = json.loads(R320_META.read_text())
    assert r320_meta['adt_sha256'] == R320_ADT_SHA
    assert r320_meta['gpu_addon_sha256'] == R320_ADDON_SHA
    assert r320_meta['trust_cache_sha256'] == R320_TRUST_SHA
    assert r320_meta['data_ramdisk_sha256'] == DATA_SEED_SHA
    assert 'build-tag=r320' in r320_meta['kernel_args'].split()
    assert len(r320_meta['kernel_args']) < 1000

    os.environ.update(
        UNIXNU_PAGE_SIZE='16384', UNIXNU_UEFI=str(UEFI), UNIXNU_XNU_ARCH='arm64e',
        UNIXNU_IOS_VERSION='27.0', UNIXNU_LLVM_BIN='/opt/local/libexec/llvm-23/bin',
        PATH=f'{ROOT}/work/lld-build/bin:/opt/local/libexec/llvm-23/bin:' + os.environ.get('PATH', ''),
    )
    WORK.mkdir(parents=True, mode=0o700)
    try:
        run(['cp', '-c', R320_PAYLOAD, WORK / 'payload.img'])
    except sp.CalledProcessError:
        shutil.copyfile(R320_PAYLOAD, WORK / 'payload.img')
    fat = WORK / 'payload.img'
    meta = dict(r320_meta)

    # Preserve every runtime byte from r320; verify identity first.
    assert digest(read_payload(fat, 'Payloads/kernel.macho.adt')) == R320_ADT_SHA
    assert digest(read_payload(fat, 'Payloads/kernel.macho.gpuaddon')) == R320_ADDON_SHA
    assert digest(read_payload(fat, 'Payloads/kernel.macho.trustcache')) == R320_TRUST_SHA
    assert digest(read_payload(fat, 'Payloads/scratch-data.img')) == DATA_SEED_SHA
    assert read_payload(fat, 'Payloads/kernel.macho.vroot') == (
        TREE / 'build/sheng-source-storage/root-policies.bin').read_bytes()

    # Replace only the sealed camera-linked kernel.
    install_payload(fat, STAGE / 'kernel.macho', 'Payloads/kernel.macho')
    install_payload(fat, STAGE / 'kernel.macho.crypto-hmac.json',
                    'Payloads/kernel.macho.crypto-hmac.json')
    blob = read_payload(fat, 'Payloads/kernel.macho')
    assert digest(blob) == STAGED_KERNEL_SHA
    markers = (b'[gn5] register request mediacapture=',
               b'[gn5] Nx729jGn5Camera published',
               b'[gn5] first settled RAW10',
               b'[gn5] exit=%d cleanup=%d votes=%u fault=%d top=%x rx=%x path=%x bus=%x eot=%u',
               b'Nx729jGn5Camera',
               b'AppleSmartBattery',
               b'sheng_battmgr_max_capacity_percent',
               b'sheng_battmgr_adapter_description',
               b'ana_rx=%x clsh3=%x pa_ctl1=%x',
               b'vmm-hide=cameracaptured,Camera',
               b'log-power=1',
               b'[touch] tap-to-wake #%u press=%u',
               b'displayOnContinuousTimestamp',
               b'exc-name=backboardd,chronod,liveactivitiesd,SpringBoard,audiomxd,cameracaptured,logd,WorldClockWidget,CalculatorWidget,BarcodeScannerWidgetExtension,LauncherControlExtension,WidgetRenderer_Default,PosterBoard')
    for marker in markers:
        assert marker in blob, marker

    # Advance the build tag in the embedded menu configuration only.
    cfg = read_payload(fat, 'unixnu.toml')
    assert cfg.count(b'r320') == 3
    new_cfg = cfg.replace(b'r320', b'r321')
    parsed_cfg = tomllib.loads(new_cfg.decode())
    new_args = meta['kernel_args'].replace('build-tag=r320', 'build-tag=r321')
    assert new_args != meta['kernel_args'] and len(new_args) < 1000
    assert parsed_cfg['boot']['default'] == parsed_cfg['entry'][0]['id'] == 'xnu'
    assert parsed_cfg['entry'][0]['args'] == new_args
    assert parsed_cfg['entry'][0]['title'].endswith(' r321')
    write_toml = WORK / 'unixnu.toml'
    write_toml.write_bytes(new_cfg)
    install_payload(fat, write_toml, 'unixnu.toml')

    # Verify immutable r320 runtime bytes survived the clone.
    assert digest(read_payload(fat, 'Payloads/kernel.macho.adt')) == R320_ADT_SHA
    assert digest(read_payload(fat, 'Payloads/kernel.macho.gpuaddon')) == R320_ADDON_SHA
    assert digest(read_payload(fat, 'Payloads/kernel.macho.trustcache')) == R320_TRUST_SHA
    assert digest(read_payload(fat, 'Payloads/scratch-data.img')) == DATA_SEED_SHA
    assert read_payload(fat, 'Payloads/kernel.macho.vroot') == (
        TREE / 'build/sheng-source-storage/root-policies.bin').read_bytes()

    meta.update(kernel_sha256=LINKED_KERNEL_SHA,
                payload_kernel_sha256=STAGED_KERNEL_SHA,
                adt_sha256=R320_ADT_SHA,
                kernel_args=new_args,
                payload_sha256=sha(fat), payload_bytes=fat.stat().st_size,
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
        meta, cdhash=PROVIDER_CD, provider_sha256=PROVIDER_SHA,
        camera_linked_kernel_sha256=LINKED_KERNEL_SHA,
        camera_adt={'/arm-io/isp': {'camera-rear': 1},
                    '/product/camera': {'camera-ui-version': 2, 'flash': 1}},
        image_sha256=result['image_sha256'], prelink_missing=2, prelink_stubbed=10,
        provider_source='real', vmm_hide='cameracaptured,Camera',
        runtime_base='r320-preserved',
        base_package=str(OUT / 'nx729j-ios27-package-r320'),
    ), indent=2) + '\n')

    # Replace the intermediate fresh-runtime r321 package with the preserved-r320-runtime one.
    old = OUT / 'nx729j-ios27-r321-package-rebuilt-intermediate'
    if old.exists():
        raise SystemExit(f'backup path already exists: {old}')
    PACKAGE.rename(old)
    NEW_PACKAGE.rename(PACKAGE)
    old.rename(OUT / 'nx729j-ios27-r321-intermediate-tmp')
    # Keep the intermediate safely outside the final package name but preserve it in cache.
    cache = ROOT / 'work/nx729j-r53/r321-cache/out-preserved'
    cache.mkdir(parents=True, exist_ok=True)
    try:
        target = cache / 'nx729j-ios27-package-r321-fresh-rebuilt'
        if target.exists():
            shutil.rmtree(target)
        (OUT / 'nx729j-ios27-r321-intermediate-tmp').rename(target)
    except Exception:
        pass

    state = json.loads(BUILD_STATE.read_text()) if BUILD_STATE.exists() else {}
    state.update(
        phase=f'READY: {TAG} final camera packaged from r320 runtime; not flashed',
        updated_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        kernel_sha256=LINKED_KERNEL_SHA,
        payload_kernel_sha256=STAGED_KERNEL_SHA,
        prelink_missing=2, prelink_stubbed=10,
        cpu_page_size=16384, gpu_page_size=4096,
        native_metal_revision='ca30e8578605aa8aee9e7f4ca79190a0812af03f',
        native_segments=segments(LINKED),
        image=str(PACKAGE / image.name),
        image_sha256=result['image_sha256'],
        payload_sha256=meta['payload_sha256'],
        kernel_args=new_args,
        adt_sha256=R320_ADT_SHA,
        data_seed_preserved=True, rollback_images_preserved=True, phone_touched=False,
        source_package=str(OUT / 'nx729j-ios27-package-r320'),
        camera_adt={'/arm-io/isp': {'camera-rear': 1},
                    '/product/camera': {'camera-ui-version': 2, 'flash': 1}},
        camera={'source': 'real', 'provider': 'r149',
                'provider_sha256': PROVIDER_SHA, 'cdhash': PROVIDER_CD,
                'vmm_hide': 'cameracaptured,Camera'},
        runtime={'torch_cdhash': PROVIDER_CD,
                 'addon_sha256': R320_ADDON_SHA,
                 'trust_sha256': R320_TRUST_SHA,
                 'camera_provider_cdhash': PROVIDER_CD,
                 'camera_provider_sha256': PROVIDER_SHA},
    )
    BUILD_STATE.write_text(json.dumps(state, indent=2) + '\n')
    print(json.dumps({
        'package': str(PACKAGE),
        'image': str(PACKAGE / image.name),
        'image_sha256': result['image_sha256'],
        'image_bytes': (PACKAGE / image.name).stat().st_size,
        'kernel_sha256': LINKED_KERNEL_SHA,
        'payload_kernel_sha256': STAGED_KERNEL_SHA,
        'payload_sha256': meta['payload_sha256'],
        'adt_sha256': R320_ADT_SHA,
        'addon_sha256': R320_ADDON_SHA,
        'trust_sha256': R320_TRUST_SHA,
        'provider_sha256': PROVIDER_SHA,
        'provider_cdhash': PROVIDER_CD,
        'kernel_args': new_args,
    }, indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
