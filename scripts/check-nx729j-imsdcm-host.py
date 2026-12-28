#!/usr/bin/env python3
"""Host ASan/UBSan tests for the NX729J owner IMSDCM bearer (Nx729jImsDcm.c),
the reconstructed QcomModemWdsSession.h state machine and QcomQrtr local-only ports.
Model only: no phone, kernel image or hardware access."""
from pathlib import Path
import subprocess
import tempfile

PKG = Path(__file__).resolve().parents[1] / 'package'
SOURCES = ['tests/imsdcm_host.c', 'Nx729jImsDcm.c', 'QcomQrtr.c']

with tempfile.TemporaryDirectory(prefix='nx729j-imsdcm-host-') as tmp:
    exe = Path(tmp) / 'imsdcm_host'
    cmd = ['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
           '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
           '-I', str(PKG), *[str(PKG / s) for s in SOURCES], '-o', str(exe)]
    subprocess.run(cmd, check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True)
print(result.stdout.strip())
if result.returncode or not result.stdout.startswith('PASS'):
    raise SystemExit(1)
