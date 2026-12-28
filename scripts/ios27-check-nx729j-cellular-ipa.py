#!/usr/bin/env python3
"""Host tests of the NX729J SM8550 IPA v5.5/QRTR board bridge (host model only).

Compiles package/Nx729jIpaModem.c with synthetic IPA/GSI registers, DMA, SPI
attachment, SMP2P setup-ready and a fake QRTR link under ASan/UBSan.  No phone,
partition, kernel or image access.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'
SOURCES = [
    'Nx729jIpaModemTests.c',
    'Nx729jIpaModem.c',
    'Nx729jIpaCore.c',
    'QcomMdt.c',
    'QcomQrtr.c',
    'QcomSmp2p.c',
]


def main():
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / 'nx729j-ipa-modem-host'
        command = ['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                   '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                   '-I', str(PACKAGE), *[str(PACKAGE / s) for s in SOURCES], '-o', str(exe)]
        subprocess.run(command, check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stdout.write(result.stdout)
    sys.stderr.write(result.stderr)
    if result.returncode or not result.stdout.startswith('PASS'):
        sys.exit(1)
    print('PASS NX729J IPA modem bridge host checks (model only; hardware unqualified)')


if __name__ == '__main__':
    main()
