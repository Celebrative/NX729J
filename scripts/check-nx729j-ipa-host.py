#!/usr/bin/env python3
"""Host tests of the NX729J SM8550 IPA v5.5 configuration/GSI/QMI foundation.

Compiles package/Nx729jIpaHostTests.c and package/Nx729jIpaCore.c standalone with
ASan/UBSan against synthetic register/memory fixtures.  No hardware access.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'
SOURCES = ['Nx729jIpaHostTests.c', 'Nx729jIpaCore.c']

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'nx729j-ipa-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined',
                    *[str(PACKAGE / s) for s in SOURCES], '-o', str(exe)], check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True)
sys.stderr.write(result.stderr)
out = result.stdout.strip()
print(out)
if 'FAIL' in out:
    sys.exit(1)
sys.exit(0 if result.returncode == 0 and out.startswith('PASS') else 1)
