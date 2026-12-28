# NX729J — iOS 27.0.1

UniXNU port of **iOS 27.0.1 (24A446)** for the **RedMagic 8 Pro (NX729J, Snapdragon SM8550)**.

Prebuilt boot images are distributed through [Releases](../../releases). The current release is **r330**, which combines the working camera/display/audio/touch/haptics build line with the working cellular/SIM/Mav24 baseband line.

> **Research build — read the safety notes before flashing.** This is an experimental port, not affiliated with Apple, ZTE/Nubia, Qualcomm, or the UniXNU maintainers. Keep a known-working image available for rollback.

## Current release — r330

- Image: `nx729j-ios27-entry-330.img` (99,782,656 bytes)
- SHA-256: `84e09ae21f93832f0c4aa0c118e9e376480eb9bbb48d0bf34cf295459168881d`
- Combines the r329 camera/display/audio/touch/haptics feature line with the r239 cellular/SIM/Mav24 baseband line.
- Host build/packaging checks passed. On-device validation of this combined r330 image is pending; use the release notes to report results.

## Working features

| Feature | Status | Details |
| --- | --- | --- |
| CPU | ✅ Working | Snapdragon 8 Gen 2 (SM8550), 16 KiB CPU pages / 4 KiB GPU pages, CPU/L3 frequency scaling, thermal limits |
| GPU | ✅ Working | Adreno 740 via NativeMetal, GPU DCVS, display-wake and touch boosts, GPU preallocation |
| Display | ✅ Working | 6.8-inch 1116×2480 AMOLED, 120 Hz, DPU9 scanout, direct scanout, OLED brightness control |
| Touch | ✅ Working | Goodix GT9916R touchscreen, low-latency IRQ path, HID touch mapping, gesture edge zones |
| Navigation & buttons | ✅ Working | Gesture navigation for unlock, Home and app switcher; power and volume buttons |
| Haptics | ✅ Working | AW86927 haptics with audio-driven actuator path (24 MHz timebase in the r329 line) |
| Audio | ✅ Working | TFA9874 speaker path, WCD938x Class-AB 3.5 mm headphone path, WCD938x microphone capture |
| Camera | ✅ Working | GN5 camera provider, Camera.app, viewfinder preview, tap focus and exposure slider, still photo capture |
| Video | ✅ Working | QcomIris VPU firmware, hardware video decode, 1080p60 encoder pipeline |
| Storage | ✅ Working | Native UFS root in the `unixnu` partition, persistent APFS Data, extended boot-log reserve |
| Wi-Fi | ✅ Working | WCN7850 2.4/5 GHz scan and association, Wi-Fi userspace and launchd cache |
| Bluetooth | ✅ Working | WCN7850 HCI/UART transport and stack bring-up |
| Cellular | ✅ Working | Mav24 baseband bridge, USIM, calls/SMS/telephony, cellular data and HTTPS with Wi-Fi off; 5G/NR NSA diagnostics |
| Battery & charging | ✅ Working | PMIC battery gauges, charger status and battery temperature reporting |
| USB | ✅ Working | DWC3 USB-C device stack and host OTG |
| Memory | ✅ Working | 12 GB DRAM layout with an 8 GiB kernel-owned window |
| AppSync | ✅ Working | UniXNU AppSync on-device app installation support |
| Torch / flashlight | ✅ Working | PaganiTorch plugin with Camera/Control Center flashlight integration |

### Known limitations

- Fan control and the side fan switch still need hardware qualification on the combined r330 build.
- AirDrop/AWDL, ambient light, motion sensors and true HDR10 output are not implemented yet.
- Bluetooth HCI bring-up works; app-level pairing/reconnect behavior is tracked separately.
- 5G/NR is intermittent NSA; LTE data is the qualified cellular data path.
- First boot after flashing may occasionally hang on the OLED panel-configure stage; reflash or retry the same image if that happens.

## Files in the release

| File | Purpose |
| --- | --- |
| `nx729j-ios27-entry-330.img` | Boot image for **`boot_b` only** (Chinese ABL format, embedded 192 MiB payload, 16 KiB CPU / 4 KiB GPU) |
| `SHA256SUMS.txt` | SHA-256 checksums for all release files |
| `manifest.json` | Embedded package manifest (kernel, payload, firmware and image hashes) |
| `embedded-check.json` | Packaging verification record |
| `release-metadata.json` | Build tags, source commits and verification summary |

## Requirements

This is a **boot image update for an existing NX729J UniXNU setup**. It requires:

- RedMagic 8 Pro (NX729J) with the Chinese ABL preserved
- Slot A kept for Android/recovery
- An existing `unixnu` partition containing the matching iOS 27.0.1 UniXNU data layout
- A host with Android `fastboot`

It is **not** a complete installer and must not be flashed on an unprepared or stock Android phone.

## Verify and flash

Verify the download first:

```sh
shasum -a 256 -c SHA256SUMS.txt
```

Flash **only `boot_b`**:

```sh
fastboot devices
fastboot getvar current-slot
fastboot flash boot_b nx729j-ios27-entry-330.img
fastboot set_active b
fastboot reboot
```

Or specify the serial explicitly:

```sh
fastboot -s <serial> flash boot_b nx729j-ios27-entry-330.img
fastboot -s <serial> set_active b
fastboot -s <serial> reboot
```

### Safety rules

- **Never** flash `boot_a`, `abl_a`, `abl_b`, `userdata`, or `unixnu` with this release.
- **Never** run `fastboot flashing unlock`, `fastboot erase`, repartition, or a factory reset for this update.
- Preserve both Chinese ABL slots, Android userdata, slot A Android/recovery, and the existing `unixnu` partition/Data seed.
- To return to Android, select slot A and boot recovery/Android normally.
- If a boot fails, return to fastboot and restore your previous known-working `boot_b` image.

## Build source

The release is built from the NX729J board and core trees:

- Device board snapshot: `69d144bac53ffa455d79f8f12cc87b6ac928c291` (`nx729j: consolidate r239 cellular/SIM into r330 camera/display migration snapshot`)
- Core snapshot: `504c58803efa2388c1227504721c3a340972ef02` (`nx729j: consolidate r239 QcomSdx70Baseband and sync component pins`)
- QcomSdx70Baseband: `0d982413fd3180a27e2755f18c36f98b2fb950e7`
- OS profile: `ios-27.0.1-24A446-iphone16pro` (iPhone17,1 identity, iOS 27.0.1 build 24A446)
- Firmware volume SHA-256: `41e18e559cae8a13abed74494570fc56af5d3b6e1b3c4c6fc8fb1d5cd7170eb9`

Built with the pinned UniXNU, NativeMetal, GopFramebuffer, Adreno740, QcomIris, QcomDwc3, QcomSdx70Baseband and board components used by the r330 snapshot.
