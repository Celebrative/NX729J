#!/usr/bin/env python3
"""Host tests of the NX729J ipa_fws PAS firmware loader (Nx729jIpaFirmware.inc
compiled through Nx729jIpaModem.c).  Synthetic MDT/DMA/SCM/mapping fixtures;
no phone, partition, kernel or image access."""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'
DTS = PACKAGE / 'firmware/nx729j.dts'
SOURCES = [
    'Nx729jIpaFirmwareTests.c',
    'Nx729jIpaModem.c',
    'Nx729jIpaCore.c',
    'QcomMdt.c',
    'QcomQrtr.c',
    'QcomSmp2p.c',
]


def check_dts():
    text = DTS.read_text()
    # Vendor ipa node: firmware-names "ipa_fws", pas-ids 0x0f, memory-regions phandle 0x2dc -> ipa_gsi_region.
    ipa = text[text.index('qcom,ipa@3e00000'):text.index('bt-qca-converged')]
    facts = {
        'ipa firmware names': 'firmware-names = "ipa_fws";',
        'ipa pas ids': 'pas-ids = <0x0f>;',
        'ipa memory-regions': 'memory-regions = <0x2dc>;',
        'ipa q6 smem': 'qcom,ipa-q6-smem-size = <0xb000>;',
        'ipa smmu additional': 'qcom,additional-mapping = <0x146a8000 0x146a8000 0x2000>;',
    }
    missing = [name for name, needle in facts.items() if needle not in ipa]
    for name, needle in {'ipa_fw_region': 'ipa_fw_region@9b080000', 'ipa_gsi_region': 'ipa_gsi_region@9b090000'}.items():
        if needle not in text:
            missing.append(name)
    if missing:
        raise SystemExit('FAIL dts: missing ipa facts: ' + ', '.join(missing))
    # Confirm the phandle 0x2dc in memory-regions resolves to ipa_gsi_region (0x9b090000/0xa000).
    gsi = re.search(r'ipa_gsi_region@9b090000\s*\{(.*?)\};', text, re.S)
    fw = re.search(r'ipa_fw_region@9b080000\s*\{(.*?)\};', text, re.S)
    if not gsi or not fw:
        raise SystemExit('FAIL dts: ipa reserved-memory regions missing')
    if 'phandle = <0x2dc>;' not in gsi.group(1) or 'reg = <0x00 0x9b090000 0x00 0xa000>;' not in gsi.group(1):
        raise SystemExit('FAIL dts: phandle 0x2dc is not ipa_gsi_region 0x9b090000/0xa000')
    if 'phandle = <0x2db>;' not in fw.group(1) or 'reg = <0x00 0x9b080000 0x00 0x10000>;' not in fw.group(1):
        raise SystemExit('FAIL dts: ipa_fw_region 0x9b080000/0x10000 changed')
    print('PASS dts: vendor ipa_fws PAS 0x0f loads into ipa_gsi_region 0x9b090000/0xa000 (memory-regions <0x2dc>)')


def main():
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / 'nx729j-ipa-firmware-host'
        command = ['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                   '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                   '-I', str(PACKAGE), *[str(PACKAGE / s) for s in SOURCES], '-o', str(exe)]
        subprocess.run(command, check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stdout.write(result.stdout)
    sys.stderr.write(result.stderr)
    check_dts()
    if result.returncode or not result.stdout.startswith('PASS'):
        sys.exit(1)
    print('PASS NX729J IPA firmware loader host checks (model only; hardware unqualified)')


if __name__ == '__main__':
    main()
