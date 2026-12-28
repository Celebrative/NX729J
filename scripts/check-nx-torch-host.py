#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copyright (c) 2026, UniXNU contributors. All rights reserved.
"""NX729J PaganiTorch host checks: the portable sources compiled strictly, each test with ASan/UBSan and -Werror, the 24A446 plug-in
fixture, the boot-argument documentation, the NX729J devicetree facts and (optionally) the arm64e plug-in build.

  check-nx-torch-host.py [--dts PATH] [--plugin-build]

Host checks do not establish that the LED lights on the device."""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
SOURCE = ROOT / 'package/PaganiTorch'
DTS = ROOT / 'package/firmware/nx729j.dts'
CORE = ['TorchSpmi.c', 'TorchCore.c', 'TorchIos.c']
TESTS = {
    'spmi': ['Test/spmi.c', 'TorchSpmi.c'],
    'core': ['Test/core.c', 'TorchCore.c', 'TorchSpmi.c'],
    'ios': ['Test/ios.c', 'TorchIos.c'],
    'nx_board': ['Test/nx_board.c'],
}
STRICT = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-Wshadow', '-Wconversion', '-Wno-sign-conversion', '-Wcast-qual',
          '-Wstrict-prototypes', '-Wmissing-prototypes', '-O2']
SANITIZE = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
OBJC = ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-objc-method-access', '-fno-objc-arc', '-O1', '-g',
        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-DPAGANI_TORCH_PLUGIN_HOST', '-framework', 'Foundation',
        '-framework', 'CoreFoundation', '-lobjc', '-Wl,-export_dynamic']


def run(command, **kwargs):
    result = subprocess.run(command, capture_output=True, text=True, **kwargs)
    if result.returncode:
        sys.stdout.write(result.stdout + result.stderr)
        raise SystemExit(f'FAIL: {" ".join(map(str, command))}')
    return result.stdout


def check_arguments():
    read = set(re.findall(r'argument\("(pagani-[a-z0-9-]+)"', (SOURCE / 'PaganiTorch.cpp').read_text()))
    if 'pagani-torch' not in read or len(read) < 5:
        raise SystemExit(f'FAIL args: the boot argument reads were not found in PaganiTorch.cpp ({sorted(read)})')
    readme = (SOURCE / 'README.md').read_text().split('## Boot arguments', 1)[-1].split('\n## ', 1)[0]
    header = (SOURCE / 'PaganiTorch.h').read_text().split('#ifndef', 1)[0]
    problems = []
    for where, text in (('README.md', readme), ('PaganiTorch.h', header)):
        named = set(re.findall(r'(?<![a-z-])(pagani-torch(?:-[a-z]+)*)', text))
        problems += [f'{name} is read but not in {where}' for name in sorted(read - named)]
        problems += [f'{where} names {name}, which is not read' for name in sorted(named - read)]
    if problems:
        raise SystemExit('FAIL args:\n  ' + '\n  '.join(problems))
    print(f'PASS args: {len(read)} boot arguments read, each in README.md and PaganiTorch.h')


def check_ios27_registration():
    """Guard the 24A446 cameracaptured registration path that the r8 log exposed."""
    torch_h = (SOURCE / 'TorchIos.h').read_text()
    plugin_h = (SOURCE / 'ios/TorchPlugin.h').read_text()
    kernel = (SOURCE / 'PaganiTorchIos.cpp').read_text()
    plugin = (SOURCE / 'ios/TorchPlugin.m').read_text()
    parent = re.search(r'#define\s+PGT_IOS_PARENT\s+"([^"]+)"', torch_h)
    if not parent or parent.group(1) != '/product':
        raise SystemExit(f'FAIL ios27: PGT_IOS_PARENT must be the root-relative "/product" for fromPath(path, gIODTPlane), got {parent.group(1) if parent else None!r}')
    if 'fromPath(PGT_IOS_PARENT, gIODTPlane)' not in kernel or 'IODeviceTree:/product' in kernel:
        raise SystemExit('FAIL ios27: PaganiTorchIos.cpp must resolve PGT_IOS_PARENT with gIODTPlane, without a plane prefix')
    if not all(needle in kernel for needle in ('PGT_IOS_PROCESS', 'PGT_IOS_PROCESS_IOS27',
                                               '"NativeSandboxGrantProcess"', 'PGT_IOS_PROCESS "," PGT_IOS_PROCESS_IOS27')):
        raise SystemExit('FAIL ios27: kernel half does not accept and sandbox-grant both capture-host names')
    pair = re.search(r'#define\s+PGT_PLUGIN_PROCESS_IOS27\s+"([^"]+)"', plugin_h)
    kernel_name = re.search(r'#define\s+PGT_IOS_PROCESS_IOS27\s+"([^"]+)"', torch_h)
    if not pair or not kernel_name or pair.group(1) != kernel_name.group(1) != 'cameracaptured':
        raise SystemExit('FAIL ios27: plug-in and kernel disagree on the cameracaptured process name')
    if not ('strcmp(name, PGT_PLUGIN_PROCESS_IOS27)' in plugin and 'getprogname()' in plugin and 'pgt_plugin_install' in plugin):
        raise SystemExit('FAIL ios27: plug-in constructor does not gate on getprogname()==cameracaptured')
    for needle in ('PTRenderPipeline', 'PTEffect', 'PTDisparityPostProcessing', 'PTMonocularDisparityProvider',
                   '/System/Library/PrivateFrameworks/Portrait.framework/Portrait', 'pgt_load_portrait_framework()',
                   'pgt_guard_portrait_prewarm()',
                   'FigIntelligentDistortionCorrectionProcessorV1',
                   '/System/Library/VideoProcessors/IntelligentDistortionCorrectionV1.bundle/IntelligentDistortionCorrectionV1',
                   'pgt_load_video_processor_framework()', 'pgt_guard_video_processor_prewarm()',
                   '"prewarm", "compilerShaders"',
                   'BWCoreImageFilterRenderer', 'prewarmCoreImageSDOFRenderingFilter',
                   'CIDepthBlurEffect', 'pgt_guard_coreimage_prewarm()',
                   'BWRedEyeReductionController', 'class_getClassMethod(redEye, sel_registerName("prewarm"))',
                   'CIDualRedEyeRepairSession', 'class_getInstanceMethod(dualRedEye, sel_registerName("prewarm"))',
                   'CVAVideoPipelineLibrary', 'prewarmScaler:device:commandBuffer:',
                   'CVAFilterMaskedVariableBlur', 'prewarmGaussianPyramid:device:commandBuffer:',
                   'FigMatting', 'prewarmWithTuningParameters:', '_prewarmMPSKernels',
                   '/System/Library/VideoProcessors/MattingV2.bundle/MattingV2',
                   'pgt_load_matting_framework()', 'pgt_guard_matting_prewarm()'):
        if needle not in plugin:
            raise SystemExit(f'FAIL ios27: prewarm guard is missing {needle}')
    if 'rc == 0 &&' in plugin:
        raise SystemExit('FAIL ios27: prewarm guards must not be gated on pgt_plugin_install() success')
    patch = ROOT / 'patches/xnu-12377/zzzzzzzzzzz-nx-torch.patch'
    if not patch.is_file():
        patch = ROOT / 'patches/xnu/sheng-ipados27/zzzzzzzzzzz-nx-torch.patch'
    if not patch.is_file():
        raise SystemExit('FAIL ios27: missing kernel overlay patch ' + str(patch))
    text = patch.read_text()
    for needle in ('"/private/var/ngpu/mediacapture"', '"/System/Library/MediaCapture"',
                   '"/System/Library/MediaCapture/H6ISP.mediacapture"'):
        if needle not in text:
            raise SystemExit(f'FAIL ios27: overlay patch does not contain {needle}')
    build = (ROOT / 'scripts/build-nx729j-torch-plugin.py').read_text()
    install = re.search(r'^INSTALL_NAME\s*=\s*\'([^\']+)\'\s*\+\s*NAME', build, re.M)
    name = re.search(r'^NAME\s*=\s*\'([^\']+)\'', build, re.M)
    if not install or not name or install.group(1) + name.group(1) != '/System/Library/MediaCapture/H6ISP.mediacapture':
        raise SystemExit('FAIL ios27: plug-in install name drifted from the overlay target H6ISP.mediacapture')
    print('PASS ios27: plane-relative /product path, dual capture-host names, sandbox grant, overlay and install name agree')


def check_dts(path):
    if not path.is_file():
        print('skip dts: no NX729J devicetree')
        return
    text = path.read_text()
    facts = {
        'spmi reg': 'reg = <0xc42d000 0x4000 0xc400000 0x3000 0xc500000 0x400000 0xc440000 0x80000 0xc4c0000 0x10000>',
        'spmi ee 0': 'qcom,ee = <0x00>;',
        'flash module': 'qcom,flash_led@ee00',
        'flash compatible': 'compatible = "qcom,pm8350c-flash-led";',
        'flash reg': 'reg = <0xee00>;',
        'main camera flash1': 'torch-source = <0x5d6 0x5d9>;',
        'led mask': 'qcom,led-mask = <0x09>;',
        'main sensor uses flash1': 'led-flash-src = <0x6c4>;',
        'flash1 phandle': 'phandle = <0x6c4>;',
        'torch_0 max 500': 'qcom,max-current-ma = <0x1f4>;',
        'ires 12.5mA': 'qcom,ires-ua = <0x30d4>;',
    }
    missing = [name for name, needle in facts.items() if needle not in text]
    if missing:
        raise SystemExit('FAIL dts: missing NX729J flash facts: ' + ', '.join(missing))
    # Confirm camera-flash1 is the main qcom,cam-sensor0 flash source and torch_0/torch_3 are channels 0 and 3.
    block = text[text.index('qcom,flash_led@ee00'):text.index('qcom,fan@ef00')]
    for label, ch in (('led:torch_0', 0), ('led:torch_3', 3)):
        node = block[block.index(label):]
        node = node[:node.index('};')]
        if f'qcom,id = <0x0{ch}>;' not in node or 'qcom,max-current-ma = <0x1f4>;' not in node:
            raise SystemExit(f'FAIL dts: {label} is not channel {ch} at 500 mA')
    print(f'PASS dts: {len(facts)} NX729J flash facts match PaganiTorchBoard.h')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--dts', type=Path, default=DTS)
    parser.add_argument('--plugin-build', action='store_true')
    args = parser.parse_args()
    cc = os.environ.get('CC', 'cc')
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name in CORE:
            run([cc, *STRICT, '-I', str(SOURCE), '-c', str(SOURCE / name), '-o', str(tmp / (name + '.o'))])
        print(f'PASS strict compile: {len(CORE)} portable sources (-Wconversion -Wshadow -Wmissing-prototypes)')
        for test, sources in TESTS.items():
            exe = tmp / test
            run([cc, *SANITIZE, '-I', str(SOURCE), *(str(SOURCE / s) for s in sources), '-o', str(exe)])
            out = run([str(exe)]).strip()
            print(out.splitlines()[-1] if out else f'{test}: no output')
        for name, define in (('plugin', []), ('plugin-no-method', ['-DNO_METHOD']),
                             ('plugin-no-key', ['-DNO_KEY', '-DPGT_PLUGIN_KEY_SYMBOL="kNoSuchSymbolAnywhere"'])):
            exe = tmp / name
            run([cc, *OBJC, *define, str(SOURCE / 'Test/plugin.m'), str(SOURCE / 'ios/TorchPlugin.m'), '-o', str(exe)])
            out = run([str(exe)]).strip()
            print(out.splitlines()[-1] if out else f'{name}: no output')
        check_arguments()
        check_ios27_registration()
        check_dts(args.dts)
        if args.plugin_build:
            out = run([sys.executable, '-B', str(ROOT / 'scripts/build-nx729j-torch-plugin.py'), '--out', str(tmp / 'plugin-out')])
            print(out.strip())
    print('PASS NX729J PaganiTorch host checks')


if __name__ == '__main__':
    main()
