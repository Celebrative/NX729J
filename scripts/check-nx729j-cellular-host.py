#!/usr/bin/env python3
"""Host tests of the NX729J SM8550 modem boot/QRTR foundation (package/Nx729jCellular*.c).

Builds with cc -Wall -Wextra -Werror and ASan/UBSan, using synthetic firmware/SMEM/cmd-db/QMP/RSC/PAS fixtures and a second
QcomGlink as the modem peer.  Model tests only: no phone, partition, kernel or image access.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'
BASELINE = ROOT.parent / 'UniXNU-core-sheng-baseline/drivers/QcomBaseband/baseband'
DTS = PACKAGE / 'firmware/nx729j.dts'
SOURCES = [
    'Nx729jCellularTests.c',
    'Nx729jCellular.c',
    'QcomMdt.c',
    'QcomSmem.c',
    'QcomSmp2p.c',
    'QcomGlink.c',
    'QcomQrtr.c',
    'QcomQmp.c',
    'QcomRpmh.c',
]


def check_dts():
    text = DTS.read_text()
    facts = {
        'modem PAS reg': 'reg = <0x4080000 0x10000>;',
        'modem PAS compatible': 'compatible = "qcom,kalama-modem-pas";',
        'modem xo clock': 'clocks = <0x37 0x00>;',
        'modem clock name': 'clock-names = "xo";',
        'modem cx supply': 'cx-supply = <0x24>;',
        'modem mx supply': 'mx-supply = <0x7e>;',
        'modem cx level': 'cx-uV-uA = <0x180 0x186a0>;',
        'modem mx level': 'mx-uV-uA = <0x140 0x186a0>;',
        'mpss region': 'reg = <0x00 0x8a800000 0x00 0x10800000>;',
        'mpss dtb region': 'reg = <0x00 0x9b000000 0x00 0x80000>;',
        'smem region': 'reg = <0x00 0x81d00000 0x00 0x200000>;',
        'smp2p modem smem': 'qcom,smem = <0x1b3 0x1ac>;',
        'glink IPCRTR': 'qcom,glink-channels = "IPCRTR";',
        'glink DS': 'qcom,glink-channels = "DS";',
        'modem intents': 'qcom,intents = <0x800 0x05 0x2000 0x03 0x4400 0x02>;',
        'ds intents': 'qcom,intents = <0x4000 0x02>;',
        'ipa hw ver': 'qcom,ipa-hw-ver = <0x18>;',
        'ipa reg': 'reg = <0x3e00000 0x84000 0x3e04000 0xfc000>;',
        'ipa irqs': 'interrupts = <0x00 0x28e 0x04 0x00 0x1b0 0x04>;',
        'ipa fw region': 'reg = <0x00 0x9b080000 0x00 0x10000>;',
        'ipa pas id': 'pas-ids = <0x0f>;',
        'ipa cfg offset': 'qcom,ipa-cfg-offset = <0x140000>;',
        'ipa q6 smem': 'qcom,ipa-q6-smem-size = <0xb000>;',
        'ipa smmu ap': 'iommus = <0x3d 0x4a0 0x00>;',
        'ipa smmu wlan': 'iommus = <0x3d 0x4a1 0x00>;',
        'ipa smmu uc': 'iommus = <0x3d 0x4a2 0x00>;',
        'ipa smmu 11ad': 'iommus = <0x3d 0x4a4 0x00>;',
        'tcsr mutex base': 'reg = <0x1f40000 0x20000>;',
        'aoss qmp': 'reg = <0xc300000 0x400>;',
        'ipcc': 'reg = <0x408000 0x1000>;',
        'rsc drv2': 'qcom,tcs-offset = <0xd00>;',
        'cmd-db': 'compatible = "qcom,cmd-db";',
        'modem wdog irq': '0x01 0x00 0x108 0x01',
    }
    missing = [name for name, needle in facts.items() if needle not in text]
    if missing:
        raise SystemExit('FAIL dts: missing NX729J facts: ' + ', '.join(missing))
    print(f'PASS dts: {len(facts)} NX729J modem/transport facts match nx729j.dts')


def main():
    cc = 'cc'
    include = ['-I', str(PACKAGE)]
    if BASELINE.is_dir():
        include += ['-I', str(BASELINE)]
    else:
        print(f'note: {BASELINE} not present; Nx729jCellular.c uses its standalone QcomBaseband prototype guard')
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / 'nx729j-cellular-host'
        command = [cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                   '-fno-sanitize-recover=all', *include, *[str(PACKAGE / source) for source in SOURCES], '-o', str(exe)]
        subprocess.run(command, check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stdout.write(result.stdout)
    sys.stderr.write(result.stderr)
    check_dts()
    if result.returncode or not result.stdout.startswith('PASS'):
        sys.exit(1)
    print('PASS NX729J cellular host checks (model only; hardware unqualified)')


if __name__ == '__main__':
    main()
