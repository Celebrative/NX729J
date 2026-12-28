#!/usr/bin/env python3
"""Host ASan/UBSan test of the NX729J RMTFS QMI service (package/Nx729jRmtfsTests.c)."""
from pathlib import Path
import subprocess
import tempfile

PACKAGE = Path(__file__).resolve().parents[1] / 'package'
with tempfile.TemporaryDirectory(prefix='nx729j-rmtfs-host-') as tmp:
    exe = Path(tmp) / 'rmtfs_host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-I', str(PACKAGE), str(PACKAGE / 'Nx729jRmtfsTests.c'), str(PACKAGE / 'Nx729jRmtfs.c'),
                    '-o', str(exe)], check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True)
print(result.stdout.strip())
if result.returncode or not result.stdout.startswith('PASS'):
    raise SystemExit(1)
