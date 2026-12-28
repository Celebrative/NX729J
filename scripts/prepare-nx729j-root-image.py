#!/usr/bin/env python3
"""Stage the unchanged 24A446 OS images and signed root tables for NX729J."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import sys
import time


EXPECTED_BYTES = 11654176243
EXPECTED_SHA256 = 'fa93b653cc03c80ee5009302545479cb3b0f7bbaaa43f43a25e70cc328575b7a'


def checked_sha256(path):
    digest = hashlib.sha256()
    with path.open('rb') as source:
        for chunk in iter(lambda: source.read(8 << 20), b''):
            digest.update(chunk)
    return digest.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--workspace', type=Path, required=True)
    parser.add_argument('--wait-pid', type=int)
    args = parser.parse_args()
    root = args.workspace.resolve()
    ipsw_path = root / 'work/ipados27-source/iPad17_27.0.1_24A446_Restore.ipsw'
    if args.wait_pid:
        while True:
            try:
                subprocess.run(['kill', '-0', str(args.wait_pid)], check=True, capture_output=True)
            except subprocess.CalledProcessError:
                break
            time.sleep(20)
    if ipsw_path.stat().st_size != EXPECTED_BYTES:
        raise RuntimeError(f'IPSW incomplete: {ipsw_path.stat().st_size}/{EXPECTED_BYTES} bytes')
    if checked_sha256(ipsw_path) != EXPECTED_SHA256:
        raise RuntimeError('IPSW differs from the pinned 24A446 SHA-256')
    print('24A446 IPSW size and SHA-256 verified', flush=True)

    core_scripts = root / 'work/UniXNU-sheng-reference/scripts'
    sys.path.insert(0, str(core_scripts))
    from unixnu.cli import parser as unixnu_parser
    from unixnu.config import Context
    from unixnu.ipsw import Ipsw

    device = root / 'work/device-current'
    argv = ['build', 'userdata', '-D', str(device), '--os', '27', '--ipsw', str(ipsw_path)]
    context = Context(unixnu_parser().parse_args(argv))
    source = Ipsw(context)
    os_dmg = source.disk_image('OS')
    systemos_dmg = source.disk_image('Cryptex1,SystemOS')
    policy_dir = context.tree / 'scripts/policies/ipados-27.0.1-24A446'
    output_dir = root / 'work/ipados27-source/root-tables'
    subprocess.run([sys.executable, str(device / 'scripts/prepare-nx729j-root-tables.py'),
                    '--os-dmg', str(os_dmg), '--systemos-dmg', str(systemos_dmg),
                    '--policy-dir', str(policy_dir), '--output-dir', str(output_dir)], check=True)
    for name in ('OS', 'SystemOS'):
        argv.extend(['--object', f'{name}.vroot={output_dir / name / "manifest.bin"}:544'])
    print('Building the read-only OS and SystemOS userdata image', flush=True)
    subprocess.run([sys.executable, str(core_scripts.parent / 'unixnu'), *argv], check=True)
    print('NX729J root image staged; no device partition was written', flush=True)


if __name__ == '__main__':
    main()
