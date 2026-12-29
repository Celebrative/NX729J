# NX729J iOS 27.0.1 installation and agent procedure

This is the reproducible procedure for a **RedMagic 8 Pro (NX729J)** that already has the dual-system partition layout and a prepared `unixnu` partition. It installs the iOS 27.0.1 (24A446) root/SystemOS windows and flashes the published r329 or r239 boot image only to `boot_b`.

**Do not repartition, erase, or flash `boot_a`, `abl_a`, `abl_b`, `userdata`, or `unixnu` as a whole with fastboot.** The root installer writes only the `unixnu` partition through ADB after validating its existing `SHNGROOT` manifest and `SHNGDATA` store header.

## Prerequisites

- RedMagic 8 Pro (NX729J, SM8550) with Chinese ABL preserved.
- Slot A Android/recovery available; TWRP or an ADB-root shell on slot A with `/dev/block/by-name/unixnu` readable and writable.
- `unixnu` partition already prepared with valid existing `SHNGROOT` and `SHNGDATA` headers. The installer checks this and refuses to write if it is missing. If the partition is blank/uninitialized, stop and prepare the UniXNU partition first.
- Host: macOS with `/usr/bin/aea`, `hdiutil`, Python 3, `adb`, and `fastboot`. For AEA extraction/decryption, install the `ipsw` tool:
  ```sh
  brew install blacktop/tap/ipsw
  ```
- Apple iPhone17,1 iOS 27.0.1 (24A446) IPSW:
  ```text
  https://updates.cdn-apple.com/2026FallFCS/59ffd938-75b6-41e5-af04-f4295ee8aeb3/iPhone17,1_27.0.1_24A446_Restore.ipsw
  ```
  Size: 12,314,583,077 bytes. SHA-256: `9db5b0f66889580d20cb650dd729a48a665ec2d0985eb8b753a70618627f832a`.

## 1. Get the repositories and release image

```sh
git clone https://github.com/Celebrative/NX729J.git
cd NX729J
shasum -a 256 \
  nx729j-ios27-entry-329.img \
  nx729j-ios27-entry-239.img
```

Download one image from the [releases page](https://github.com/Celebrative/NX729J/releases/tag/r330):

- `nx729j-ios27-entry-329.img` — camera/display/audio/touch/haptics line, SHA-256 `ebbddea0d31d4eaf7612b96c36600aff2742f2e3348a96b68309910274c0632b`
- `nx729j-ios27-entry-239.img` — cellular/SIM/Mav24 line, SHA-256 `ab07a913fd6c7264a492503b7e8876553b7bd8faff765878adb48e96bcf1a506`

Only one image is installed at a time; they are not combined.

The device record and build sources are in this repository. For a source build, the matching core fork is published at:

- Repository: `https://github.com/Celebrative/UniXNU.git`
- Branch: `nx729j/r330`
- Commit: `8a3deb6d02b809ec329830a1e3bac5663c6e75d0`

The component pins for `Adreno740`, `NativeMetal`, `GopFramebuffer`, `QcomBaseband`, `QcomSdx70Baseband`, and `XnuPrelink` now resolve to public `Celebrative/*` forks from that core commit. The NX729J UEFI/Silicium platform base originated from [`2713385115/UniXNU-nx729j`](https://github.com/2713385115/UniXNU-nx729j) (BSD-2-Clause-Patent); the iOS 27 integration patches and UFS handoff driver are in this repository. Building is optional; the release boot image is the tested installation path.

## 2. Verify the prepared partition

Connect the phone in TWRP on slot A and confirm ADB sees it:

```sh
adb devices
SERIAL=<your-serial>
adb -s "$SERIAL" shell 'blockdev --getsize64 /dev/block/by-name/unixnu'
adb -s "$SERIAL" exec-out 'dd if=/dev/block/by-name/unixnu bs=4096 count=1 2>/dev/null' | head -c 8
```

The size must be `85899345920` for the standard 80 GiB layout (pass the actual size with `--partition-bytes` if your prepared layout differs). The first eight bytes must be `SHNGROOT`. The installer also checks the `SHNGDATA` store header at the Data-store offset before writing anything.

## 3. Prepare and write the iOS 27.0.1 root

Dry-run first. `--os-dmg`/`--systemos-dmg` are optional if you already have the decrypted raw DMGs; otherwise pass the IPSW and the script extracts and decrypts the two AEA members into `--out-dir/ipsw-cache`.

```sh
python3 scripts/install-nx729j-ios27-root.py \
  --out-dir out/nx729j-root-install \
  --ipsw /path/to/iPhone17,1_27.0.1_24A446_Restore.ipsw
```

Inspect `out/nx729j-root-install/root/root-layout.json` and the printed layout. Then write it with the phone still in TWRP/ADB:

```sh
python3 scripts/install-nx729j-ios27-root.py \
  --out-dir out/nx729j-root-install \
  --ipsw /path/to/iPhone17,1_27.0.1_24A446_Restore.ipsw \
  --write --serial "$SERIAL"
```

Optional full verification:

```sh
# add --verify-full to the --write command
```

The installer writes objects first (`OS.vroot`, `SystemOS.vroot`), then the OS and SystemOS windows, then the `SHNGROOT` manifest last, and verifies key blocks plus the unchanged `SHNGDATA` store header.

## 4. Flash only `boot_b`

Use the boot image matching the feature line you want (`329` or `239`):

```sh
adb -s "$SERIAL" reboot bootloader
fastboot -s "$SERIAL" getvar current-slot
fastboot -s "$SERIAL" flash boot_b nx729j-ios27-entry-329.img
fastboot -s "$SERIAL" set_active b
fastboot -s "$SERIAL" reboot
```

For the cellular/SIM line, replace `nx729j-ios27-entry-329.img` with `nx729j-ios27-entry-239.img`.

Safety rules:

- Never run `fastboot flash boot_a`, `fastboot flash abl_a`, `fastboot flash abl_b`, `fastboot flash userdata`, or erase/repartition commands.
- Preserve slot A Android/recovery, both ABL slots, Android userdata, and the existing `unixnu` partition.
- Leave the phone running after flashing while the first boot completes. First boot may take a while; r329 and r239 are separate feature lines and r329 does not include the cellular/Mav24 line, while r239 does not include the r329 camera/display/audio/touch/haptics feature line.

## Prelink unresolved references and device mismatch

`missing` and `stubbed` entries in a XnuPrelink report are not missing files in this repository. XnuPrelink rebinds original Apple kext functions to the native kernel; calls with no native pairing are redirected to `_unixnu_fileset_unmapped` and recorded as `stubbed`. `missing` entries are the remaining closure references allowed by the iOS 27.0.1 profile's `--allow-missing`.

The qualified NX729J iOS 27.0.1 (24A446) baseline is exactly `missing = 2` and `stubbed = 10`. The stubbed set includes:

- `com.apple.filesystems.apfs`: 1 target
- `com.apple.security.AppleImage4`: 1 target
- `com.apple.security.Image4`: 4 targets

Those are expected for the qualified NX729J image and remain in the prelink JSON. Our build scripts verify the exact baseline report (`out/nx729j-ios27-r218-build/kernel-prelink.json`); any different unresolved set means the wrong device, kernelcache, component pin, or patch series.

**Z60 Ultra is not an NX729J.** Z60 Ultra is `nx721j` (Pineapple / SM8650), while RedMagic 8 Pro is `nx729j` (SM8550). NX729J boot images, ADT, UEFI, DTS and board files must not be used on `nx721j`; use the separate `SangLuoCN/UniXNU-Nubia-Z60U` port (currently a probe/bring-up tree, not a bootable release).

Installing the published r329/r239 images does not run prelink at all. If a build reports a different count such as five unresolved APFS/Image4 references, stop and verify `board = nx729j`, `soc = SM8550`, `os_profile = ios-27.0.1-24A446-iphone16pro`, the pinned iPhone17,1 24A446 kernelcache, and the published core/component commits.
