# NX729J — iOS 27.0.1

UniXNU port of **iOS 27.0.1 (24A446)** for the **RedMagic 8 Pro (NX729J, Snapdragon SM8550)**.

Prebuilt boot images are distributed through [Releases](../../releases). The current release contains two separate boot images:

- `r329` — the camera/display/audio/touch/haptics build line
- `r239` — the cellular/SIM/Mav24 baseband build line
  
## Current release — r239 and r329

| Asset | Feature line | Size | SHA-256 |
| --- | --- | ---: | --- |
| `nx729j-ios27-entry-329.img` | Camera, display, audio, touch and haptics | 99,688,448 bytes | `ebbddea0d31d4eaf7612b96c36600aff2742f2e3348a96b68309910274c0632b` |
| `nx729j-ios27-entry-239.img` | Cellular, SIM and Mav24 baseband | 58,859,520 bytes | `ab07a913fd6c7264a492503b7e8876553b7bd8faff765878adb48e96bcf1a506` |

- **r329:** working camera, display, audio, touch and haptics line.
- **r239:** working cellular/SIM/Mav24 baseband line, including cellular data and Safari HTTPS with Wi-Fi off.
- These are separate images, not a combined build. Flash one image to `boot_b` at a time.

## NX729J feature overview

| Feature | Status | Details |
| --- | --- | --- |
| CPU | ✅ Working | Snapdragon 8 Gen 2 (SM8550), 16 KiB CPU pages / 4 KiB GPU pages, CPU/L3 frequency scaling, thermal limits |
| GPU | ✅ Working | Adreno 740 via NativeMetal, GPU DCVS, display-wake and touch boosts, GPU preallocation |
| Display | ✅ Working | 6.8-inch 1116×2480 AMOLED, 120 Hz, DPU9 scanout, direct scanout, OLED brightness control (r329 line) |
| Touch | ✅ Working | Goodix GT9916R touchscreen, low-latency IRQ path, HID touch mapping, gesture edge zones (r329 line) |
| Navigation & buttons | ✅ Working | Gesture navigation for unlock, Home and app switcher; power and volume buttons |
| Haptics | ✅ Working | AW86927 haptics with audio-driven actuator path (24 MHz timebase in the r329 line) |
| Audio | ✅ Working | TFA9874 speaker path, WCD938x Class-AB 3.5 mm headphone path, WCD938x microphone capture (r329 line) |
| Camera | ✅ Working | GN5 camera provider, Camera.app, viewfinder preview, tap focus and exposure slider, still photo capture (r329) |
| Video | ✅ Working | QcomIris VPU firmware, hardware video decode, 1080p60 encoder pipeline (r329) |
| Storage | ✅ Working | Native UFS root in the `unixnu` partition, persistent APFS Data, extended boot-log reserve |
| Wi-Fi | ✅ Working | WCN7850 2.4/5 GHz scan and association, Wi-Fi userspace and launchd cache |
| Bluetooth | ✅ Working | WCN7850 HCI/UART transport and stack bring-up |
| Cellular | ✅ Working | Mav24 baseband bridge, USIM, calls/SMS/telephony, cellular data and HTTPS with Wi-Fi off; 5G/NR NSA diagnostics (r239) |
| Battery & charging | ✅ Working | PMIC battery gauges, charger status and battery temperature reporting |
| USB | ✅ Working | DWC3 USB-C device stack and host OTG |
| Memory | ✅ Working | 12 GB DRAM layout with an 8 GiB kernel-owned window |
| AppSync | ✅ Working | UniXNU AppSync on-device app installation support |
| Torch / flashlight | ✅ Working | PaganiTorch plugin with Camera/Control Center flashlight integration (r329) |

### Known limitations

- Fan control and the side fan switch still need hardware qualification.
- AirDrop/AWDL, ambient light, motion sensors and true HDR10 output are not implemented yet.
- Bluetooth HCI bring-up works; app-level pairing/reconnect behavior is tracked separately.
- 5G/NR is intermittent NSA; LTE data is the qualified cellular data path.
- First boot after flashing may occasionally hang on the OLED panel-configure stage; reflash or retry the same image if that happens.

## Files in the release

| File | Purpose |
| --- | --- |
| `nx729j-ios27-entry-329.img` | Camera/display/audio/touch/haptics boot image for **`boot_b` only** (Chinese ABL format, embedded 192 MiB payload, 16 KiB CPU / 4 KiB GPU) |
| `nx729j-ios27-entry-239.img` | Cellular/SIM/Mav24 boot image for **`boot_b` only** (Chinese ABL format, embedded 192 MiB payload, 16 KiB CPU / 4 KiB GPU) |

## Installation

For a prepared NX729J partition layout, follow [INSTALL.md](INSTALL.md). It contains the exact agent-friendly procedure to extract and write the iOS 27.0.1 root/SystemOS images from the Apple IPSW, then flash r329 or r239 only to `boot_b`.

## Build source

- OS profile: `ios-27.0.1-24A446-iphone16pro` (iPhone17,1 identity, iOS 27.0.1 build 24A446)
- Firmware volume SHA-256: `41e18e559cae8a13abed74494570fc56af5d3b6e1b3c4c6fc8fb1d5cd7170eb9`
- Core fork: `https://github.com/Celebrative/UniXNU.git` branch `nx729j/r330`, commit `8a3deb6d02b809ec329830a1e3bac5663c6e75d0`
- Custom component forks: `Celebrative/Adreno740`, `Celebrative/NativeMetal`, `Celebrative/GopFramebuffer`, `Celebrative/QcomBaseband`, `Celebrative/QcomSdx70Baseband`, `Celebrative/XnuPrelink` (branches `nx729j/r330`)
- UEFI/Silicium base: the NX729J platform support originated from [`2713385115/UniXNU-nx729j`](https://github.com/2713385115/UniXNU-nx729j) (BSD-2-Clause-Patent). This repository carries the iOS 27 integration patches in `firmware/patches/` and `package/firmware/Nx729jUfsHandoffDxe/`.

Each image is built with the pinned UniXNU, NativeMetal, GopFramebuffer, Adreno740, QcomIris, QcomDwc3, QcomSdx70Baseband and board components from its respective build line.
