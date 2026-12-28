#!/usr/bin/env python3
"""Host ASan/UBSan test for package/ShengDpu9Backend.cpp."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ORG = ROOT.parent


def find_include(candidates, marker):
    for cand in candidates:
        if (cand / marker).is_file():
            return cand
    raise SystemExit(f'Missing required header {marker} in {candidates}')


def main():
    gop = find_include([
        ROOT / 'drivers/GopFramebuffer',
        ORG / 'core/drivers/GopFramebuffer',
        ORG / 'drivers/GopFramebuffer',
        ORG / 'GopFramebuffer',
        ORG / 'UniXNU/drivers/GopFramebuffer',
    ], 'NativeDpuBackend.h')
    sm_candidates = [
        ROOT / 'kits/Sm8550Platform',
        ORG / 'kits/Sm8550Platform',
        ORG / 'UniXNU-sm8550-common/kits/Sm8550Platform',
        ORG / 'UniXNU/kits/Sm8550Platform',
    ]
    # In the isolated full-merge workspace, locate a fetched sm8550 feed that carries
    # the srcSplit-aware allocator used by ShengDpu9Backend.cpp.
    workspace = next((p for p in ROOT.parents if (p / 'work/ios27-source').is_dir()), ORG)
    sm_candidates += sorted(
        p.parent.parent
        for p in workspace.glob('out/nx729j-ios27-r*-build/unixnu/feeds/UniXNU-sm8550-common-*/kits/Sm8550Platform/dpu/Sm8550Dpu9Planes.h')
        if 'bool srcSplit' in p.read_text(errors='replace')
    )
    sm8550 = find_include(sm_candidates, 'dpu/Sm8550Dpu9Catalog.h')
    if 'bool srcSplit' not in (sm8550 / 'dpu/Sm8550Dpu9Planes.h').read_text(errors='replace'):
        raise SystemExit(f'Sm8550Platform feed lacks srcSplit-aware DPU allocator: {sm8550}')

    with tempfile.TemporaryDirectory(prefix='sheng-dpu9-') as td:
        exe = Path(td) / 'sheng_dpu9_backend_host'
        subprocess.run([
            'clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
            '-O1', '-g', '-fsanitize=address,undefined',
            '-I', str(gop),
            '-I', str(sm8550),
            str(ROOT / 'package/tests/sheng_dpu9_backend_host.cpp'),
            '-o', str(exe),
        ], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    sys.exit(main())
