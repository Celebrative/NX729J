#!/usr/bin/env python3
"""Print (or check a local copy of) the read-only NX729J cellular firmware extraction plan.

This script never runs adb/fastboot, never touches the phone and never writes to a partition.
It documents the remaining read-only TWRP steps for modem/IPA firmware, FSG/NV data and
partition inventory, and can inspect a directory of files already copied to the Mac.

Expected vendor split firmware in the modem_a vfat `image/` directory (sheng_fw_open reads the
`.b00` header/piece for each name; Linux SM8550 names are modem.mdt/modem_dtb.mdt/ipa_fws.mdt):

  modem.b00 ... modem.bNN       MPSS firmware pieces (PAS ID 4)
  modem_dtb.b00 ...             MPSS DTB pieces (PAS ID 0x26)
  ipa_fws.b00 ...               IPA/GSI firmware pieces (PAS ID 0x0f)
  (possibly .mdt headers alongside; record exact listing either way)

The vendor ipa@3e00000 node has firmware-names = "ipa_fws", pas-ids = <0x0f>,
memory-regions = <0x2dc> (ipa_gsi_region 0x9b090000/0xa000).  Measure the real ipa_fws image
span once extracted: if it exceeds 0xa000, pass sheng-cellular-ipa-fw-base=0x9b080000 and
sheng-cellular-ipa-fw-size=0x10000 (mainline ipa_fw_region) at boot, or adjust the board
defaults after confirming the vendor DTS/property conflict on device.
"""
import argparse
import hashlib
import sys
from pathlib import Path

EXPECTED_PREFIXES = ('modem', 'modem_dtb', 'ipa_fws')
PLAN = r"""Read-only NX729J modem/IPA/FSG extraction plan (Mac; do not run automatically)

Tools (absolute): /opt/local/bin/fastboot, /opt/local/bin/adb. Known fastboot serial: 643277de.
Never flash, format, mount rw, or write boot_a/ABL/userdata/unixnu. Prefer slot-A TWRP only for
read-only access, then return to bootloader/slot B when the user is ready.

1. Enter slot-A TWRP read-only (only when the user is not running the slot-B test):
     /opt/local/bin/fastboot -s 643277de getvar current-slot
     /opt/local/bin/fastboot -s 643277de set_active a
     /opt/local/bin/fastboot -s 643277de reboot recovery
     # If adb is invisible in TWRP: /opt/local/bin/adb kill-server; /opt/local/bin/adb start-server
     /opt/local/bin/adb devices

2. Partition inventory (read-only; save text on the Mac):
     /opt/local/bin/adb shell 'ls -l /dev/block/by-name; cat /proc/partitions' > nx729j-block-inventory.txt
     /opt/local/bin/adb shell 'ls -l /dev/block/bootdevice/by-name 2>/dev/null' >> nx729j-block-inventory.txt
   Look for modem_a, fsg, modemst1/modemst2 (or fsc), persist, and record exact device paths.

3. Mount modem_a read-only and list firmware files (vfat; no writes):
     /opt/local/bin/adb shell 'mkdir -p /tmp/nxfw'
     /opt/local/bin/adb shell 'mount -t vfat -o ro /dev/block/by-name/modem_a /tmp/nxfw || mount -t vfat -o ro /dev/block/bootdevice/by-name/modem_a /tmp/nxfw'
     /opt/local/bin/adb shell 'find /tmp/nxfw -maxdepth 3 -type f -printf "%s %p\n" | sort' > nx729j-modem-a-files.txt
     /opt/local/bin/adb shell 'find /tmp/nxfw -maxdepth 3 -type f \( -name "modem*" -o -name "ipa_fws*" -o -name "*.mdt" \) -exec sha256sum {} \;' > nx729j-modem-a-sha256.txt

4. Copy only the cellular firmware pieces needed for local validation (read-only on device):
     mkdir -p work/device-current/out/nx729j-cellular-extract/modem_a_image
     # Use the exact paths found in step 3; typical image/ directory:
     /opt/local/bin/adb shell 'ls /tmp/nxfw/image' 
     for f in modem modem_dtb ipa_fws; do
       /opt/local/bin/adb shell "ls /tmp/nxfw/image/$f.b* 2>/dev/null" # list first
     done
     # Example pull once names confirmed (repeat per listed file; do not guess missing files):
     /opt/local/bin/adb pull /tmp/nxfw/image/modem.b00 work/device-current/out/nx729j-cellular-extract/modem_a_image/
     /opt/local/bin/adb pull /tmp/nxfw/image/modem_dtb.b00 work/device-current/out/nx729j-cellular-extract/modem_a_image/
     /opt/local/bin/adb pull /tmp/nxfw/image/ipa_fws.b00 work/device-current/out/nx729j-cellular-extract/modem_a_image/
     # Pull every additional .bNN piece for those three names, plus any .mdt seen in step 3.
   These files are reference/validation inputs only; never embed them in a boot image without
   explicit firmware-adaptation review (as with the GPU firmware manifest).

5. Check the local copy's names, sizes and hashes:
     python3 work/device-current/scripts/plan-nx729j-cellular-extraction.py --inventory work/device-current/out/nx729j-cellular-extract/modem_a_image
   Then parse MDT metadata/segments on the Mac (read-only) with the host QcomMdt parser to confirm
   modem/modem_dtb span fits 0x10800000/0x80000 and ipa_fws span fits the selected region
   (vendor DTS ipa_gsi_region 0xa000 vs ipa_fw_region 0x10000). Record sha256 and region choice.

6. FSG/NV/identity inventory (download-mode/EFS; read-only):
   - Device tree/bootloader may expose a `fsg` partition (or FSG lives in modemst/modem partitions).
     Record `ls -l` from step 2 and, only if present and user-authorized, copy read-only to the Mac:
       /opt/local/bin/adb shell 'dd if=/dev/block/by-name/fsg bs=4096 2>/dev/null' > nx729j-fsg.img
     (or /dev/block/bootdevice/by-name/fsg). Do not modify modemst1/modemst2 or persist.
   - The QcomBaseband bridge also needs Apple baseband firmware files (Mav16/BBFW) for ABM/BBUpdater
     and modem identity/calibration; determine the exact iOS 27 iPhone17,1 baseband firmware path and
     FSG ownership before enabling sheng-cellular-baseband=1. Do not fabricate IMEI/ICCID/NV data.
   - No SIM is installed: after extraction still no calls/SMS; qualification is limited to QRTR
     service discovery, QMI baseband publication and SIM-absent UIM behavior until a SIM is fitted.

7. Unmount and return without writes:
     /opt/local/bin/adb shell 'umount /tmp/nxfw'
     /opt/local/bin/adb reboot bootloader
     # Return slot B active only when an image is ready/user asks:
     /opt/local/bin/fastboot -s 643277de set_active b
"""


def inventory(path: Path) -> int:
    files = sorted(p for p in path.rglob('*') if p.is_file())
    if not files:
        print(f'FAIL inventory: no files under {path}')
        return 1
    print(f'PASS inventory: {len(files)} files under {path}')
    for p in files:
        data = p.read_bytes()
        print(f'  {len(data):10d}  {hashlib.sha256(data).hexdigest()}  {p.relative_to(path)}')
    names = [p.name for p in files]
    for prefix in EXPECTED_PREFIXES:
        matches = [n for n in names if n == prefix + '.mdt' or n == prefix + '.mbn' or n.startswith(prefix + '.b') or n.startswith(prefix + '.b0')]
        if matches:
            print(f'PASS {prefix}: {", ".join(sorted(matches))}')
        else:
            print(f'NOTE {prefix}: no {prefix}.b00/.mdt piece found yet in this directory')
    print('Next: parse MDT layout with QcomMdt; confirm ipa_fws span against vendor region 0x9b090000/0xa000')
    print('      or mainline override sheng-cellular-ipa-fw-base=0x9b080000 / -size=0x10000.')
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--inventory', type=Path, help='inspect an existing local extraction directory (read-only)')
    args = ap.parse_args()
    if args.inventory:
        sys.exit(inventory(args.inventory))
    print(PLAN)


if __name__ == '__main__':
    main()
