#!/usr/bin/env python3
"""Compile the NX729J cellular/IPA kernel glue with the kernel's own ARM64 compile records.

Uses the existing iPadOS 27 tree compile records for arm64e-kernel flags; no link, image build,
flash or phone access.  This is a compile-only check (host x86_64 Mac cross-compiling arm64e).
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'
CORE = ROOT.parent / 'UniXNU-core-sheng-baseline'
TREE = CORE / 'out/nx729j/ipados-27.0.1-24A446/nx729j_ipados27/tree'
BASEBAND = CORE / 'drivers/QcomBaseband'


def record_for(name):
    matches = sorted((TREE / 'build/xnu/ios-obj').glob('**/' + name))
    if len(matches) != 1:
        raise SystemExit(f'Expected one {name} compile record under {TREE}, found {len(matches)}')
    return json.loads(matches[0].read_text().strip().rstrip(','))


def compile_with(record, src, dst, extra, is_cpp):
    argv, raw, i = [], record['arguments'], 0
    while i < len(raw):
        value = raw[i]
        if value == record['file']:
            argv.append(str(src))
        elif value in ('-o', '-MF', '-MT', '-MJ'):
            if value == '-o':
                argv += ['-o', str(dst)]
            i += 1
        elif value == '-Xclang' and i + 1 < len(raw) and raw[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            argv.append(value)
        i += 1
    if is_cpp:
        argv += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier',
                 '-Wno-c99-designator', '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
                 '-I', str(TREE / '.cache/xnu-work/osfmk'), '-I', str(PACKAGE)]
    else:
        argv += ['-Wall', '-Wextra', '-Werror', '-mgeneral-regs-only',
                 '-I', str(TREE / '.cache/xnu-work/osfmk'), '-I', str(PACKAGE)]
    argv += list(extra)
    result = subprocess.run(argv, cwd=record['directory'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        raise SystemExit(f'compile failed: {src.name}\n{result.stdout[-8000:]}')
    print(f'PASS compile {src.name} -> {dst.name}')


def main():
    if not TREE.is_dir():
        raise SystemExit(f'kernel build tree missing: {TREE}')
    cpp_record = record_for('IOPlatformExpert.cpo.json')
    c_record = record_for('kern_exec.o.json')
    baseband_include = ['-I', str(BASEBAND / 'baseband')] if (BASEBAND / 'baseband').is_dir() else []
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        for name in ('Nx729jCellular.c', 'Nx729jIpaCore.c', 'Nx729jIpaModem.c'):
            compile_with(c_record, PACKAGE / name, out / (Path(name).stem + '.o'),
                         baseband_include, False)
        compile_with(cpp_record, PACKAGE / 'Nx729jCellularKernel.cpp', out / 'Nx729jCellularKernel.o',
                     [*baseband_include, '-Wno-missing-field-initializers', '-Wno-shadow'], True)
        compile_with(cpp_record, PACKAGE / 'AdspProbe.cpp', out / 'AdspProbe.o', [], True)
        compile_with(cpp_record, PACKAGE / 'LegacyDisplayProbe.cpp', out / 'LegacyDisplayProbe.o', [], True)
    print('PASS NX729J cellular/IPA kernel compile check (arm64e object compile only; link/hardware unqualified)')


if __name__ == '__main__':
    main()
