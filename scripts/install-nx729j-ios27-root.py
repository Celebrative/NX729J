#!/usr/bin/env python3
"""Prepare the iOS 27.0.1 (24A446) root image and write it to the NX729J unixnu partition.

Dry-run by default. The IPSW is read locally; OS (043-70165-666.dmg.aea) and
SystemOS (043-69419-713.dmg.aea) are decrypted with macOS aea plus the ipsw
tool, their block tables are rebuilt from the signed policies in this repo,
and --write streams the result to /dev/block/by-name/unixnu through adb.

Requires a prepared NX729J partition layout with at least 80 GiB of unixnu
space and an existing valid SHNGROOT manifest plus SHNGDATA store header on
unixnu (verified before any write). Never touches boot_a, boot_b, abl_*,
userdata, or any other partition.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

PROFILE = 'ios-27.0.1-24A446-iphone16pro'
MEMBERS = {
    'OS': '043-70165-666.dmg.aea',
    'SystemOS': '043-69419-713.dmg.aea',
}


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as source:
        for chunk in iter(lambda: source.read(8 << 20), b''):
            digest.update(chunk)
    return digest.hexdigest()


def run(command: list[str]) -> None:
    print('+', ' '.join(map(str, command)), flush=True)
    subprocess.run(list(map(str, command)), check=True)


def extract_member(archive: zipfile.ZipFile, suffix: str, destination: Path) -> Path:
    name = next((item for item in archive.namelist() if item.endswith(suffix)), None)
    if name is None:
        raise SystemExit(f'IPSW does not contain {suffix}')
    destination.parent.mkdir(parents=True, exist_ok=True)
    partial = destination.with_suffix(destination.suffix + '.partial')
    print(f'extracting {name} -> {destination}', flush=True)
    with archive.open(name) as source, partial.open('wb') as target:
        shutil.copyfileobj(source, target, length=8 << 20)
    if partial.stat().st_size <= 0:
        partial.unlink(missing_ok=True)
        raise SystemExit(f'empty extraction of {name}')
    partial.replace(destination)
    return destination


def decrypt_aea(aea: Path, plain: Path, expected_sha256: str) -> Path:
    if plain.is_file() and plain.stat().st_size > 0 and sha256(plain) == expected_sha256:
        print(f'cached decrypted image ok: {plain}', flush=True)
        return plain
    ipsw = shutil.which('ipsw')
    aea_tool = shutil.which('aea') or ('/usr/bin/aea' if Path('/usr/bin/aea').is_file() else None)
    if not ipsw or not aea_tool:
        raise SystemExit('decrypting an AEA IPSW member needs macOS aea and the ipsw tool '
                         '(brew install blacktop/tap/ipsw)')
    result = subprocess.run([ipsw, 'fw', 'aea', '--key', str(aea)], capture_output=True, text=True)
    keys = [line.strip() for line in result.stdout.splitlines() if line.strip().startswith('base64:')]
    if result.returncode != 0 or len(keys) != 1:
        raise SystemExit(f'could not fetch the AEA key for {aea}: {result.stderr.strip()[-300:]}')
    partial = plain.with_suffix(plain.suffix + '.partial')
    partial.unlink(missing_ok=True)
    run([aea_tool, 'decrypt', '-i', str(aea), '-o', str(partial), '-key-value', keys[0]])
    actual = sha256(partial)
    if actual != expected_sha256:
        partial.unlink(missing_ok=True)
        raise SystemExit(f'{plain.name} sha256 {actual} differs from signed root policy {expected_sha256}')
    partial.replace(plain)
    return plain


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--device', type=Path, default=Path(__file__).resolve().parents[1],
                        help='NX729J device repository (default: this checkout)')
    parser.add_argument('--ipsw', type=Path, help='local iPhone17,1 iOS 27.0.1 (24A446) IPSW')
    parser.add_argument('--os-dmg', type=Path, help='already extracted raw OS DMG (skips IPSW)')
    parser.add_argument('--systemos-dmg', type=Path, help='already extracted raw SystemOS DMG (skips IPSW)')
    parser.add_argument('--policy-dir', type=Path,
                        help=f'signed root policies (default: scripts/policies/{PROFILE})')
    parser.add_argument('--out-dir', type=Path, required=True, help='working/output directory')
    parser.add_argument('--partition-bytes', type=int, default=85899345920)
    parser.add_argument('--data-gib', type=int, default=16)
    parser.add_argument('--log-reserve-mib', type=int, default=18432)
    parser.add_argument('--serial', help='adb serial (optional when exactly one device is attached)')
    parser.add_argument('--write', action='store_true', help='actually stream to unixnu (requires adb)')
    parser.add_argument('--verify-full', action='store_true', help='verify every streamed block on readback')
    args = parser.parse_args()

    device = args.device.resolve()
    policy = (args.policy_dir or (device / 'scripts/policies' / PROFILE)).resolve()
    out_dir = args.out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    for name, path in (('OS', args.os_dmg), ('SystemOS', args.systemos_dmg)):
        if path and not path.is_file():
            parser.error(f'{name} DMG not found: {path}')
    if bool(args.os_dmg) != bool(args.systemos_dmg):
        parser.error('give both --os-dmg and --systemos-dmg, or use --ipsw')
    if args.os_dmg:
        os_dmg, systemos_dmg = args.os_dmg.resolve(), args.systemos_dmg.resolve()
    else:
        if not args.ipsw or not args.ipsw.is_file():
            parser.error('pass --ipsw /path/to/iPhone17,1_27.0.1_24A446_Restore.ipsw')
        cache = out_dir / 'ipsw-cache'
        cache.mkdir(parents=True, exist_ok=True)
        expected = {}
        for name in ('OS', 'SystemOS'):
            record = json.loads((policy / name / 'verification.json').read_text())
            expected[name] = record['image_sha256']
        with zipfile.ZipFile(args.ipsw) as archive:
            os_aea = extract_member(archive, MEMBERS['OS'], cache / MEMBERS['OS'])
            systemos_aea = extract_member(archive, MEMBERS['SystemOS'], cache / MEMBERS['SystemOS'])
        os_dmg = decrypt_aea(os_aea, cache / 'OS.dmg', expected['OS'])
        systemos_dmg = decrypt_aea(systemos_aea, cache / 'SystemOS.dmg', expected['SystemOS'])

    tables = out_dir / 'root-tables'
    run([sys.executable, str(device / 'scripts/prepare-nx729j-root-tables.py'),
         '--os-dmg', str(os_dmg), '--systemos-dmg', str(systemos_dmg),
         '--policy-dir', str(policy), '--output-dir', str(tables)])
    update = [sys.executable, str(device / 'scripts/update-nx729j-unixnu-root.py'),
              '--os-dmg', str(os_dmg), '--systemos-dmg', str(systemos_dmg),
              '--os-manifest', str(tables / 'OS/manifest.bin'),
              '--systemos-manifest', str(tables / 'SystemOS/manifest.bin'),
              '--policy-dir', str(policy),
              '--partition-bytes', str(args.partition_bytes),
              '--data-gib', str(args.data_gib),
              '--log-reserve-mib', str(args.log_reserve_mib),
              '--out-dir', str(out_dir / 'root')]
    if args.write:
        update.append('--write')
        if args.serial:
            update += ['--device', args.serial]
        if args.verify_full:
            update.append('--verify-full')
    run(update)


if __name__ == '__main__':
    main()
