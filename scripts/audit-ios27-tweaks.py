#!/usr/bin/env python3
"""Static NX729J tweak inventory and iOS 27.0.1 (iPhone17,1, 24A446) migration audit.

This script is read-only.  It checks the device repository, the core baseline
profiles/patches, and the runtime-staging sources, and prints a machine-readable
JSON report.  It exits non-zero ONLY when the repository contradicts itself
(for example, a source/build file named by a kernel archive or ABI fixture is
missing, or a staged policy/UUID does not match its profile).  Pending port
items (runtime staging, iOS binary analysis, hardware qualification) are
reported as statuses and never cause a failure.

Status vocabulary:
  kernel-only            compiled into the shared kernel archive, no iOS runtime
                          addon change needed for this entry
  runtime-needed         kernel part is present; an iOS runtime addon/trust
                          staging step is still required
  iOS-adaptation-needed  contains iPadOS-27-specific constants, paths, hashes,
                          service selectors or runtime assumptions that need an
                          iOS 27 adaptation (often after SystemOS/OS analysis)
  missing                intended feature is not wired into the active build
"""
from __future__ import annotations

import argparse
import json
import re
import sys
import tomllib
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parent
WORK = DEVICE.parent
PROJECT = WORK.parent
CORE = WORK / "UniXNU-core-sheng-baseline"
UNIXNU = WORK / "UniXNU"
IOS_PROFILE = "ios-27.0.1-24A446-iphone16pro"
IPAD_PROFILE = "ipados-27.0.1-24A446"
IOS_PROFILE_DIR = CORE / "profiles/os" / IOS_PROFILE
IPAD_PROFILE_DIR = CORE / "profiles/os" / IPAD_PROFILE
IOS_POLICY = DEVICE / "scripts/policies" / IOS_PROFILE
IOS_UUID = "C3A4D926-411E-4365-9855-1B66A5CE0263"
IOS_SYSTEMOS_UUID = "ECFE851C-29F1-40D4-86BD-13597F9A1EE8"
IOS_KERNELCACHE = "fa07057bf34f33af1ec26681ad0c87c13e5aaa548a300740eddb0e92876e5f95"
IOS_DATA_UUID = "057CAA60-438E-42C2-8ADC-A50291B07695"
IOS_MAIN_CACHE_UUID = "D199BC05-7E67-35F8-A8A5-75D1A71B2480"
STATUSES = ("kernel-only", "runtime-needed", "iOS-adaptation-needed", "missing")


def rel(path: Path) -> str:
    try:
        return str(path.resolve().relative_to(PROJECT.resolve()))
    except ValueError:
        return str(path)


def read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def path_exists(path: Path) -> bool:
    return path.is_file()


def evidence(path: Path, detail: str) -> dict:
    return {"path": rel(path), "exists": path.exists(), "detail": detail}


def grep_lines(path: Path, patterns: list[str]) -> list[str]:
    if not path.is_file():
        return []
    text = read_text(path)
    found = []
    for line_no, line in enumerate(text.splitlines(), 1):
        if any(re.search(pattern, line) for pattern in patterns):
            found.append(f"{line_no}: {line.strip()[:240]}")
    return found


def addon_names(path: Path) -> list[str] | None:
    """Read only the directory names of an NGPUADD2 addon, if present."""
    if not path.is_file():
        return None
    import struct
    import zlib  # noqa: F401  (layout validation only)
    data = path.read_bytes()
    if data[:8] != b"NGPUADD2":
        return None
    count = struct.unpack_from("<I", data, 8)[0]
    at = 24
    names = []
    for _ in range(count):
        length, _mode, size, packed = struct.unpack_from("<IIQQ", data, at)
        at += 24
        name = data[at:at + length - 1].decode()
        at += (length + 7) & ~7
        at += (packed + 7) & ~7
        names.append(name)
    return names


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--pretty", action="store_true", help="pretty-print JSON (default: one JSON document)")
    args = parser.parse_args()

    inconsistencies: list[str] = []
    features: list[dict] = []

    def inconsistent(message: str) -> None:
        inconsistencies.append(message)

    # ------------------------------------------------------------------ inputs
    board_path = DEVICE / "board.toml"
    profile_path = IOS_PROFILE_DIR / "profile.toml"
    if not board_path.is_file():
        inconsistent(f"missing {rel(board_path)}")
        board = {}
    else:
        board = tomllib.loads(read_text(board_path))
    if not profile_path.is_file():
        inconsistent(f"missing {rel(profile_path)}")
        profile = {}
    else:
        profile = tomllib.loads(read_text(profile_path))

    override = board.get("os_overrides", {}).get(IOS_PROFILE, {})
    if not override:
        inconsistent(f"board.toml has no os_overrides for {IOS_PROFILE}")
    ios_cfg_name = board.get("package", {}).get("defconfig", {}).get(IOS_PROFILE)
    ios_cfg_path = DEVICE / "configs" / str(ios_cfg_name) if ios_cfg_name else Path("")
    if not ios_cfg_name:
        inconsistent(f"board.toml [package.defconfig] has no entry for {IOS_PROFILE}")
    elif not ios_cfg_path.is_file():
        inconsistent(f"missing iOS defconfig {rel(ios_cfg_path)}")
    ios_cfg_text = read_text(ios_cfg_path) if ios_cfg_path and ios_cfg_path.is_file() else ""
    if ios_cfg_text and IOS_DATA_UUID not in ios_cfg_text:
        inconsistent(f"{rel(ios_cfg_path)} does not carry the iOS Data UUID {IOS_DATA_UUID}")

    ios_archives = override.get("kernel", {}).get("archives", [])
    base_archives = board.get("kernel", {}).get("archives", [])
    if not ios_archives:
        inconsistent(f"{IOS_PROFILE} has no kernel archives override")
    for token in ios_archives:
        first = token.split()[0]
        if first.startswith("component:"):
            continue
        if not ((DEVICE / "scripts" / first).is_file() or (CORE / "scripts" / first).is_file()):
            inconsistent(f"iOS kernel archive {first!r} is neither in device scripts nor core scripts")
    for required in ("build-gop-legacy-display-27.py", "stage-nx729j-ios-abi.py",
                     "stage-nx729j-root-policies.py", "prepare-nx729j-gpu-firmware.py",
                     "build-sheng-source-storage.py"):
        if not any(token.split()[0] == required for token in ios_archives):
            inconsistent(f"{IOS_PROFILE} kernel archives omit required {required}")

    # ---------------------------------------------------- profile / policy checks
    os_sec = profile.get("os", {})
    root_sec = profile.get("root", {})
    ipsw_sec = profile.get("ipsw", {})
    prelink_sec = profile.get("kernel", {}).get("prelink", {})
    adt_payload = profile.get("payload", {}).get("adt", {})
    if prelink_sec.get("kernelcache_sha256") != IOS_KERNELCACHE:
        inconsistent(f"{rel(profile_path)} kernelcache pin differs from expected {IOS_KERNELCACHE}")
    if root_sec.get("os_volume_uuid") != IOS_UUID:
        inconsistent(f"{rel(profile_path)} OS UUID differs from expected {IOS_UUID}")
    if root_sec.get("systemos_volume_uuid") != IOS_SYSTEMOS_UUID:
        inconsistent(f"{rel(profile_path)} SystemOS UUID differs from expected {IOS_SYSTEMOS_UUID}")
    board_ios_payload_adt = override.get("payload", {}).get("adt", {})
    if board_ios_payload_adt.get("root_match_volume_uuid") != IOS_UUID:
        inconsistent(f"board.toml {IOS_PROFILE} root_match_volume_uuid does not equal iOS OS UUID")
    if adt_payload.get("root_match_volume_uuid") != IOS_UUID:
        inconsistent(f"{rel(profile_path)} root_match_volume_uuid does not equal iOS OS UUID")
    for name, prefix, volume_key, sha_key in (
        ("OS", "OS", "os_volume_uuid", "os_image_sha256"),
        ("SystemOS", "SystemOS", "systemos_volume_uuid", "systemos_image_sha256"),
    ):
        verification_path = IOS_POLICY / name / "verification.json"
        if not verification_path.is_file():
            inconsistent(f"missing iOS policy verification {rel(verification_path)}")
            continue
        try:
            verification = json.loads(read_text(verification_path))
        except json.JSONDecodeError as error:
            inconsistent(f"{rel(verification_path)} is not JSON: {error}")
            continue
        if verification.get("volume_uuid") != root_sec.get(volume_key):
            inconsistent(f"{rel(verification_path)} volume_uuid does not match iOS profile {volume_key}")
        if verification.get("image_sha256") != root_sec.get(sha_key):
            inconsistent(f"{rel(verification_path)} image_sha256 does not match iOS profile {sha_key}")
        for file_name in ("manifest.header.bin", "trusted-key.bin"):
            if not (IOS_POLICY / name / file_name).is_file():
                inconsistent(f"missing iOS policy file {rel(IOS_POLICY / name / file_name)}")
    # The staged policy directory named by the archive step must be the same one.
    policy_tokens = [token for token in ios_archives if "scripts/policies/" in token]
    if not any(f"scripts/policies/{IOS_PROFILE}" in token for token in policy_tokens):
        inconsistent("iOS kernel archives do not stage the iPhone17,1 policy directory")

    # ------------------------------------------------------- ABI fixture checks
    abi_names = ("legacy-display-24A446-d94ap.json", "hid-device-24A446-d94ap.json",
                 "ioaccelerator-base-abi-24A446-d94ap.json")
    for name in abi_names:
        path = HERE / name
        if not path.is_file():
            inconsistent(f"missing iOS ABI fixture {rel(path)}")
            continue
        try:
            record = json.loads(read_text(path))
        except json.JSONDecodeError as error:
            inconsistent(f"{rel(path)} is not JSON: {error}")
            continue
        if record.get("kernelcache_sha256") != IOS_KERNELCACHE:
            inconsistent(f"{rel(path)} kernelcache_sha256 differs from iOS profile pin")
    ios_abi_script = HERE / "stage-nx729j-ios-abi.py"
    if not ios_abi_script.is_file():
        inconsistent("missing stage-nx729j-ios-abi.py")
    else:
        abi_text = read_text(ios_abi_script)
        if IOS_UUID not in abi_text or IOS_KERNELCACHE not in abi_text:
            inconsistent("stage-nx729j-ios-abi.py does not pin the iPhone17,1 UUID/kernelcache")
    gop_script = HERE / "build-gop-legacy-display-27.py"
    gop_text = read_text(gop_script) if gop_script.is_file() else ""
    if "legacy-display-24A446-d94ap.json" not in gop_text:
        inconsistent("build-gop-legacy-display-27.py does not select the d94ap display ABI")
    if "hid-device-24A446-d94ap.json" not in gop_text:
        inconsistent("build-gop-legacy-display-27.py does not select the d94ap HID ABI")
    if IOS_UUID.lower() not in gop_text.lower():
        inconsistent("build-gop-legacy-display-27.py does not select d94ap by the iOS root UUID")

    # ---------------------------------------------------------- patch series check
    series_path = DEVICE / "patches/xnu/series-source"
    series_entries = []
    if not series_path.is_file():
        inconsistent("missing device patches/xnu/series-source")
    else:
        for line in read_text(series_path).splitlines():
            line = line.strip()
            if line and not line.startswith("#"):
                series_entries.append(line)
                if not (DEVICE / "patches/xnu" / line).is_file():
                    inconsistent(f"patch series entry missing: {line}")
    for needed in ("sheng-ipados27/zzzzzzzzzzz-nx-torch.patch",
                   "sheng-ipados27/zzzzzzzzzzzz-nx-haptics.patch",
                   "sheng-ipados27/sheng-appsync-runtime.patch",
                   "sheng-ipados27/sheng-appsync-user-trust.patch",
                   "sheng-ipados27/zzyd-sheng-audio-addon-mount.patch",
                   "sheng-ipados27/sheng-wifi-launchd-cache.patch",
                   "sheng-ipados27/sheng-wifi-association-event.patch"):
        if needed not in series_entries:
            inconsistent(f"device series-source omits {needed}")
    if "device:patches/xnu/series-source" not in board.get("kernel", {}).get("patch_series", []):
        inconsistent("board.toml board patch_series omits device:patches/xnu/series-source")
    # Overrides must not silently drop the device patch series.
    if "patch_series" in override.get("kernel", {}):
        inconsistent("iOS kernel override replaces patch_series instead of inheriting the device series")

    # --------------------------------------------------- source wiring integrity
    package = DEVICE / "package"
    required_sources = [
        package / "Nx729jHapticsProbe.cpp.inc",
        package / "Nx729jHapticsIos.c",
        package / "Nx729jHapticsIos.cpp",
        package / "Nx729jHapticsIos.h",
        package / "Nx729jHaptics.h",
        package / "NxControlSysctl.c",
        package / "ButtonProbe.cpp",
        package / "TouchProbe.cpp",
        package / "Nx729jGoodixTouch.cpp",
        package / "Nx729jFanProbe.cpp.inc",
        package / "Nx729jLedProbe.cpp.inc",
        package / "AudioProbe.cpp",
        package / "Nx729jWcd938x.c",
        package / "Nx729jWcd938x.h",
        package / "Nx729jHeadphoneProbe.cpp.inc",
        package / "ShengAudioReach.c",
        package / "ShengAudioService.cpp",
        package / "ShengAudioHaptics.c",
        package / "ShengCs35l43.c",
        package / "ShengBattery.cpp",
        package / "ShengBattmgr.c",
        package / "BatteryProbe.cpp",
        package / "AppleARMBacklight.cpp",
        package / "Nx729jOledBacklight.cpp",
        package / "BacklightProbe.cpp",
        package / "DisplayTimingProbe.cpp",
        package / "WifiProbe.cpp",
        package / "WifiNet.cpp",
        package / "BluetoothProbe.cpp",
        package / "BluetoothFirmware.c",
        package / "PaganiTorch/PaganiTorch.cpp",
        package / "PaganiTorch/PaganiTorchIos.cpp",
        package / "PaganiTorch/TorchSpmi.c",
        package / "PaganiTorch/TorchCore.c",
        package / "PaganiTorch/TorchIos.c",
        package / "PaganiTorch/PaganiTorchSysctl.c",
        package / "PaganiTorch/ios/TorchPlugin.m",
        package / "PaganiTorch/ios/TorchPlugin.h",
        package / "PaganiTorch/TorchIos.h",
        DEVICE / "hal/ShengAudioPlugIn.c",
        DEVICE / "hal/Info.plist",
        HERE / "build-nx729j-torch-plugin.py",
        HERE / "build-sheng-audio-hal.py",
        HERE / "build-gop-legacy-display-27.py",
        HERE / "stage-nx729j-torch-runtime.py",
        HERE / "stage-nx729j-audio-runtime.py",
        HERE / "stage-nx729j-wifi-runtime.py",
        HERE / "stage-nx729j-appsync-runtime.py",
        HERE / "build-wifi-userspace.py",
        HERE / "stage-nx729j-root-policies.py",
        HERE / "stage-nx729j-ios-abi.py",
    ]
    for path in required_sources:
        if not path.is_file():
            inconsistent(f"missing feature source {rel(path)}")
    for expected in ("Nx729jHapticsIos", "NxControlSysctl", "AudioProbe", "Nx729jWcd938x",
                     "ShengAudioReach", "ShengAudioHaptics", "ShengBattmgr", "ShengBattery",
                     "AppleARMBacklight", "BatteryProbe", "WifiProbe", "WifiNet",
                     "ShengAudioService", "PaganiTorch", "PaganiTorchIos"):
        if expected not in gop_text:
            inconsistent(f"build-gop-legacy-display-27.py does not compile/name {expected}")
    if (HERE / "build-nx729j-source-input.py").is_file() and "ButtonProbe.cpp" not in read_text(HERE / "build-nx729j-source-input.py"):
        inconsistent("build-nx729j-source-input.py does not compile/name ButtonProbe.cpp")
    if "Nx729jFanProbe.cpp.inc" not in read_text(package / "ButtonProbe.cpp"):
        inconsistent("ButtonProbe.cpp does not include Nx729jFanProbe.cpp.inc")
    if "Nx729jLedProbe.cpp.inc" not in read_text(package / "ButtonProbe.cpp"):
        inconsistent("ButtonProbe.cpp does not include Nx729jLedProbe.cpp.inc")
    if "Nx729jHapticsProbe.cpp.inc" not in read_text(package / "ButtonProbe.cpp"):
        inconsistent("ButtonProbe.cpp does not include Nx729jHapticsProbe.cpp.inc")
    if "Nx729jHeadphoneProbe.cpp.inc" not in read_text(package / "AudioProbe.cpp"):
        inconsistent("AudioProbe.cpp does not include Nx729jHeadphoneProbe.cpp.inc")
    if "Nx729jOledBacklight.cpp" not in read_text(package / "AppleARMBacklight.cpp"):
        inconsistent("AppleARMBacklight.cpp does not include Nx729jOledBacklight.cpp")
    source_input = HERE / "build-nx729j-source-input.py"
    if source_input.is_file():
        source_input_text = read_text(source_input)
        for name in ("TouchProbe.cpp", "ButtonProbe.cpp", "NativeHidInput.cpp", "NvtTouchCore.c"):
            if name not in source_input_text:
                inconsistent(f"build-nx729j-source-input.py does not build {name}")

    # ---------------------------------------------------------- feature entries
    def feature(fid: str, title: str, status: str, *, built_into_kernel: bool,
                staged_in_runtime_addon: bool, paths: list[tuple[Path, str]],
                assumptions: list[str] | None = None, needed_for_ios27: list[str] | None = None,
                requires_ios_binary_analysis: list[str] | None = None,
                hardware_qualified: str = "not qualified for iOS 27", extra: dict | None = None) -> None:
        if status not in STATUSES:
            inconsistent(f"feature {fid}: unknown status {status}")
        ev = [evidence(path, detail) for path, detail in paths]
        for path, _detail in paths:
            if not path.exists():
                # Missing files for a 'missing' feature are expected evidence, not
                # an internal inconsistency.
                if status != "missing" and path in required_sources:
                    inconsistent(f"feature {fid}: required path missing {rel(path)}")
        entry = {
            "id": fid,
            "title": title,
            "status": status,
            "built_into_kernel": built_into_kernel,
            "staged_in_runtime_addon": staged_in_runtime_addon,
            "evidence": ev,
            "hardcoded_ipados27_assumptions": assumptions or [],
            "needed_for_ios27": needed_for_ios27 or [],
            "requires_ios_binary_analysis": requires_ios_binary_analysis or [],
            "hardware_qualified": hardware_qualified,
        }
        if extra:
            entry.update(extra)
        features.append(entry)

    # 1. Torch kernel
    feature(
        "torch_kernel", "PaganiTorch PM8550 flash LED driver, sysctl and iOS flashlight plan",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (package / "PaganiTorch/PaganiTorch.cpp", "compiled by build-gop-legacy-display-27.py TORCH list"),
            (package / "PaganiTorch/PaganiTorchIos.cpp", "publishes AppleH6CamIn + /product/camera flash before launchd"),
            (package / "PaganiTorch/TorchIos.c", "portable plan: pagani-torch=2 and pagani-torch-ios=1 defaults"),
            (DEVICE / "patches/xnu/sheng-ipados27/zzzzzzzzzzz-nx-torch.patch", "mounts /private/var/ngpu/mediacapture over /System/Library/MediaCapture and commits before launchd"),
            (gop_script, "compiles Torch* and PaganiTorch*.cpp into the board archive"),
        ],
        assumptions=[
            "Kernel publishes IOService AppleH6CamIn regardless of OS profile; plugin is always built into the shared kernel.",
            "PaganiTorchIos.cpp and NativeSandboxGrantProcess accept both legacy mediaserverd and 24A446 cameracaptured because both 24A446 OS images lack /usr/libexec/mediaserverd.",
            "BootWatchdogPolicy no longer disables com.apple.cameracaptured; launchd starts it and publishes com.apple.coremedia.flashlight (FigFlashlightLocal).",
            "The kernel overlay expects runtime addon prefix mediacapture/H6ISP.mediacapture.",
        ],
        needed_for_ios27=["Rebuild kernel under --os ios-27.0.1-24A446-iphone16pro; stage the torch plugin in the iOS runtime and hardware-qualify the LED path."],
        hardware_qualified="unqualified on iOS 27; iPadOS ENTRY110 torch runtime staged, on-device LED unqualified",
    )

    # 2. Torch plugin runtime
    torch_plugin_text = read_text(package / "PaganiTorch/ios/TorchPlugin.m") if (package / "PaganiTorch/ios/TorchPlugin.m").is_file() else ""
    torch_selectors = [
        "registerClientWithAuditToken:clientDescription:clientPriority:canStealFromClientsWithSamePriority:deviceSharingWithOtherClientsAllowed:clientType:deviceAvailabilityChangedHandler:",
        "copyStreamWithoutControlFromDevice:position:deviceType:error:",
        "isActiveDefaultDeviceAvailableToFlashlight:",
    ]
    feature(
        "torch_plugin_runtime", "H6ISP.mediacapture flashlight plug-in and owner trust staging",
        "runtime-needed", built_into_kernel=False, staged_in_runtime_addon=True,
        paths=[
            (package / "PaganiTorch/ios/TorchPlugin.m", "swizzles six BWFigCaptureDeviceVendor selectors; accepts cameracaptured (24A446) and legacy mediaserverd"),
            (package / "PaganiTorch/ios/TorchPlugin.h", "PGT_PLUGIN_SERVICE=AppleH6CamIn, PGT_PLUGIN_PROCESS=mediaserverd, PGT_PLUGIN_PROCESS_IOS27=cameracaptured"),
            (DEVICE / "scripts/ios27-audio-torch-analysis.py", "read-only iPhone17,1 OS binary analysis of CMCapture selectors, flashlight service paths and VirtualAudio"),
            (PROJECT / "work/ios27-source/ios27-audio-torch-24A446.json", "recorded selector/path/product evidence for 24A446"),
            (HERE / "build-nx729j-torch-plugin.py", "builds arm64e-apple-ios27.0 / os_build 24A446 / install-name /System/Library/MediaCapture/H6ISP.mediacapture"),
            (HERE / "stage-nx729j-torch-runtime.py", "adds mediacapture/H6ISP.mediacapture and appends CDHash to owner-trust.bundle"),
        ],
        assumptions=[
            "All six swizzled selectors exist in the iPhone17,1 24A446 CMCapture image; candidate paths H16/H13/H10/H9/H6 and base ISP.mediacapture exist, /System/Library/MediaCapture exists and is empty.",
            "Both 24A446 OS images lack /usr/libexec/mediaserverd; launchd com.apple.cameracaptured runs /usr/libexec/cameracaptured and publishes com.apple.coremedia.flashlight. Plugin and kernel both accept cameracaptured.",
            "TorchPlugin host + arm64e plugin build passed (H6ISP.mediacapture CDHash b242dc57a2835bf50f7e36a5ff154af0484e19d2, 104672 bytes); build script targets arm64e-apple-ios27.0 / 24A446.",
            "ios27-runtime-staging.py already staged mediacapture/H6ISP.mediacapture into the iOS addon and appended its CDHash to the iOS owner trust bundle.",
        ],
        needed_for_ios27=[
            "Hardware-qualify FigFlashlightLocal loading the plugin in cameracaptured and actual LED operation on iPhone17,1; verify dynamic selector/os_log diagnostics.",
        ],
        requires_ios_binary_analysis=[],
        hardware_qualified="host-built/staged for iOS 27; on-device LED unqualified",
        extra={"selectors_checked": torch_selectors, "ios27_process": "cameracaptured", "legacy_process": "mediaserverd",
               "hardcoded_os_build": "24A446", "hardcoded_target": "arm64e-apple-ios27.0"},
    )

    # 3. Haptics kernel HAP525
    feature(
        "haptics_kernel_hap525", "PM8550B HAP525 vibrator probe, SPMI actuator stream and AudioProbe bridge",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (package / "Nx729jHapticsProbe.cpp.inc", "included by ButtonProbe.cpp; exposes nx_haptics_stream_* API"),
            (package / "Nx729jHaptics.h", "kernel/audio shared API"),
            (package / "AudioProbe.cpp", "haptics bridge ABI revision 2 and sheng_audio_actuator_enabled()"),
            (package / "ShengAudioHaptics.c", "ShengAudio service haptic bridge"),
            (DEVICE / "patches/xnu/sheng-ipados27/zzzzzzzzzzzz-nx-haptics.patch", "commits /product/haptics before launchd"),
        ],
        assumptions=[
            "Kernel defaults nx-haptics=1 and nx-haptics-ios=2 (stage B closed-loop when the D93 tunings file is visible; falls back to stage A if absent); no board boot argument is needed.",
            "HAL actuator device UID Actuator and ShengAudio service option ShengAudioOptionActuator are runtime-side dependencies.",
        ],
        needed_for_ios27=["Rebuild kernel under the iOS profile; no kernel ABI change is needed for HAP525 itself."],
        hardware_qualified="host test passed with HAPTICS_EN sequencing; HAP525 kernel path was built for iPadOS ENTRY110/111; iPhone17,1 hardware haptics pending r13",
    )

    # 4. Haptics iOS ADT node (kernel)
    haptics_patch_text = read_text(DEVICE / "patches/xnu/sheng-ipados27/zzzzzzzzzzzz-nx-haptics.patch") if (DEVICE / "patches/xnu/sheng-ipados27/zzzzzzzzzzzz-nx-haptics.patch").is_file() else ""
    feature(
        "haptics_ios_adt_node", "IODeviceTree:/product/haptics node creation and closed-loop tuning check",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (package / "Nx729jHapticsIos.cpp", "creates /product/haptics when sheng-audio=16 and HAL is visible"),
            (package / "Nx729jHapticsIos.c", "plan rules require actuator + audio service + HAL"),
            (DEVICE / "patches/xnu/sheng-ipados27/zzzzzzzzzzzz-nx-haptics.patch", "checks /Library/Audio/Tunings/D93/Haptics/hapticengineconfig.plist (verified in iPhone17,1 24A446 OS image) and falls back to J120 for iPadOS 27"),
        ],
        assumptions=[
            "iPhone17,1 iOS 27 OS image contains /Library/Audio/Tunings/D93/Haptics/hapticengineconfig.plist; the kernel patch now checks D93 first and keeps J120 as the iPadOS fallback.",
            "Node creation uses standard IODeviceTree product plane; runtime HAL actuator/speaker visibility is tracked under sheng_audio_hal and hardware-qualification remains pending.",
        ],
        needed_for_ios27=[
            "D93 tuning path is visible in the iPhone17,1 OS image; default stage B (closed-loop=1) for CoreHaptics/UIKit feedback, with automatic fallback to stage A if tunings are absent.",
        ],
        requires_ios_binary_analysis=[],
        hardware_qualified="tuning path verified in OS image; on-device unqualified",
    )

    # 5. ShengAudio HAL (output + actuator)
    hal_text = read_text(DEVICE / "hal/ShengAudioPlugIn.c") if (DEVICE / "hal/ShengAudioPlugIn.c").is_file() else ""
    va_uuid = "6776A3C8-2BFF-3918-8FAA-0A284018EB88"
    feature(
        "sheng_audio_hal", "ShengAudio.driver CoreAudio HAL: speaker/headphone output, microphone, and Actuator haptics device",
        "runtime-needed", built_into_kernel=False, staged_in_runtime_addon=True,
        paths=[
            (DEVICE / "hal/ShengAudioPlugIn.c", "VirtualAudio actuator settings patch and CoreAudio plug-in; keeps J120 write path and recognizes iPhone17,1 product 0xa6a1c12b without writing VirtualAudio memory"),
            (DEVICE / "hal/Info.plist", "CFBundleIdentifier org.unixnu.sheng.audio, CFPlugIn factory"),
            (DEVICE / "scripts/ios27-audio-torch-analysis.py", "extracts iPhone17,1 VirtualAudio UUID/product/offsets and host-clock layout evidence"),
            (PROJECT / "work/ios27-source/ios27-audio-torch-24A446.json", "recorded 24A446 VirtualAudio/product evidence"),
            (HERE / "build-sheng-audio-hal.py", "builds arm64e-apple-ios27.0 bundle"),
            (HERE / "stage-nx729j-audio-runtime.py", "adds audio/ShengAudio.driver and appends CDHash; requires torch-staged base"),
            (DEVICE / "patches/xnu/sheng-ipados27/zzyd-sheng-audio-addon-mount.patch", "mounts /private/var/ngpu/audio over /System/Library/Audio/Plug-Ins/HAL"),
            (package / "ShengAudioAbi.h", "kernel/HAL control page ABI revision 2 with actuator and VirtualAudio diagnostics"),
        ],
        assumptions=[
            f"iPhone17,1 and iPadOS VirtualAudio binaries are byte-identical (SHA-256 e7a108fd..., LC_UUID {va_uuid}); iPhone17,1 MGGetProductType is 0xa6a1c12b and Factory switch accepts ProductID 0x2a natively, so the HAL observes the guard and does not write the table on iPhone17,1.",
            "iPadOS J120 path remains unchanged (product 0x80ac7ae0, guard/table/format writes at 0x755eb8/0x755dc0/0x755e10).",
            "CoreAudio AudioGetHostClockFrequency prologue was verified in the iPhone17,1 SystemOS shared cache (0x229caef04, adrp/ldr/ret).",
            "HAL target build passed (ShengAudio.driver CDHash 836def3aa26e45669f0d7fc4efbadcbab14982fa); ios27-runtime-staging.py staged audio/ShengAudio.driver with torch into the iOS addon and owner trust.",
            "The iOS ADT profile now includes the D93AP product-id token so MGGetProductType resolves to 0xa6a1c12b.",
        ],
        needed_for_ios27=[
            "Hardware-qualify audio playback, 3.5 mm jack routing, actuator haptics and VirtualAudio diagnostic markers on iPhone17,1.",
        ],
        requires_ios_binary_analysis=[],
        hardware_qualified="host-built/staged for iOS 27; on-device audio/headphone/haptics unqualified",
        extra={"virtualaudio_ipados_uuid": va_uuid, "virtualaudio_ipados_product": "0x80ac7ae0",
               "virtualaudio_ios_product": "0xa6a1c12b", "virtualaudio_product_id": "0x2a",
               "virtualaudio_ipados_offsets": ["0x37f0a0", "0x755eb8", "0x755dc0", "0x755e10"],
               "hal_contains_arm64e_rebind_disable": "arm64e (iPadOS 27's server)" in hal_text},
    )

    # 6. Audio kernel codec / AudioReach / SoundWire
    feature(
        "audio_kernel_headphone_audioreach", "WCD938x 3.5 mm headphone path, SoundWire RX/TX, WCD938x init, CS35L43 speakers, AudioReach DSP graphs and ShengAudio service",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (package / "Nx729jWcd938x.c", "vendor-derived WCD938x headphone register sequence"),
            (package / "Nx729jHeadphoneProbe.cpp.inc", "included by AudioProbe.cpp; RX macro/SWR/headphone and AudioReach graphs"),
            (package / "ShengAudioReach.c", "AudioReach graph definitions"),
            (package / "ShengAudioService.cpp", "IOKit ShengAudio service consumed by HAL"),
            (package / "AudioProbe.cpp", "sheng-audio=16 enables serving/headphone service and actuator bridge"),
            (package / "AdspProbe.cpp", "ADSP firmware load and DSP service"),
            (package / "ShengCs35l43.c", "existing speaker path (must not be enabled for NX headphone claim)"),
            (gop_script, "compiles AudioProbe, Nx729jWcd938x, ShengAudioReach, ShengAudioHaptics and ShengAudioService into the board archive"),
        ],
        assumptions=[
            "Kernel code is board-specific hardware code driven by sheng-audio=16 and sheng-adsp=2; no iPadOS path/product constants in these files.",
            "Playback endpoint and headphone route remain hardware-unqualified; handoff ENTRY107/111 says jack discovery only/not confirmed.",
        ],
        needed_for_ios27=["Rebuild under iOS profile; stage compliant ShengAudio HAL and trust entry on iOS runtime; hardware-test 3.5 mm playback."],
        hardware_qualified="unqualified on all profiles; do not claim headphone audio works",
    )

    # 7. Fan / side switch / ringer / LED / sysctls
    feature(
        "fan_kernel_control", "PM8550 LPG fan control, game-switch polling and kern.nx_fan / kern.nx_switch_mode sysctls",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (package / "Nx729jFanProbe.cpp.inc", "included by ButtonProbe.cpp; fan PMIC/LPG/GPIO and switch thread"),
            (package / "NxControlSysctl.c", "kern.nx_led / nx_fan / nx_switch_mode / nx_ringer sysctl handlers"),
            (package / "ButtonProbe.cpp", "calls nx_fan_probe() from sheng-buttons=1 and implements nx_control_get/set"),
            (DEVICE / "board.toml", "kernel_args sheng-buttons=1, sheng-fan not overridden; default follows board switch"),
        ],
        assumptions=[
            "Fan defaults to vendor fan-switch mode (gSideSwitchMode=0); iOS ring/silent mode requires userspace writing kern.nx_switch_mode=1.",
            "No iPadOS-specific path or product ID in the fan control path.",
        ],
        needed_for_ios27=["Kernel compiled under iOS profile; if iOS userspace should control fan/LED/side-switch, expose sysctl tooling or board-default policy in a separate iOS adaptation."],
        hardware_qualified="unqualified on iOS 27",
    )
    feature(
        "back_led_kernel_control", "Awinic AW22xxx back RGB LED effects and kern.nx_led sysctl",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (package / "Nx729jLedProbe.cpp.inc", "included by ButtonProbe.cpp; effect table and AW22xxx I2C programming"),
            (package / "NxControlSysctl.c", "kern.nx_led effect control"),
            (DEVICE / "board.toml", "sheng-buttons=1 enables nx_led_probe()"),
        ],
        needed_for_ios27=["Kernel compiled under iOS profile; no iOS runtime requirement unless a userspace LED daemon is added."],
        hardware_qualified="unqualified on iOS 27",
    )
    feature(
        "side_switch_ringer", "Side-switch HID report 2 bit 4 ring/silent reporting and ADT product capability",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (package / "Nx729jFanProbe.cpp.inc", "maps game switch to fan or iOS ring/silent based on kern.nx_switch_mode"),
            (package / "ButtonProbe.cpp", "nx_buttons_ringer_changed sends report 2 bit 4 with held button mask"),
            (DEVICE / "board.toml", "adt.buttons function-button-ringerab=1 and sheng-buttons=1"),
            (DEVICE / "patches/xnu/sheng-ipados27/zzzz-sheng-ipados27-bringup.patch", "HID/ADT button behavior inherited from Sheng"),
        ],
        assumptions=[
            "Default gSideSwitchMode=0 means the physical switch controls fan; iOS ringer requires kern.nx_switch_mode=1.",
            "Board ADT sets function-button-ringerab=1; iOS 27 SpringBoard/Telephony ring/silent consumption of report 2 bit 4 is not iOS-qualified.",
        ],
        needed_for_ios27=["Verify iOS 27 HID ringer-switch consumption; decide default side-switch mode for iPhone profile without changing iPadOS path."],
        hardware_qualified="unqualified on iOS 27; iPadOS behavior not independently hardware-qualified in handoff",
    )

    # 8. Touch/buttons/HID
    feature(
        "touch_buttons_hid", "Goodix/Novatek touch, power/volume buttons, HID input and gesture/edge support",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (package / "TouchProbe.cpp", "includes Nx729jGoodixTouch.cpp; compiled by build-nx729j-source-input.py"),
            (package / "Nx729jGoodixTouch.cpp", "NX729J touch controller bring-up"),
            (package / "ButtonProbe.cpp", "PMIC power/volume buttons via armcpu_spi IRQ"),
            (HERE / "build-nx729j-source-input.py", "compiles ShengHidInput + ShengInputTransport per selected source pin"),
            (DEVICE / "drivers/ShengHidInput/NativeHidInput.cpp", "touchOnly digitizer device and touch report publisher"),
            (package / "HidInputProbe.cpp", "sheng-touch-split creates a separate Digitizer/Touch Screen IOHIDDevice"),
            (HERE / "hid-device-24A446-d94ap.json", "iPhone17,1 IOHIDDevice ABI fixture"),
            (gop_script, "selects hid-device-24A446-d94ap.json when UNIXNU_ROOT_OS_UUID is iPhone17,1"),
        ],
        assumptions=[
            "build-nx729j-source-input.py reads raw board.toml board.os_profile (iPadOS) if --profile is not passed by build-gop; both profiles currently pin identical IOHIDFamily/IOStorageFamily sources, so compile pins match by coincidence, not by explicit iOS selection.",
            "Kernel boot args sheng-touch=4, sheng-touch-hid=1, sheng-touch-split=1, sheng-buttons=1, offline-hid-input=1; the split publishes a separate Digitizer/Touch Screen IOHIDDevice (Built-In/DisplayIntegrated) instead of sending touch through the combined keyboard+touch collection that iOS 27 rejected as null digitizer events.",
        ],
        needed_for_ios27=[
            "Make build-gop/src-input pass the selected iOS profile explicitly (safe new wrapper/flag or audit check), even though source pins currently match.",
            "Verify split touch digitizer reports, touch mapping, multi-finger gestures and absence of null digitizer events on iOS 27; ABI fixture d94ap is staged via ios override.",
        ],
        hardware_qualified="unqualified on iOS 27; r12 combined HID produced null digitizer events, split path pending r13; touch/IRQ qualified on iPadOS ENTRY89/100",
    )

    # 9. Display / brightness
    feature(
        "display_brightness_panel", "NX729J OLED panel, backlight, panel mode/refresh tables, display timing and legacy display backend",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (package / "Nx729jOledBacklight.cpp", "OLED brightness protocol included by AppleARMBacklight.cpp"),
            (package / "AppleARMBacklight.cpp", "includes Nx729jOledBacklight.cpp and drives IOMFB backlight"),
            (package / "BacklightProbe.cpp", "sheng-backlight=1 entry point"),
            (package / "DisplayTimingProbe.cpp", "display timing diagnostics"),
            (package / "Nx729jPanelModes.h", "generated from NX vendor DTS by prepare-nx729j-panel-modes.py"),
            (HERE / "prepare-nx729j-display.py", "generates display resources"),
            (gop_script, "binds Legacy display backend to d94ap iOS ABI when selected"),
            (DEVICE / "scripts/legacy-display-24A446-d94ap.json", "reviewed iPhone17,1 IOMobileFramebufferLegacy ABI"),
        ],
        assumptions=[
            "Panel/brightness kernel path is profile-agnostic and uses board vendor DTS values; d94ap display ABI is selected by root OS UUID.",
            "r13 renders natively at the physical 1116x2480 panel: nx-ios27-scale is absent, so NativeLegacyDisplay reports 1116x2480 and the board 62/67 scaling/letterbox/touch-remap guard remains dormant.",
            "iOS profile kernel_args sets offline-legacy-unit-scale=3, sheng-fb-gpu=1, sheng-dpu-scanout=2 and sheng-touch-split=1, restoring GPU handoff/DPU direct scanout at native geometry; iPadOS defaults remain unchanged.",
            "iOS identity overrides display-corner-radius to 0/1 (square corners) and removes island-notch-location so MobileGestalt DeviceSupportsDynamicIsland evaluates false; iPhone17,1 artwork traits (subtype 2622, scale 3, phone idiom) are retained for UIKit/SpringBoardHome.",
            "Panel 120 Hz mode is active on hardware (r12 selected=120, frames-after=111Hz); boot args sheng-vsync=120, nx-panel-hz=120, sheng-vsync-fixed=1 are shared.",
        ],
        needed_for_ios27=["Hardware-test native 1116x2480 layout, square corners/no Dynamic Island, split touch mapping, direct GPU/DPU scanout performance, brightness and panel modes on iOS."],
        hardware_qualified="r12 first visible iOS 27 UI; brightness user-confirmed on iPadOS ENTRY93, 120 Hz active in r12 log; r13 native display/identity pending hardware test",
    )

    # 10. Battery / charging
    feature(
        "battery_charger", "Battery IOPMPowerSource, charger/battery manager over ADSP and GLINK/QRTR",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (package / "BatteryProbe.cpp", "probe started by sheng-battery=1 and sheng-adsp=2"),
            (package / "ShengBattery.cpp", "IOPMPowerSource battery consumer"),
            (package / "ShengBattmgr.c", "battery manager protocol"),
            (package / "AdspProbe.cpp", "ADSP firmware and GLINK/QRTR transport"),
            (package / "WifiFirmware.c", "firmware file reader for WLAN/BT/ADSP paths (compiled into source-storage)"),
            (gop_script, "compiles battery and ADSP probes into board archive"),
        ],
        assumptions=[
            "Battery path is board hardware code; no iPadOS product/path constants.",
            "UI battery/charging indication on iOS 27 must be verified after iOS boot; iOS data migration/Data seed changes may affect initial state.",
        ],
        needed_for_ios27=["Rebuild under iOS profile; stage iOS runtime; hardware-test battery/charging indication on iOS 27."],
        hardware_qualified="unqualified on iOS 27; battery confirmed on iPadOS ENTRY86/92",
    )

    # 11. GPU kernel firmware + runtime Metal
    feature(
        "gpu_kernel_adreno740_firmware", "Adreno740 kernel accelerator, GMU/SMMU, GPU firmware pinning and NX SMMU DMA arena",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (HERE / "prepare-nx729j-gpu-firmware.py", "pins NX GPU firmware hashes before fetch-adreno-inputs.py"),
            (HERE / "prepare-sheng-gmu.py", "prepares GMU data"),
            (HERE / "prepare-sheng-gpu-smmu.py", "prepares GPU SMMU"),
            (HERE / "prepare-sheng-gmu-votes.py", "prepares GMU votes"),
            (HERE / "build-adreno740-kits.py", "builds Adreno740 kits"),
            (HERE / "build-adreno740-accelerator.py", "builds accelerator with ABI staged by stage-nx729j-ios-abi.py"),
            (DEVICE / "scripts/ioaccelerator-base-abi-24A446-d94ap.json", "reviewed iPhone17,1 accelerator ABI fixture"),
            (DEVICE / "board.toml", "ios override archives include all GPU/firmware preparation steps"),
        ],
        assumptions=[
            "iOS override stages d94ap accelerator ABI by root OS UUID; GPU kernel source is shared with iPadOS.",
            "ENTRY106/107 SMMU 72 MiB WLAN/DMA arena change is in shared kernel source.",
        ],
        needed_for_ios27=["Rebuild kernel under iOS profile with ios ABI staging; GPU runtime plugin must be staged into iOS addon."],
        hardware_qualified="unqualified on iOS 27; GPU/Metal qualified on iPadOS ENTRY92-100",
    )
    metal_plugin = CORE / "drivers/AdrenoMetal/NativeAdrenoMetalPlugin.mm"
    metal_text = read_text(metal_plugin) if metal_plugin.is_file() else ""
    metal_offsets = [off for off in ("0x184461838", "0x184461928", "0x1e701bdd9", "0x1e7021014",
                                     "0x1e7021104", "0x1e702116c", "0x1846dce88") if off in metal_text]
    feature(
        "gpu_metal_runtime_plugin", "NativeAdrenoMetal.bundle Metal runtime add-on (r11 AdrenoMetal/Turnip; r12 NativeMetal main+PR #74)",
        "runtime-needed", built_into_kernel=False, staged_in_runtime_addon=True,
        paths=[
            (metal_plugin, "r11 per-process AdrenoMetal plugin; per-cache-UUID QuartzCoreSites table ported from UniXNU-aston includes iPadOS CE33B2BA, iPhone17,2 1892D244 and iPhone17,1 D199BC05 (iPhone17,1 sites verified identical to iPhone17,2)"),
            (CORE / "scripts/build-adreno-metal-plugin.py", "--target ios27 builds arm64e-apple-ios27.0 bundle with Turnip (r11 rollback path)"),
            (CORE / "scripts/build-boot-runtime.py", "ios27 target builds GPU addon with make-gpu-addon.py --publish --no-daemon; wallpapers override [] for iOS profile"),
            (CORE / "scripts/build-adreno740-accelerator.py", "uses build/gpu-analysis/ioaccelerator-base-abi-24A446.json staged by stage-nx729j-ios-abi.py"),
            (WORK / "NativeMetal/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm", "NativeMetal standalone Metal frontend built for arm64e iOS 27 from upstream main aaaa1f9 + open PR #74 76d563d + NX platform commits 906db14/873f060/b795c5b"),
            (HERE / "build-native-metal-ios27.py", "host build script: Rust 1.98 arm64e iOS27 staticlib (real IOKit transport/PM4/AIR FFI), C++20 air-to-nir + pm4-a740 + Mesa 85fda3b, PAC rewrite, 4 KiB signed flat bundle; verifies no Vulkan/Turnip linkage and NMAIRPK1 loader symbol"),
            (DEVICE / "package/Nx729jNativeMetalIos27Glue.mm", "NX iOS27 display glue reused from AdrenoMetal: CA compression prefs, backboardd BGRA/EDR env and UUID-keyed QuartzCore option/framebuffer writes"),
            (HERE / "ios27-stage-nx729j-nativemetal-runtime.py", "replaces old AdrenoMetal/Turnip addon entries with NativeMetal bundle (drops libvulkan_freedreno.dylib), preserves all other addon entries and original trust modules, appends new executable CDHash"),
            (PROJECT / "out/nx729j-ios27-package-r12/manifest.json", "r12 host-built image manifest (NativeMetal bundle; unflashed; phone_tested=false)"),
        ],
        assumptions=[
            "NativeAdrenoMetalPlugin.mm now keys QuartzCore addresses to the running dyld shared cache UUID; iPhone17,1 cache " + IOS_MAIN_CACHE_UUID + " uses the same sites as iPhone17,2 (verified from SystemOS image; see scripts/ios27-quartzcore-cache-sites.py).",
            "build-adreno-metal-plugin.py only has targets ios (arm64 iOS17) and ios27 (arm64e iOS27); same target name is reused for iOS and iPadOS 24A446.",
            "build-boot-runtime.py iOS runtime with wallpapers=[] produces GPU addon/turnip only; it does not include torch/audio/WLAN/AppSync staging.",
            "The existing iPadOS owner-trust.bundle and runtime93/107/110 addon files cannot be reused directly because iOS original trust caches and OS volume differ.",
            "r12 replaces the r11 AdrenoMetal/Turnip bundle with UniXNU/NativeMetal main+PR #74 (NMAIRPK1 pack loader, AIR→NIR→IR3, PM4, unlocked submit/PRI 48R executor) compiled for real arm64e iOS27 IOKit tunnel transport; vendor/Turnip dylib is removed. PR #74's absent Mesa 85fda3b helpers (ir3_nir_cap_icache_loop_unroll, ir3_sched_set_tight_sy_cap) have no-op compatibility shims preserving upstream main's pinned-Mesa behavior. Flat iOS publish-marker resolution fixed in b795c5b (marker at addons/NativeAdrenoMetal.publish). Plugin CDHash 50cce377f9c378a76e1d29d27d0a9c8f7e844ba1; addon 7afc3491...f2ca0; trust 9 modules (8 original unchanged + new CDHash).",
            "r12 native addon (79 entries, 75 preserved byte-identical) still carries the five SILManager assets and all prior r11 features; r11 package/runtime remain as rollback.",
        ],
        needed_for_ios27=[
            "Flash r12 only to boot_b when requested; hardware-qualify NativeMetal SpringBoard/UI boot, AIR shader compilation/cache, MTLHeap/UBWC4 paths, display scaling/1206x2622 composition and GPU stability on iPhone17,1.",
            "Prior r11 framework steps (adreno-metal/Turnip base addon and owner trust) remain the starting point for r12 staging; fresh full-runtime rebuilds must re-run the r11 staging chain then ios27-stage-nx729j-nativemetal-runtime.py.",
        ],
        requires_ios_binary_analysis=[],
        hardware_qualified="host-verified build/sign/staging/trust and iPhone17,1 cache sites; r12 flashed and rendered first visible iOS 27 UI with no GPU hangs but sluggish/froze (display scaling/touch/compile causes); r13 pending hardware test",
        extra={"quartzcore_cache_uuids": ["CE33B2BA-2EBB-3B58-A04E-1953E12112AE", "1892D244-891C-3C95-A09A-2810410FDCF8", IOS_MAIN_CACHE_UUID],
               "ios_shared_cache_uuid": IOS_MAIN_CACHE_UUID,
               "existing_ipados_cache_work_note": rel(PROJECT / "work/ios27-source/quartzcore-iphone17-1-d199bc05"),
               "nativemetal_source_commit": "b795c5b8f961934daf91aac19b670eb61da3c063",
               "nativemetal_upstream_base": "76d563d0354f72b1336e67c52d507fd36b90513a",
               "nativemetal_plugin_cdhash": "50cce377f9c378a76e1d29d27d0a9c8f7e844ba1",
               "r12_image": "out/nx729j-ios27-package-r12/nx729j-ios27-entry-12.img",
               "r12_image_sha256": "6e7f538efe02fb1f02b3723b9e0c82e9715f648ae5485424d9f75109714d2f30",
               "r13_image": "out/nx729j-ios27-package-r13/nx729j-ios27-entry-13.img",
               "r13_image_sha256": "5c8ded20312478d01d3a0a031fe66f5481c89c4222900c97c4bc3eead6da52c1",
               "r13_kernel_sha256": "56b041559ee0799da433f03319c33ffdc9ebfeb8bdb91afb2c0515a6472bc71f",
               "r14_image": "out/nx729j-ios27-package-r14/nx729j-ios27-entry-14.img",
               "r14_image_sha256": "339d1d8ec0aa03a874d0f7deba9420925b020a5096855e61a239c5f695e3aa42",
               "r14_kernel_sha256": "7e0504748f60d7c29d54fd5e2854f27c66500cf64eb5502a4d1b7648fb01ac17"},
    )

    # 12. WLAN kernel
    feature(
        "wlan_kernel_driver", "WCN7850 PCIe/MHI power, Ath12k driver and WifiNet kernel control/association events",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (package / "WifiProbe.cpp", "WCN7850 power/PCIe/MHI stages for sheng-wifi=5"),
            (package / "WifiNet.cpp", "native WLAN control/scan/association/event bridge"),
            (package / "WifiFirmware.c", "firmware reader"),
            (DEVICE / "scripts/build-ath12k-wifi.py", "compiles Ath12kWifi module objects into board archive"),
            (DEVICE / "drivers/Ath12kWifi", "pinned native WLAN driver/userspace source"),
            (DEVICE / "patches/xnu/sheng-ipados27/sheng-wifi-launchd-cache.patch", "mounts /private/var/ngpu/xpc over /System/Library/xpc and wifi-bin over /usr/libexec"),
            (DEVICE / "patches/xnu/sheng-ipados27/sheng-wifi-association-event.patch", "IO80211 association event support"),
            (DEVICE / "board.toml", "kernel_args sheng-wifi=5"),
        ],
        assumptions=[
            "Kernel code is shared; launchd cache patch assumes paths /System/Library/xpc/launchd.plist and /System/Library/xpc/foreground_user_endpoints.plist exist on the selected OS root.",
            "Userspace supplicant is built with target ios (arm64e-apple-ios27.0 in build-wifi-userspace.py) and must be staged as wifi-bin/unixnu-wpa_supplicant for the kernel overlay.",
            "WLAN hardware remains unqualified; handoff ENTRY108 panic/ENTRY107 restore.",
        ],
        needed_for_ios27=["Rebuild kernel under iOS profile; verify iOS OS volume contains the launchd cache and foreground_user_endpoints visible path; stage signed supplicant+launchd cache+firmware in iOS addon."],
        hardware_qualified="unqualified; WLAN failed/panicked on iPadOS test images",
    )

    # 13. WLAN runtime
    wifi_stage = HERE / "stage-nx729j-wifi-runtime.py"
    wifi_stage_text = read_text(wifi_stage) if wifi_stage.is_file() else ""
    new_wifi = HERE / "ios27-stage-wifi-runtime.py"
    feature(
        "wlan_runtime_service", "Signed unixnu-wpa_supplicant, WCN7850 firmware and merged/signed launchd cache in addon",
        "runtime-needed", built_into_kernel=False, staged_in_runtime_addon=True,
        paths=[
            (HERE / "build-wifi-userspace.py", "builds signed supplicant, firmware, launchd job and report.json target ios27"),
            (wifi_stage, "existing iPadOS staging script: defaults to runtime93 and /private/tmp/nx729j-os-24A446 launchd.plist fallback"),
            (new_wifi, "NEW iOS staging helper: requires iOS Data UUID base and explicit iOS OS root, never overwrites"),
            (DEVICE / "firmware/wcn7850/manifest.json", "pinned WCN7850 amss/m3/board-2 firmware manifest"),
            (DEVICE / "package/WifiFirmware.h", "SHENG_WIFI_FIRMWARE_PREFIX firmware/ath12k/WCN7850/hw2.0"),
        ],
        assumptions=[
            "Existing stage-nx729j-wifi-runtime.py is hardcoded to iPadOS runtime93 and falls back to /private/tmp/nx729j-os-24A446/System/Library/xpc/launchd.plist; it must not be run against a new iOS base.",
            "New ios27-stage-wifi-runtime.py merges the owner Wi-Fi job into the launchd cache read from the explicit iOS OS root, signs it detached, stages wifi-bin/etc/wifi/daemons/firmware/xpc and appends CDHashes to a copy of the iOS owner trust bundle.",
            "WLAN hardware/service behavior on iOS 27 is unqualified and requires a fresh iOS boot.",
        ],
        needed_for_ios27=[
            "Provide a mounted/extracted iPhone17,1 OS root (043-70165-666.dmg) to ios27-stage-wifi-runtime.py --os-root; verify /System/Library/xpc/launchd.plist and foreground_user_endpoints.plist exist.",
            "Use the iOS base runtime built from iOS trust components (StaticTrustCache, Cryptex1,SystemTrustCache, Cryptex1,AppTrustCache); do not reuse iPadOS owner-trust.bundle.",
            "Verify launchd cache acceptance/service start on iOS 27 hardware; check WifiNet/IO80211 association event contract on iOS 27.",
        ],
        requires_ios_binary_analysis=[
            "If iOS 27 launchd's cached-plist parser or service policy differs from iPadOS 27, inspect iOS launchd/loose ends; confirm supplicant entitlements still accepted on iOS.",
        ],
        hardware_qualified="unqualified on iOS 27; WLAN unqualified on iPadOS",
        extra={"existing_script_hardcoded_ipados_tmp_launchd": "/private/tmp/nx729j-os-24A446" in wifi_stage_text,
               "existing_script_default_base": "out/nx729j-peripherals/runtime93" if "runtime93" in wifi_stage_text else None,
               "new_ios_helper": rel(new_wifi)},
    )

    # 14. AppSync kernel + runtime
    feature(
        "appsync_kernel_patches", "AppSync runtime bind mounts and dynamic user-code trust",
        "kernel-only", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (DEVICE / "patches/xnu/sheng-ipados27/sheng-appsync-runtime.patch", "mounts /private/var/ngpu/appsync/{lib,libexec,helper,coreservices} over system paths when appsync=1"),
            (DEVICE / "patches/xnu/sheng-ipados27/sheng-appsync-user-trust.patch", "validated user application CodeDirectory trust when appsync=1"),
            (DEVICE / "patches/xnu/series-source", "both AppSync patches are in device series-source"),
            (DEVICE / "board.toml", "kernel_args appsync=1 shared by iOS profile"),
        ],
        assumptions=[
            "Kernel mounts use fixed system paths /usr/lib, /usr/libexec, /System/Library/CoreServices and /private/var/ngpu/appsync; path layout expected the same on iOS 27 but unverified.",
            "AppSync is enabled globally in board kernel_args including iOS profile.",
        ],
        needed_for_ios27=["Rebuild kernel under iOS profile; build/stage an iOS-specific AppSync adapter and trust entries."],
        hardware_qualified="unqualified on iOS 27",
    )
    appsync_build = UNIXNU / "scripts/appsync/build.py"
    appsync_build_text = read_text(appsync_build) if appsync_build.is_file() else ""
    feature(
        "appsync_runtime_adapter", "UniXNUAppSync.dylib, ldid signer, installd/backboardd/SpringBoard/helper adapter and trust",
        "runtime-needed", built_into_kernel=False, staged_in_runtime_addon=True,
        paths=[
            (appsync_build, "build.py has explicit iPadOS and ios-27.0.1-24A446-iphone16pro profiles with SystemVersion preflight and separate pin tables (the four 24A446 executables are byte-identical between iPadOS and iPhone17,1 OS images)"),
            (HERE / "ios27-stage-nx729j-appsync-runtime.py", "profile-guarded wrapper around stage-nx729j-appsync-runtime.py (--expected-profile ios-27.0.1-24A446-iphone16pro)"),
            (HERE / "stage-nx729j-appsync-runtime.py", "adds appsync/ prefixes to addon and trust; asserts report target ios27/build 24A446 and optional expected profile"),
            (DEVICE / "scripts/ios27-check-appsync.py", "read-only iPhone17,1 OS/build verification helper"),
            (PROJECT / "work/ios27-source/appsync-iphone17-1/report.json", "host-built iPhone17,1 iOS 27 adapter output (signed Mach-Os, all user bundles, dynamic user trust, signature repair)"),
            (DEVICE / "patches/xnu/sheng-ipados27/sheng-appsync-runtime.patch", "kernel expects appsync/{lib,libexec,helper,coreservices} addon prefixes"),
        ],
        assumptions=[
            "iPhone17,1 and iPadOS 24A446 installd/backboardd/MobileInstallationHelperService/SpringBoard executables are byte-identical; only SpringBoard.app resources differ and are copied from the selected OS root.",
            "AppSync build output for iPhone17,1 is complete and signed at work/ios27-source/appsync-iphone17-1; host tests passed (Mach-O/macho guards, kernel trust host test, iOS OS/build check, fixture staging).",
            "stage-nx729j-appsync-runtime.py remains backward-compatible for iPadOS; ios27-runtime-staging.py uses the profile-guarded wrapper.",
        ],
        needed_for_ios27=[
            "Run ios27-runtime-staging.py --appsync-built work/ios27-source/appsync-iphone17-1 after the iOS runtime base is built; stage appsync/{lib,libexec,helper,coreservices} and append its CDHashes to the new iOS owner trust bundle; hardware-qualify app installation/boot.",
        ],
        requires_ios_binary_analysis=[],
        hardware_qualified="host-built/verified adapter; on-device iOS unqualified",
        extra={"upstream_pins_iPadOS24A446": "PINS = {" in appsync_build_text,
               "ios_profile_table_present": "ios-27.0.1-24A446-iphone16pro" in appsync_build_text,
               "ios_built_report": rel(PROJECT / "work/ios27-source/appsync-iphone17-1/report.json"),
               "upstream_build_path": rel(appsync_build)},
    )

    # 15. Bluetooth (presented as missing/unwired)
    gop_text_for_bt = gop_text
    board_args = board.get("payload", {}).get("kernel_args", [])
    bt_in_series = any("bluetooth" in line for line in series_entries)
    feature(
        "bluetooth_kernel_probe_qca", "QcaBluetooth/SM8550 UART probe, gated WCN Bluetooth firmware download and BluetoothProbe",
        "missing", built_into_kernel=False, staged_in_runtime_addon=False,
        paths=[
            (package / "BluetoothProbe.cpp", "kernel probe with sheng-bluetooth boot arg; not compiled by build-gop-legacy-display-27.py"),
            (package / "BluetoothFirmware.c", "firmware reader compiled into source-storage only"),
            (HERE / "build-qca-bluetooth.py", "build script exists but is not invoked by board.toml archives or build-gop"),
            (DEVICE / "drivers/QcaBluetooth", "component checkout exists"),
            (DEVICE / "patches/xnu/sheng-ipados27/sheng-bluetooth-runtime.patch", "patch exists but is NOT in devices series-source"),
            (DEVICE / "patches/xnu/sheng-ipados27/sheng-bluetooth-exit-diagnostic.patch", "patch exists but is NOT in devices series-source"),
        ],
        assumptions=[
            "No sheng-bluetooth boot argument is present in board.toml kernel_args.",
            "Bluetooth kernel code and runtime staging are not wired into the active shared kernel archive on either profile; treat as pending/unimplemented rather than an iOS regression.",
        ],
        needed_for_ios27=[
            "Wire BluetoothProbe + QcaBluetooth objects into build-gop/board archives, add bluetooth runtime patches to series-source, add board boot arg, and stage Bluetooth runtime/launchd/trust for iOS.",
        ],
        hardware_qualified="unqualified; not wired into active build",
        extra={"in_gop_compile": "BluetoothProbe.cpp" in gop_text_for_bt, "in_series_source": bt_in_series,
               "boot_arg_present": any("sheng-bluetooth" in arg for arg in board_args)},
    )
    feature(
        "bluetooth_runtime", "Native QcaBluetooth userspace, launchd Bluetooth/BlueTool jobs and firmware staging",
        "missing", built_into_kernel=False, staged_in_runtime_addon=False,
        paths=[
            (HERE / "build-bluetooth-userspace.py", "stages signed bluetoothd/BlueTool/firmware/report target ios27"),
            (HERE / "stage-bluetooth-firmware.py", "stages pinned sheng Bluetooth firmware"),
            (DEVICE / "scripts/check-bluetooth-runtime.py", "iPadOS-oriented verification expects runtime inputs.json base and iPadOS profile merge"),
            (DEVICE / "firmware/bluetooth/manifest.json", "pinned Bluetooth firmware manifest if present"),
        ],
        assumptions=[
            "No board.toml payload.runtime bluetooth_tool/wifi_tool fields are configured for iOS; no run-nx729j-hardware script stages Bluetooth.",
            "check-bluetooth-runtime.py merges the iPadOS-27 profile and expects the iPadOS seed record; adaptation to iOS profile is pending.",
        ],
        needed_for_ios27=["Wire Bluetooth runtime into the iOS runtime build or ios27 staging wrapper, adapt launchd job overrides for iOS 27, stage firmware/launchd/trust, and hardware-qualify Bluetooth."],
        hardware_qualified="unqualified; not staged",
    )

    # 16. iOS profile kernel build orchestration / runtime base
    package_entry = HERE / "package-nx729j-entry106.py"
    hardware_milestone = HERE / "build-nx729j-hardware-milestone.py"
    feature(
        "ios_kernel_build_orchestration", "iOS profile selection, root policies, d94ap ABI staging and kernel archive plan",
        "runtime-needed", built_into_kernel=True, staged_in_runtime_addon=False,
        paths=[
            (board_path, "os_overrides." + IOS_PROFILE + " selects iOS policies/ABI/wallpaper=[]/root UUID, D93AP product-id, native 1116x2480 display args, split touch, square corners/no Dynamic island overrides and overlay_tool/spaceattributiond gate"),
            (profile_path, "iPhone17,1 27.0.1 24A446 profile pins kernelcache, trust caches, OS/SystemOS UUIDs"),
            (IOS_POLICY / "OS/verification.json", "owner-signed OS root policy verification"),
            (IOS_POLICY / "SystemOS/verification.json", "owner-signed SystemOS root policy verification"),
            (ios_cfg_path, "nx729j_ios27_defconfig carries iOS Data UUID, iOS profile, DEAD_STRIP/RELOCATE_CONST_SECTIONS for the tight iPhone17 fileset layout"),
            (DEVICE / "scripts/package-nx729j-ios27.py", "host-only iOS payload + embedded boot image packager (uses preserved platform seed; never touches phone)"),
            (DEVICE / "scripts/build-nx729j-embedded-entry.py", "backward-compatible --os/--image-prefix options now emit iOS image without changing iPadOS defaults"),
            (PROJECT / "out/nx729j-ios27-package/manifest.json", "host-built iOS 27 boot image manifest (unflashed; phone_tested=false)"),
            (package_entry, "legacy iPadOS package helper retained unchanged; iOS uses package-nx729j-ios27.py"),
            (hardware_milestone, "legacy iPadOS milestone builder retained unchanged"),
            (HERE / "build-nx729j-source-input.py", "source-input builder derives profile from raw board.toml board.os_profile (iPadOS) unless --profile given"),
        ],
        assumptions=[
            "Board os_profile stays iPadOS by default; iOS is selected with --os ios-27.0.1-24A446-iphone16pro, and package-nx729j-ios27.py uses that profile explicitly.",
            "Host kernel/runtime/payload/image build completed 2026-12-15: iOS kernel SHA-256 1cda9142...0703 (prelinked 92M), runtime-staged 75 addon entries/8 trust modules, payload 192 MiB, boot image out/nx729j-ios27-package/nx729j-ios27-entry-01.img.",
            "iPhone17,1 kernelcache fileset has less native slack than iPadOS: XNU_DEAD_STRIP and XNU_RELOCATE_CONST_SECTIONS=1 (set in nx729j_ios27_defconfig) plus fileset_layout.py's fallback mapping of native __DATA into an extended __KLDDATA root mapping were required; iPadOS layout remains unchanged when it fits.",
            "No phone flash/boot has been performed; hardware qualification remains for the user.",
        ],
        needed_for_ios27=[
            "User-authorized flash to boot_b only and hardware test on iPhone17,1; preserve slot A/ABL/userdata/unixnu seed.",
            "Hardware-qualify display scaling/touch, WLAN, audio/headphone, haptics, torch/cameracaptured, fan/LED/side-switch, AppSync, and enable/qualify cellular modem+IPA.",
        ],
        requires_ios_binary_analysis=[],
        hardware_qualified="host-built iOS image ready; no on-device boot/flash yet",
        extra={"ios_profile": IOS_PROFILE, "ios_defconfig": ios_cfg_name,
               "ios_root_policies_staged": (IOS_POLICY / "OS/vector").exists() or (IOS_POLICY / "OS/manifest.header.bin").exists(),
               "ios_kernel_sha256": "1cda91421b46e03586921b8f88841f1337b1812263b752d02aaf0a8857a70703",
               "ios_image": "out/nx729j-ios27-package/nx729j-ios27-entry-01.img",
               "hardcoded_os27_in_package_scripts": "--os 27" in read_text(package_entry) if package_entry.is_file() else False,
               "hardcoded_os27_in_milestone": "--os 27" in read_text(hardware_milestone) if hardware_milestone.is_file() else False},
    )

    # 17. Runtime base overlays / trust
    feature(
        "ios_runtime_base_launchd_overlays", "iOS runtime base overlays (InterfaceNamer, spaceattributiond gate, launchd cache) and fresh owner trust",
        "runtime-needed", built_into_kernel=True, staged_in_runtime_addon=True,
        paths=[
            (CORE / "scripts/build-boot-runtime.py", "port of UniXNU-aston unixnu-patches/0003+0004: overlay_tool adds owner overlay directories to the GPU addon; launchd_job_device_tree drops selected _LimitLoadToDeviceTree keys in the merged launchd cache"),
            (DEVICE / "scripts/nx729j-runtime-overlays.py", "device overlay tool: writes InterfaceNamer Info.plist with WaitStackTimeout 5.0 and WaitQuietTimeout 10.0 (verified against the iPhone17,1 24A446 OS image; stock plist carries neither key) and stages the five stock SILManager manifest files under preboot/Cryptexes/ExclaveOS/.../SILManagerAssets.framework (visible via native_cryptex_os_view's /private/var/ngpu/preboot union over /private/preboot)"),
            (DEVICE / "scripts/ios27-stage-nx729j-silmanager-runtime.py", "stages those stock SILManager assets into an already-built runtime addon while preserving every existing entry and owner trust module"),
            (DEVICE / "patches/xnu/sheng-ipados27/nx-interface-namer-overlay.patch", "kernel mount of /private/var/ngpu/ifnamer over /System/Library/SystemConfiguration/InterfaceNamer.bundle, preserving the sealed _CodeSignature lower entry"),
            (DEVICE / "board.toml", "iOS override sets payload.runtime.overlay_tool and launchd_job_device_tree=['com.apple.spaceattributiond']; trust_components includes all three iPhone trust caches"),
            (DEVICE / "scripts/ios27-stage-wifi-runtime.py", "iOS Wi-Fi launchd cache merge passes the board launchd_job_device_tree list (spaceattributiond gate present on iPhone17,1 OS launchd.plist and verified in host test)"),
            (CORE / "profiles/os" / IOS_PROFILE / "profile.toml", "iOS profile fetch list has all three trust caches and OS/SystemOS root UUIDs"),
        ],
        assumptions=[
            "Overlay_tool and launchd_job_device_tree are ported from UniXNU-aston unixnu-patches/0003/0004; host test against the mounted iPhone17,1 OS image confirmed InterfaceNamer bundle id, timeouts insertion, spaceattributiond filesystems:e-apfs gate and preservation of all other gated jobs. The same tool now stages the stock SILManager manifest assets under preboot/Cryptexes/ExclaveOS/... for the existing native_cryptex_os_view /private/preboot union mount (no new kernel patch): SILManagerIndicatorTypeIDFromName() needs them or QuartzCore raises CASecureIndicatorLayerInvalidName during SpringBoard startup.",
            "Existing iPadOS owner-trust.bundle/ENTRY107/110/111 runtime cannot be reused: iOS trust components and OS image hashes differ and a new owner-signed trust bundle is required.",
            "iOS profile sets wallpapers=[] (no iPadOS27 wallpaper overlay resources) so wallpaper mount assets are absent unless a new iOS wallpaper adaptation is added.",
        ],
        needed_for_ios27=[
            "Build the iOS base runtime with iOS trust components and a fresh owner-trust.bundle from the iPhone17,1 OS image; then run ios27-runtime-staging.py and hardware-qualify configd InterfaceNamer publishing/Settings launch.",
        ],
        requires_ios_binary_analysis=[],
        hardware_qualified="host-only verified overlay/gate on iPhone17,1 OS image; on-device unqualified",
        extra={"interface_namer_overlay_found": True, "spaceattributiond_gate_found": True,
               "ipados_runtime_bundle_reusable": False},
    )

    # 18. Explicit runtime staging helpers inventory
    for helper in (HERE / "ios27-stage-wifi-runtime.py", HERE / "ios27-runtime-staging.py"):
        if not helper.is_file():
            inconsistent(f"missing new iOS helper {rel(helper)}")
    feature(
        "ios27_runtime_helpers", "New safe iOS runtime staging helpers (Wi-Fi + ordered torch/audio/AppSync wrapper)",
        "runtime-needed", built_into_kernel=False, staged_in_runtime_addon=True,
        paths=[
            (HERE / "ios27-stage-wifi-runtime.py", "NEW: stages iOS Wi-Fi supplicant/firmware/launchd cache/trust; requires iOS base UUID and explicit iOS OS root; refuses overwrite"),
            (HERE / "ios27-runtime-staging.py", "NEW: prints JSON plan by default; --execute wraps iOS Wi-Fi, torch, audio and optional AppSync staging in isolated output, preserving iPadOS paths/artifacts"),
        ],
        assumptions=[
            "Helpers never modify the preserved iPadOS runtime or its out/ paths; all outputs are new directories with atomic rename and existing-file refusal.",
            "Helpers stage artifacts statically but do not replace required iOS analysis (VirtualAudio/QuartzCore/torch selectors/AppSync pins) and do not flash/reboot the phone.",
        ],
        needed_for_ios27=["Obtain fresh iOS base runtime and iOS OS root; execute plan after iOS-specific adaptations above; hardware-qualify on iPhone17,1."],
        hardware_qualified="host-only staging helpers; no hardware execution",
    )

    # --------------------------------------------------------------- report
    counts = {status: 0 for status in STATUSES}
    for item in features:
        counts[item["status"]] += 1
    report = {
        "schema": "nx729j-ios27-tweak-audit-v1",
        "target_profile": IOS_PROFILE,
        "target_os": {"product": ipsw_sec.get("product"), "version": ipsw_sec.get("version"),
                      "build": ipsw_sec.get("build"), "kernelcache_sha256": prelink_sec.get("kernelcache_sha256"),
                      "os_volume_uuid": root_sec.get("os_volume_uuid"),
                      "systemos_volume_uuid": root_sec.get("systemos_volume_uuid"),
                      "shared_cache_uuid": IOS_MAIN_CACHE_UUID},
        "internal_consistency": not inconsistencies,
        "internal_inconsistencies": inconsistencies,
        "statuses": list(STATUSES),
        "summary": {"features": len(features), "counts": counts,
                    "pending_port_items": sum(1 for item in features if item["status"] != "kernel-only"),
                    "internal_inconsistencies": len(inconsistencies)},
        "features": features,
    }
    print(json.dumps(report, indent=2 if args.pretty else None, sort_keys=False))
    return 1 if inconsistencies else 0


if __name__ == "__main__":
    raise SystemExit(main())
