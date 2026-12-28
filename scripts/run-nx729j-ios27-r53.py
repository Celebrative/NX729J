#!/usr/bin/env python3
"""Build, prelink and package the NX729J iOS 27.0.1 (iPhone17,1, 24A446) board revision.

r53 migrates NX729J to the frozen upstream UniXNU core/sheng/SM8550 releases.  The kernel is built and
prelinked by the upstream pipeline; the payload runtime is built from the pinned 24A446 OS image by the
upstream build-boot-runtime.py through scripts/build-nx729j-runtime.py, which layers the NX729J-only
NativeMetal display glue, flashlight plug-in, container helper, jetsam shadow, AppSync SpringBoard guards,
Mav24 firmware/BBFW staging, the qcom-cellular pdp_ip0 agent and owner launchd jobs.  The boot image is then
re-embedded for the Chinese ABL with the preserved empty Android ramdisk and unchanged firmware volume.

HOST-ONLY: never flashes, reboots or writes the phone, ABL slots, or the preserved Data seed.
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import os
import re
import runpy
import struct
import subprocess
import sys
import tempfile
import tomllib
import traceback
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
CORE = DEVICE.parent / 'core'
SDX70 = CORE / 'drivers/QcomSdx70Baseband'
SDX70_REVISION = '0d982413fd3180a27e2755f18c36f98b2fb950e7'
ROOT = DEVICE.parents[2]
PROFILE = 'ios-27.0.1-24A446-iphone16pro'
CACHE = CORE / 'out/ipsw/24A446/kernelcache.decompressed'
IPSW = ROOT / 'work/ios27-source/iPhone17,1_27.0.1_24A446_Restore.ipsw'
SEED = ROOT / 'work/ios27-source/data/data.dbr'
UEFI = ROOT / 'work/uefi-sheng'
BOARD = tomllib.loads((DEVICE / 'board.toml').read_text())['payload']
TAG = BOARD['title'].split()[-1]
if not TAG.startswith('r') or not TAG[1:].isdigit():
    raise SystemExit('expected a revision at the end of the board payload title')
OUT = ROOT / f'out/nx729j-ios27-{TAG}-build'
PACKAGE = ROOT / f'out/nx729j-ios27-package-{TAG}'
OLD_PAYLOAD = ROOT / 'work/UniXNU-sheng-reference/out/nx729j/ipados-27.0.1-24A446/nx729j_ipados27/payload/payload.img'
FD_SHA256 = '85babf3842a881f9e88012e0bc79837446b1b9a8a36a5b70e34875efdf90b77e'
SEED_SHA256 = '6817da93431a0945a7104122206ed4bdf03764b47d849aea4da7ea311691ff32'
BASELINE = {
    'out/nx729j-ios27-package-r50/nx729j-ios27-entry-50.img':
        '013e70a992d702c29a397d434e87bcc6583e5f67c4eb5d86f4461475c688d576',
    'out/nx729j-ios27-package-r51/nx729j-ios27-entry-51.img':
        '676a102f33905d0e32a642af44a859b642b07f63b5390a5866ec6d5fa60e12c1',
    'out/nx729j-ios27-package-r52/nx729j-ios27-entry-52.img':
        '7d439aa8ac22aa77fad3d963415805c2b1c7a677bce5d47c72f36eb88acb09ed',
}


def sha(path: Path) -> str:
    h = hashlib.sha256()
    with Path(path).open('rb') as source:
        for chunk in iter(lambda: source.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def private_seed() -> str:
    value = os.environ.get('UNIXNU_UNIQUE_CHIP_ID')
    if value:
        return value
    if not OLD_PAYLOAD.is_file():
        raise SystemExit('set UNIXNU_UNIQUE_CHIP_ID; preserved payload with the platform seed is missing')
    with tempfile.TemporaryDirectory() as td:
        adt = Path(td) / 'old.adt'
        subprocess.run(['/opt/local/bin/mcopy', '-i', str(OLD_PAYLOAD),
                        '::/EFI/UniXNU/Payloads/kernel.macho.adt', str(adt)],
                       check=True, capture_output=True)
        raw = adt.read_bytes()
        at = raw.index(b'unique-chip-id\0')
        if struct.unpack_from('<I', raw, at + 32)[0] != 8:
            raise SystemExit('unexpected platform seed property width in preserved payload')
        return f'{struct.unpack_from("<Q", raw, at + 36)[0]:x}'


def segments(path: Path):
    data = path.read_bytes()
    if struct.unpack_from('<II', data)[0:2] != (0xfeedfacf, 0x100000c):
        return {}
    count = struct.unpack_from('<I', data, 16)[0]
    at = 32
    out = {}
    for _ in range(count):
        cmd, size = struct.unpack_from('<II', data, at)
        if cmd == 0x19:
            name = data[at + 8:at + 24].rstrip(b'\0').decode(errors='replace')
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from('<QQQQ', data, at + 24)
            out[name] = {'vmaddr': hex(vmaddr), 'vmsize': vmsize, 'fileoff': fileoff, 'filesize': filesize}
        at += size
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--package-only', action='store_true',
                        help='reuse the existing native kernel/prelink; rebuild/package the payload image')
    parser.add_argument('--build-out', type=Path, help='reuse an existing UniXNU build directory')
    parser.add_argument('--uefi', type=Path, help='NX729J firmware checkout with a verified build')
    parser.add_argument('--fd-sha256', help='expected digest of the selected firmware volume')
    args = parser.parse_args()
    os.chdir(ROOT)
    pagesize = os.environ.get('UNIXNU_PAGE_SIZE', '4096')
    if pagesize not in ('4096', '16384'):
        parser.error('UNIXNU_PAGE_SIZE must be 4096 or 16384')
    hybrid = pagesize == '16384'
    if bool(args.uefi) != bool(args.fd_sha256) or (hybrid and not args.uefi):
        parser.error('select the verified 16 KiB-capable firmware with --uefi and --fd-sha256')
    uefi = args.uefi.resolve() if args.uefi else UEFI
    fd_sha256 = args.fd_sha256 or FD_SHA256
    config = 'nx729j_ios27_16k_defconfig' if hybrid else 'nx729j_ios27_defconfig'
    output = args.build_out.resolve() if args.build_out else (OUT / 'unixnu' if hybrid else CORE / 'out')
    base = output / 'nx729j' / PROFILE / config.removesuffix('_defconfig')
    # An explicit --os selects the 4 KiB [package.defconfig] mapping.
    # In the isolated 16 KiB output, use the selected defconfig and default iPhone profile.
    profile_args = [] if hybrid else ['--os', PROFILE]
    if hybrid:
        profile_args += ['--local-module', f'kit:XnuPrelink={ROOT / "work/nx729j-cellular/xnuprelink-c9082c9"}']
    OUT.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ,
               UNIXNU_OUT=str(output), UNIXNU_PAGE_SIZE=pagesize, UNIXNU_BUILD_CORE=str(CORE),
               UNIXNU_NX_SDX70=str(SDX70),
               UNIXNU_LLVM_BIN='/opt/local/libexec/llvm-23/bin',
               UNIXNU_ALLOW_MISSING_FIRMWARE='1',
               UNIXNU_KERNELCACHE_DECOMPRESSED=str(CACHE),
               NATIVE_IOA2_KERNELCACHE=str(CACHE),
               GIT_CONFIG_COUNT='1', GIT_CONFIG_KEY_0='core.sparseCheckoutCone', GIT_CONFIG_VALUE_0='false')
    env['PATH'] = (str(ROOT / 'work/lld-build/bin') + ':/opt/local/libexec/llvm-23/bin:/opt/local/bin:/Users/j/.cargo/bin:'
                   + env.get('PATH', ''))
    os.environ.update(env)

    def state(phase, **extra):
        value = {'phase': phase, 'updated_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(), **extra}
        (OUT / 'build-state.json').write_text(json.dumps(value, indent=2) + '\n')
        print(phase, flush=True)

    try:
        modem_revision = subprocess.check_output(
            ['git', '-C', str(SDX70), 'rev-parse', 'HEAD'], text=True).strip()
        if modem_revision != SDX70_REVISION:
            raise SystemExit('SDX70 checkout does not match the r219 modem pin')
        for relative, expected in BASELINE.items():
            path = ROOT / relative
            if not path.is_file() or sha(path) != expected:
                raise SystemExit(f'preserved rollback image differs: {relative}')
        if not SEED.is_file() or sha(SEED) != SEED_SHA256:
            raise SystemExit('preserved iOS Data seed is missing or differs from its recorded SHA-256')
        fd = uefi / 'Build/nx729jPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd'
        for path in (IPSW, CACHE, fd,
                     ROOT / 'work/ios27-source/iPhone17,1_27.0.1_24A446_Restore.ipsw'):
            if not path.is_file():
                raise SystemExit(f'missing build input: {path}')
        if sha(fd) != fd_sha256:
            raise SystemExit('firmware volume hash differs from the qualified FD')

        def unixnu(*arguments):
            cmd = [sys.executable, str(CORE / 'unixnu'), *map(str, arguments)]
            print('+', ' '.join(cmd), flush=True)
            subprocess.run(cmd, env=env, check=True)

        if not args.package_only:
            state(f'Building {TAG} upstream kernel')
            if hybrid:
                unixnu('defconfig', config, '-D', DEVICE)
            unixnu('build', 'kernel', '-D', DEVICE, *profile_args,
                   '--kernelcache', CACHE, '-j', '10')
        else:
            state(f'Reusing existing {TAG} kernel/prelink; rebuilding runtime/payload and packaging')

        kernel_path = base / 'kernel/kernel.macho'
        report_path = base / 'kernel/kernel.json'
        if not kernel_path.is_file() or not report_path.is_file():
            raise SystemExit('kernel/prelink output missing; run without --package-only')
        mode = base / 'tree/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/.page-size-mode'
        if not mode.is_file() or mode.read_text().strip() != ('1' if hybrid else '0'):
            raise SystemExit(f'kernel compile stamp does not match requested page size {pagesize}')
        report = json.loads(report_path.read_text())
        missing = sum(sum(v.values()) for v in report.get('missing', {}).values())
        stubbed = sum(sum(v.values()) for v in report.get('stubbed', {}).values())
        if (missing, stubbed) != (2, 10):
            raise SystemExit(f'prelink baseline regression: missing={missing} stubbed={stubbed}, expected 2/10')
        baseline_report = ROOT / 'out/nx729j-ios27-r218-build/kernel-prelink.json'
        if not baseline_report.is_file():
            raise SystemExit('missing preserved r218 prelink reference report')
        expected = json.loads(baseline_report.read_text())
        if any(report.get(key) != expected.get(key) for key in ('missing', 'stubbed')):
            raise SystemExit('missing or stubbed prelink references differ from r218')
        segs = segments(kernel_path)

        seed = private_seed()
        state(f'Building upstream + NX729J runtime and {TAG} payload', kernel_sha256=sha(kernel_path),
              prelink_missing=missing, prelink_stubbed=stubbed)
        unixnu('build', 'payload', '-D', DEVICE, *profile_args,
               '--uefi', uefi, '--kernel', kernel_path, '--data-ramdisk', SEED,
               '--ipsw', IPSW, '--unique-chip-id', seed)
        payload_dir = base / 'payload'
        payload_image = payload_dir / 'payload.img'
        payload_manifest = payload_dir / 'payload.json'
        if not payload_image.is_file() or not payload_manifest.is_file():
            raise SystemExit('payload build produced no payload image/manifest')
        payload = json.loads(payload_manifest.read_text())
        if payload.get('kernel_sha256') != sha(kernel_path):
            raise SystemExit('payload kernel sha256 differs from the prelinked kernel')
        line = payload.get('kernel_args', '')
        if line.split() != BOARD['kernel_args'] or f'build-tag={TAG}' not in line.split():
            raise SystemExit('payload differs from the selected board revision')
        if len(line.split()) == 0 or len(line) >= 1000:
            raise SystemExit(f'payload kernel command line invalid length: {len(line)}')
        for required in ('audio=16', 'nx-native-audio=1', 'appsync=1', 'fb-gpu=1',
                         'dpu-scanout=2', 'dpu9=1', 'gpu-metal=1', 'gpu-power=9', 'data-persist=2',
                         'log-reserve=18432', 'native-ufs-root-partition=unixnu',
                         'gpu-dcvs-display-wake=2', 'gpu-dcvs-boost-ms=1000', 'sheng-cellular=3'):
            if required not in line.split():
                raise SystemExit(f'kernel arguments missing {required}: {line}')
        runtime_report_path = base / 'runtime/nx729j-runtime.json'
        if not runtime_report_path.is_file():
            raise SystemExit('NX729J runtime report missing')
        runtime_report = json.loads(runtime_report_path.read_text())
        for section in ('torch', 'helper', 'appsync', 'audio_hal', 'jetsam', 'launchd_cache',
                        'mav24', 'cellular_agent', 'cellular_bbfw'):
            if section not in runtime_report:
                raise SystemExit(f'NX729J runtime report missing {section}')
        agent = runtime_report['cellular_agent']
        if (agent.get('chip_id') != '0x002AF0E1u' or
                agent.get('label') != 'org.unixnu.qcom.cellular' or
                not re.fullmatch(r'[0-9a-f]{40}', agent.get('cdhash', '')) or
                agent.get('cdhash') not in runtime_report.get('appended_cdhashes', [])):
            raise SystemExit('NX729J runtime lacks the signed Mav24 cellular agent/trust entry')
        if ('/System/Library/LaunchDaemons/org.unixnu.qcom.cellular.plist' not in
                runtime_report['launchd_cache'].get('added_jobs', [])):
            raise SystemExit('NX729J runtime launchd cache lacks the cellular agent job')
        if (runtime_report['mav24'].get('source') != '/usr/standalone/update/Mav24.Release.bbfw' or
                runtime_report['mav24'].get('entries') != 19 or
                runtime_report['mav24'].get('sha256') !=
                '39cbc0b0bc78dd40acfafa674686e30b7206c5a0e219a9a49803402dc6fb17ad'):
            raise SystemExit('NX729J runtime did not verify the stock Mav24 archive')
        kernel_bytes = kernel_path.read_bytes()
        if any(marker not in kernel_bytes for marker in
               (b'nx_cellular_start', b'cellabm:',
                b'COACHZ nxboot:', b'COACHZ nxrat:', b'[mav24io]', b'/private/var/ngpu/mav24-stock',
                b'l16=%08x', b'edges=%d/%d', b'timebase-hz=24000000', b'sheng-cellular=3')):
            raise SystemExit('stale NX729J cellular kernel or boot policy')
        runtime = runpy.run_path(str(DEVICE / 'scripts/build-nx729j-runtime.py'))
        entries = runtime['read_addon'](base / 'runtime/nx729j-gpuaddon.bin')
        inventory = runtime_report['mav24_addon_tree']
        expected = runpy.run_path(str(DEVICE / 'scripts/stage-nx729j-mav24-firmware.py'))
        names = {path.split('/')[-1] for path, _, _ in entries if path.startswith('mav24-stock/Baseband/Mav24/')}
        if (names != expected['EXPECTED_BBFW'] - expected['STREAM_ON_DEVICE'] or inventory['placeholders'] or
                any(path.startswith('baseband-tree/') for path, _, _ in entries)):
            raise SystemExit('Mav24 addon does not match the stock seed inventory')
        binary = next(body for name, _, body in entries if name == runtime['CELL_ADDON'])
        if (b'--radio-status' not in binary or b'preboot bbfw' not in binary or b'mav24-stock' not in binary or
                hashlib.sha256(binary).hexdigest() != agent['sha256'] or
                agent['source_sha256'] != sha(SDX70 / 'userspace/QcomCellularAgent.mm')):
            raise SystemExit('stale NX729J cellular agent')
        if runtime_report['audio_hal'].get('actuator_only_default') is not True:
            raise SystemExit('NX729J audio HAL was not built with the actuator-only transition profile')
        if hybrid and (runtime_report['audio_hal'].get('page_size') != 16384 or
                       runtime_report['torch']['trust'].get('page_size') != 16384 or
                       runtime_report['native_metal_source'].get('revision') !=
                       '532b72cf2dc1224df91d5d01a89f15801c01d320'):
            raise SystemExit('16 KiB runtime signing or NativeMetal source does not match the selected inputs')
        if payload.get('gpu_addon_sha256') != runtime_report['files']['gpuaddon.bin'] or \
                payload.get('trust_cache_sha256') != runtime_report['files']['owner-trust.bundle']:
            raise SystemExit('payload runtime hashes differ from the staged NX729J runtime report')
        if payload.get('data_ramdisk_sha256') != SEED_SHA256:
            raise SystemExit('payload Data seed differs from the preserved seed')

        # Generate the board handoff DTB from the freshly assembled tree.
        dtb = base / 'tree/build/nx729j/nx729j.dtb'
        dtb_tool = base / 'tree/scripts/build-nx729j-dtb.py'
        subprocess.run([sys.executable, str(dtb_tool)], cwd=base / 'tree',
                       env=dict(env, UNIXNU_UEFI=str(uefi)), check=True)
        if not dtb.is_file():
            raise SystemExit('NX729J handoff DTB was not generated')

        state(f'Packaging {TAG} boot image', kernel_sha256=sha(kernel_path), payload_sha256=sha(payload_image))
        subprocess.run([sys.executable, str(DEVICE / 'scripts/build-nx729j-embedded-entry.py'),
                        '--core', str(CORE), '--uefi', str(uefi), '--entry', str(payload_dir),
                        '--payload', str(payload_image), '--manifest', str(payload_manifest),
                        '--dtb', str(dtb), '--output', str(PACKAGE), '--revision', TAG[1:],
                        '--image-prefix', 'nx729j-ios27-entry', '--os', PROFILE,
                        '--fd-sha256', fd_sha256], env=env, check=True)
        image = PACKAGE / f'nx729j-ios27-entry-{TAG[1:]}.img'
        if not image.is_file():
            raise SystemExit('boot image was not produced')
        manifest = json.loads((PACKAGE / 'manifest.json').read_text())
        if manifest.get('fd_sha256') != fd_sha256:
            raise SystemExit('manifest firmware hash mismatch')
        if manifest.get('payload_sha256') != sha(payload_image):
            raise SystemExit('manifest payload hash mismatch')
        if manifest.get('kernel_sha256') != sha(kernel_path):
            raise SystemExit('manifest kernel hash mismatch')
        if manifest.get('image_sha256') != sha(image):
            raise SystemExit('manifest image hash mismatch')
        if not (image.stat().st_size <= 96 * 1024 * 1024):
            raise SystemExit(f'boot image too large: {image.stat().st_size}')
        state(f'READY: {TAG} packaged; not flashed',
               kernel_sha256=sha(kernel_path), prelink_missing=missing, prelink_stubbed=stubbed,
                cpu_page_size=int(pagesize), gpu_page_size=4096,
                native_metal_revision=runtime_report['native_metal_source']['revision'],
              native_segments=segs, image=str(image), image_sha256=manifest['image_sha256'],
              payload_sha256=manifest['payload_sha256'], kernel_args=line,
              runtime={'torch_cdhash': runtime_report['torch']['cdhash'],
                       'helper_cdhash': runtime_report['helper']['cdhash'],
                       'appsync_cdhash': runtime_report['appsync']['cdhash'],
                       'audio_hal_cdhash': runtime_report['audio_hal']['cdhash'],
                       'launchd_cdhash': runtime_report['launchd_cache']['cdhash'],
                       'cellular_agent_cdhash': runtime_report['cellular_agent']['cdhash'],
                       'addon_sha256': runtime_report['files']['gpuaddon.bin'],
                       'trust_sha256': runtime_report['files']['owner-trust.bundle'],
                       'added': runtime_report['added_addon_entries']},
              data_seed_preserved=True, rollback_images_preserved=True, phone_touched=False)
    except BaseException as exc:
        state(f'FAILED: {TAG} build/package stopped; phone unchanged', error=str(exc))
        traceback.print_exc()
        raise
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
