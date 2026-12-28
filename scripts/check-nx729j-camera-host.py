#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copyright (c) 2026, UniXNU contributors. All rights reserved.
"""Host checks for NX729J camera/ISP board adaptation facts (Nx729jCameraResources.h / Nx729jCameraBoard.c).

Compiles the portable board module and host test strictly (ASan/UBSan) and cross-checks every sensor resource,
CSI/CCI endpoint, TLMM pin, PM8010 rail, camera block, SMMU stream and ICP firmware fact against
package/firmware/nx729j.dts. Host checks do not establish that any camera/ISP hardware works."""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
SOURCE = ROOT / 'package'
DTS = ROOT / 'package/firmware/nx729j.dts'
STRICT = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-Wshadow', '-Wconversion', '-Wno-sign-conversion', '-Wcast-qual',
          '-Wstrict-prototypes', '-Wmissing-prototypes', '-O2']
SANITIZE = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']


def run(command):
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode:
        sys.stdout.write(result.stdout + result.stderr)
        raise SystemExit('FAIL: ' + ' '.join(map(str, command)))
    return result.stdout


def node_body(text, name, indent='\t\t\t'):
    marker = name + ' {'
    start = text.find(marker)
    if start < 0:
        raise SystemExit(f'FAIL dts: missing node {name}')
    body_start = start + len(marker)
    end = text.find('\n' + indent + '};', body_start)
    if end < 0:
        raise SystemExit(f'FAIL dts: unterminated node {name}')
    return text[body_start:end]


def props(body):
    out = {}
    for line in body.splitlines():
        m = re.match(r'\s*([\w,#-]+) = (.*);$', line)
        if m:
            out[m.group(1)] = m.group(2)
    return out


def int_cells(value):
    if not value.startswith('<') or not value.endswith('>'):
        raise ValueError(value)
    return [int(x, 0) for x in value[1:-1].split()]


def check_dts():
    text = DTS.read_text()
    block_expect = {
        'qcom,kalama-camcc-v2': [('clock-controller@ade0000', 'reg = <0xade0000 0x20000>;', 'compatible = "qcom,kalama-camcc-v2\\0syscon";')],
    }
    for node, needles in [
        ('clock-controller@ade0000', ['compatible = "qcom,kalama-camcc-v2\\0syscon";', 'reg = <0xade0000 0x20000>;', 'phandle = <0x2c>;']),
        ('qcom,cam-cpas@ac13000', ['reg = <0xac13000 0x1000 0xac19000 0xa080 0xbbf0000 0x1f00>;', 'interrupts = <0x00 0x1cb 0x01>;']),
        ('apps-smmu@15000000', ['reg = <0x15000000 0x100000>;', 'phandle = <0x3d>;']),
        ('msm_cam_smmu_ife', ['iommus = <0x3d 0x800 0x20>;']),
        ('msm_cam_smmu_jpeg', ['iommus = <0x3d 0x18a0 0x00>;']),
        ('msm_cam_smmu_icp', ['iommus = <0x3d 0x1800 0xc0 0x3d 0x1820 0x00>;']),
        ('msm_cam_smmu_cdm', ['iommus = <0x3d 0x1860 0x00>;']),
        ('camera_region@9b300000', ['reg = <0x00 0x9b300000 0x00 0x800000>;', 'phandle = <0x2de>;']),
        ('qcom,icp', ['fw_name = "CAMERA_ICP";', 'reg = <0xac01000 0x400 0xac01800 0x400 0xac04000 0x1000>;',
                      'interrupts = <0x00 0x1cf 0x01>;', 'icp-version = <0x200>;', 'memory-region = <0x2de>;']),
        ('qcom,ipe0@ac42000', ['reg = <0xac42000 0x18000>;']),
        ('qcom,bps@ac2c000', ['reg = <0xac2c000 0xb000>;']),
        ('qcom,jpegenc0@ac2a000', ['reg = <0xac2a000 0x1000 0xac19000 0xa080>;', 'interrupts = <0x00 0x174 0x01>;']),
        ('qcom,jpegdma0@ac2b000', ['reg = <0xac2b000 0x1000 0xac19000 0xa080>;', 'interrupts = <0x00 0x1db 0x01>;']),
        ('qcom,cci0@ac15000', ['reg = <0xac15000 0x1000>;', 'interrupts = <0x00 0x1aa 0x01>;']),
        ('qcom,cci1@ac16000', ['reg = <0xac16000 0x1000>;', 'interrupts = <0x00 0x1ab 0x01>;']),
        ('qcom,cci2@ac17000', ['reg = <0xac17000 0x1000>;', 'interrupts = <0x00 0x1ac 0x01>;']),
        ('qcom,csid0@acb7000', ['reg = <0xacb7000 0xd00 0xacb6000 0x1000>;', 'interrupts = <0x00 0x259 0x01>;']),
        ('qcom,csid1@acb9000', ['reg = <0xacb9000 0xd00 0xacb6000 0x1000>;', 'interrupts = <0x00 0x25b 0x01>;']),
        ('qcom,csid2@acbb000', ['reg = <0xacbb000 0xd00 0xacb6000 0x1000>;', 'interrupts = <0x00 0x1af 0x01>;']),
        ('qcom,ife0@ac62000', ['reg = <0xac62000 0xf000 0xac19000 0xa080>;', 'interrupts = <0x00 0x25a 0x01>;']),
        ('qcom,ife1@ac71000', ['reg = <0xac71000 0xf000 0xac19000 0xa080>;', 'interrupts = <0x00 0x25c 0x01>;']),
        ('qcom,ife2@ac80000', ['reg = <0xac80000 0xf000 0xac19000 0xa080>;', 'interrupts = <0x00 0x2b0 0x01>;']),
    ]:
        body = node_body(text, node)
        for needle in needles:
            if needle not in body:
                raise SystemExit(f'FAIL dts: {node} missing {needle}')
    # CSIPHY 0..7: base at 0xace4000 + 0x2000*i and IRQ values recorded in Nx729jCameraBoard.c.
    csiphy_irqs = [0x1dd, 0x1de, 0x1df, 0x1c0, 0x07a, 0x059, 0x116, 0x115]
    for i, irq in enumerate(csiphy_irqs):
        addr = 0x0ace4000 + 0x2000 * i
        name = f'qcom,csiphy{i}@{addr:x}'
        body = node_body(text, name)
        if f'reg = <0x{addr:x} 0x2000>;' not in body or f'interrupts = <0x00 0x{irq:x} 0x01>;' not in body:
            raise SystemExit(f'FAIL dts: {name} reg/irq mismatch')
        if f'cell-index = <0x0{i}>;' not in body:
            raise SystemExit(f'FAIL dts: {name} cell-index mismatch')
    # PM8010M rails l1..l7: regulator names and min/max/init voltages.
    rails = {
        'l1': (0xe09c0, 0x101d00, 0xe09c0), 'l2': (0x101d00, 0x124f80, 0x101d00),
        'l3': (0x2ab980, 0x2ab980, 0x2ab980), 'l4': (0x1b7740, 0x2ab980, 0x1b7740),
        'l5': (0x1b7740, 0x1b7740, 0x1b7740), 'l6': (0x2ab980, 0x2ab980, 0x2ab980),
        'l7': (0x2ab980, 0x2c4fc0, 0x2ab980),
    }
    for suffix, (lo, hi, init) in rails.items():
        body = node_body(text, f'regulator-pm8010m-{suffix}', indent='\t\t\t\t\t')
        for needle in (f'regulator-name = "pm8010m_{suffix}";', f'regulator-min-microvolt = <0x{lo:x}>;',
                       f'regulator-max-microvolt = <0x{hi:x}>;', f'qcom,init-voltage = <0x{init:x}>;'):
            if needle not in body:
                raise SystemExit(f'FAIL dts: pm8010m_{suffix} missing {needle}')
    # Sensor nodes: cell-index, csiphy, cci-master, clocks, gpios, regulator names/voltages, flash/eeprom/actuator.
    expected = {
        0: dict(csiphy=2, cci=0, master=1, clk=0x63, rate=0x124f800, gpios=[102, 118, 66], rails=['cam_vio', 'cam_vdig', 'cam_vaf', 'cam_clk'],
                volts=[0x1b7740, 0xe09c0, 0x2c4fc0, 0], flash='<0x6c4>', eeprom=True, actuator=True),
        1: dict(csiphy=4, cci=1, master=0, clk=0x67, rate=0x16e3600, gpios=[104, 120, 64, 65], rails=['cam_vio', 'cam_clk'],
                volts=[0x1b7740, 0], flash=None, eeprom=True, actuator=False),
        2: dict(csiphy=1, cci=0, master=0, clk=0x61, rate=0x124f800, gpios=[101, 117, 70, 67], rails=['cam_vio', 'cam_vdig', 'cam_clk'],
                volts=[0x1b7740, 0x124f80, 0], flash=None, eeprom=True, actuator=False),
        3: dict(csiphy=0, cci=0, master=0, clk=0x5f, rate=0x16e3600, gpios=[100, 116, 69], rails=['cam_vio', 'cam_vdig', 'cam_vana', 'cam_clk'],
                volts=[0x1b7740, 0x1b7740, 0x2ab980, 0], flash=None, eeprom=False, actuator=False),
    }
    cci_pos = [text.index(f'qcom,cci{i}@') for i in range(3)] + [text.index('qcom,cam_smmu')]
    for cell, exp in expected.items():
        start = text.index(f'qcom,cam-sensor{cell} {{')
        if not (cci_pos[exp['cci']] < start < cci_pos[exp['cci'] + 1]):
            raise SystemExit(f'FAIL dts: cam-sensor{cell} is not under cci{exp["cci"]}')
        body = node_body(text, f'qcom,cam-sensor{cell}')
        p = props(body)
        if int_cells(p['cell-index']) != [cell] or int_cells(p['csiphy-sd-index']) != [exp['csiphy']] or int_cells(p['cci-master']) != [exp['master']]:
            raise SystemExit(f'FAIL dts: cam-sensor{cell} index/csiphy/cci mismatch')
        if int_cells(p['clocks']) != [0x2c, exp['clk']] or int_cells(p['clock-rates']) != [exp['rate']]:
            raise SystemExit(f'FAIL dts: cam-sensor{cell} clock mismatch')
        gpio_cells = int_cells(p['gpios'])
        if gpio_cells[0::3] != [0x88] * len(exp['gpios']) or gpio_cells[1::3] != exp['gpios']:
            raise SystemExit(f'FAIL dts: cam-sensor{cell} GPIO mismatch')
        names = p['regulator-names'].strip('"').split('\\0')
        if names != exp['rails']:
            raise SystemExit(f'FAIL dts: cam-sensor{cell} regulator names {names} != {exp["rails"]}')
        if int_cells(p['rgltr-min-voltage']) != exp['volts'] or int_cells(p['rgltr-max-voltage']) != exp['volts']:
            raise SystemExit(f'FAIL dts: cam-sensor{cell} regulator voltages mismatch')
        if (p.get('led-flash-src') != exp['flash']) or (p.get('eeprom-src') is not None) != exp['eeprom'] or (p.get('actuator-src') is not None) != exp['actuator']:
            raise SystemExit(f'FAIL dts: cam-sensor{cell} flash/eeprom/actuator mismatch')
    print('PASS dts: NX729J camera blocks, 8 CSIPHY, 3 CCI, 3 CSID/IFE, ICP firmware facts, 7 PM8010 rails and 4 sensors match')


def main():
    cc = os.environ.get('CC', 'cc')
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        run([cc, *STRICT, '-I', str(SOURCE), '-c', str(SOURCE / 'Nx729jCameraBoard.c'), '-o', str(tmp / 'Nx729jCameraBoard.o')])
        print('PASS strict compile: Nx729jCameraBoard.c (-Wconversion -Wshadow -Wmissing-prototypes)')
        exe = tmp / 'camera-tests'
        run([cc, *SANITIZE, '-I', str(SOURCE), str(SOURCE / 'Nx729jCameraBoard.c'), str(SOURCE / 'Nx729jCameraHostTests.c'), '-o', str(exe)])
        print(run([str(exe)]).strip())
    check_dts()
    print('PASS NX729J camera board-facts host checks')
    return 0


if __name__ == '__main__':
    sys.exit(main())
