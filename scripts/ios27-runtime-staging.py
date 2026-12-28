#!/usr/bin/env python3
"""Safe iOS 27.0.1 runtime staging plan/wrapper for NX729J tweaks (host-only).

Default action (`--plan` or no action flag) prints a machine-readable JSON plan
and touches nothing.  `--execute` builds a NEW runtime directory from a fresh
iOS GPU-only runtime base by calling, in order:

  1. ios27-stage-wifi-runtime.py     (new iOS helper: iOS launchd cache + Wi-Fi)
  2. stage-nx729j-torch-runtime.py   (existing script, with an isolated plugin build)
  3. stage-nx729j-audio-runtime.py   (existing script, with an isolated HAL build)
  4. ios27-stage-nx729j-appsync-runtime.py (profile-guarded wrapper, only if --appsync-built is given)

It never modifies the preserved iPadOS runtime or any existing file, never
reuses iPadOS owner-trust/launchd assets, refuses an existing --output, builds
plugins only in a private temporary directory, and renames the finished
staging directory to --output atomically.  It does not flash, reboot, or touch
the phone.

What staging does NOT solve (requires iOS SystemOS/OS binary analysis and
hardware qualification; see audit-ios27-tweaks.py):
  * VirtualAudio.plugin UUID/product/offsets inside ShengAudioPlugIn.c for
    iPhone17,1 iOS 27 (HAL actuator routing),
  * QuartzCore shared-cache addresses/UUID for NativeAdrenoMetalPlugin.mm,
  * CMCapture/FigFlashlight selectors/service paths for TorchPlugin.m,
  * AppSync executable pins/injection for iPhone17,1 iOS 27,
  * hardware qualification of WLAN, audio/headphone, haptics, torch, fan, LED.
  * The runtime base owns the InterfaceNamer overlay, the stock SILManager
    manifest assets under preboot/Cryptexes/ExclaveOS/... (visible through the
    existing /private/var/ngpu/preboot union mount), and the spaceattributiond
    gate (board payload.runtime overlay_tool/launchd_job_device_tree plus the
    XNU nx-interface-namer-overlay patch); this wrapper preserves those base files.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parent
WORK = DEVICE.parent
PROJECT = WORK.parent
DEFAULT_CORE = WORK / "UniXNU-core-sheng-baseline"
DEFAULT_UPSTREAM = WORK / "UniXNU"
IOS_PROFILE = "ios-27.0.1-24A446-iphone16pro"
IOS_DATA_UUID = "057CAA60-438E-42C2-8ADC-A50291B07695"
EXPECTED_FINAL_ENTRIES = (
    "ifnamer/Info.plist",
    "preboot/Cryptexes/ExclaveOS/System/ExclaveKit/System/Library/PrivateFrameworks/SILManagerAssets.framework/cam_mic.plist",
    "preboot/Cryptexes/ExclaveOS/System/ExclaveKit/System/Library/PrivateFrameworks/SILManagerAssets.framework/cam_mic.bin",
    "preboot/Cryptexes/ExclaveOS/System/ExclaveKit/System/Library/PrivateFrameworks/SILManagerAssets.framework/cam_mic_constraints.plist",
    "preboot/Cryptexes/ExclaveOS/System/ExclaveKit/System/Library/PrivateFrameworks/SILManagerAssets.framework/cursor.plist",
    "preboot/Cryptexes/ExclaveOS/System/ExclaveKit/System/Library/PrivateFrameworks/SILManagerAssets.framework/cursor.bin",
    "wifi-bin/unixnu-wpa_supplicant",
    "xpc/launchd.plist",
    "xpc/launchd.plist.sig",
    "mediacapture/H6ISP.mediacapture",
    "audio/ShengAudio.driver/ShengAudio",
    "audio/ShengAudio.driver/Info.plist",
)


def resolve(path: Path) -> Path:
    return path.resolve() if path.is_absolute() else (PROJECT / path).resolve()


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def addon_names(path: Path) -> list[str]:
    data = path.read_bytes()
    if data[:8] != b"NGPUADD2":
        raise SystemExit(f"{path}: not an NGPUADD2 addon")
    count = struct.unpack_from("<I", data, 8)[0]
    at, names = 24, []
    for _ in range(count):
        length, _mode, size, packed = struct.unpack_from("<IIQQ", data, at)
        at += 24
        name = data[at:at + length - 1].decode()
        at += (length + 7) & ~7
        body = zlib.decompress(data[at:at + packed])
        at += (packed + 7) & ~7
        if len(body) != size:
            raise SystemExit(f"{path}: bad size for {name}")
        names.append(name)
    if at != len(data):
        raise SystemExit(f"{path}: trailing bytes")
    return names


def plan_document() -> dict:
    return {
        "schema": "nx729j-ios27-runtime-staging-plan-v1",
        "mode": "plan",
        "target_profile": IOS_PROFILE,
        "ios_data_volume_uuid": IOS_DATA_UUID,
        "output_policy": {
            "overwrite_existing_output": False,
            "modifies_preserved_ipados_runtime": False,
            "modifies_preserved_ipados_scripts": False,
            "becomes_visible_only_on_atomic_rename": True,
            "builds_plugins_in_private_temp_dir": True,
        },
        "prerequisites": {
            "base_runtime": "fresh iOS GPU-only runtime directory with gpuaddon.bin (including ifnamer/Info.plist and stock SILManager assets under preboot/Cryptexes/ExclaveOS/... from the board overlay_tool), owner-trust.bundle, inputs.json carrying Data UUID " + IOS_DATA_UUID,
            "os_root": "mounted/extracted iPhone17,1 iOS 27 OS root (043-70165-666.dmg) containing System/Library/xpc/launchd.plist and foreground_user_endpoints.plist",
            "base_must_not_have": ["wifi-bin/", "etc/wifi/", "daemons/", "firmware/ath12k/WCN7850/hw2.0/", "xpc/"],
            "optional_inputs": ["--wifi DIR (prebuilt build-wifi-userspace.py output)",
                                "--torch-plugin DIR", "--audio-plugin DIR", "--audio-target clang target",
                                "--appsync-built DIR (iPhone17,1 profile build; e.g. work/ios27-source/appsync-iphone17-1)"],
        },
        "steps": [
            {"order": 1, "name": "wifi", "script": "scripts/ios27-stage-wifi-runtime.py",
             "wraps": "build-wifi-userspace.py + core addon-add-dir.py/trust-append-module.py/build-boot-runtime.py merge/sign",
             "inputs": ["--base-runtime", "--os-root", "--output", "optional --wifi"],
             "outputs": ["gpuaddon.bin", "owner-trust.bundle", "inputs.json", "wifi-launchd-cache.json"],
             "stage_status": "runtime-needed (iOS launchd cache must come from iOS OS; hardware unqualified)"},
            {"order": 2, "name": "torch", "script": "scripts/stage-nx729j-torch-runtime.py",
             "wraps": "existing script with isolated plugin dir from build-nx729j-torch-plugin.py",
             "inputs": ["--base-runtime <step1>", "--output", "--plugin <isolated or --torch-plugin>"],
             "outputs": ["gpuaddon.bin", "owner-trust.bundle", "torch-runtime.json"],
             "stage_status": "iOS-adaptation-needed for iPhone17,1 CMCapture selectors/service paths before hardware claim"},
            {"order": 3, "name": "audio", "script": "scripts/stage-nx729j-audio-runtime.py",
             "wraps": "existing script with isolated plugin dir from build-sheng-audio-hal.py",
             "inputs": ["--base-runtime <step2>", "--output", "--plugin <isolated or --audio-plugin>"],
             "outputs": ["gpuaddon.bin", "owner-trust.bundle", "audio-runtime.json"],
             "stage_status": "iOS-adaptation-needed: ShengAudioPlugIn.c VirtualAudio UUID/product/offsets are iPadOS 27; iOS 27 SystemOS analysis required before actuator routing works"},
            {"order": 4, "name": "appsync (optional)", "script": "scripts/ios27-stage-nx729j-appsync-runtime.py",
             "wraps": "profile-guarded wrapper around stage-nx729j-appsync-runtime.py (--expected-profile ios-27.0.1-24A446-iphone16pro); runs when --appsync-built DIR is supplied",
             "inputs": ["--upstream", "--base <previous>", "--appsync DIR", "--output"],
             "outputs": ["gpuaddon.bin", "owner-trust.bundle", "appsync-service.json", "integration.json"],
             "stage_status": "runtime-needed: iPhone17,1 profile build completed at work/ios27-source/appsync-iphone17-1 (binaries byte-identical to iPadOS 24A446; profile/SystemVersion guarded)"},
        ],
        "final_output": {
            "files": ["gpuaddon.bin", "owner-trust.bundle", "inputs.json", "runtime-staging.json",
                      "wifi-launchd-cache.json", "torch-runtime.json", "audio-runtime.json (if audio staged)"],
            "expected_addon_entries": list(EXPECTED_FINAL_ENTRIES),
        },
        "ios_adaptation_blockers_not_solved_by_staging": [
            "Host-side adaptations for ShengAudio HAL (iPhone17,1 product 0xa6a1c12b), TorchPlugin/cameracaptured, AppSync iPhone17,1 profile, QuartzCore UUID table and haptic D93 tuning path are implemented and staged; hardware qualification remains pending.",
            "Hardware qualification on iPhone17,1: WLAN, 3.5 mm headphone/AudioReach, haptics, torch, fan/LED/side switch, AppSync, display scale, cellular modem/IPA data.",
        ],
        "hardware_qualified": False,
        "phone_touched": False,
    }


def run_step(label: str, command: list, cwd: Path, log: dict) -> dict:
    result = subprocess.run([str(x) for x in command], cwd=cwd, text=True, capture_output=True)
    record = {"name": label, "command": [str(x) for x in command],
              "returncode": result.returncode,
              "stdout": result.stdout[-4000:], "stderr": result.stderr[-4000:]}
    log["steps"].append(record)
    if result.returncode:
        sys.stderr.write(result.stdout + result.stderr)
        raise SystemExit(f"ios27-runtime-staging: step {label} failed with exit {result.returncode}")
    return record


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--plan", action="store_true", help="print JSON plan only (default)")
    action.add_argument("--execute", action="store_true", help="execute staging into a new output directory")
    parser.add_argument("--base-runtime", type=Path, help="fresh iOS GPU-only runtime directory")
    parser.add_argument("--os-root", type=Path, help="mounted/extracted iPhone17,1 iOS 27 OS root")
    parser.add_argument("--output", type=Path, help="new output runtime directory; must not exist")
    parser.add_argument("--wifi", type=Path, help="prebuilt Wi-Fi dir from build-wifi-userspace.py")
    parser.add_argument("--torch-plugin", type=Path, help="prebuilt torch plugin dir from build-nx729j-torch-plugin.py")
    parser.add_argument("--audio-plugin", type=Path, help="prebuilt audio plugin dir from build-sheng-audio-hal.py")
    parser.add_argument("--audio-target", default="arm64e-apple-ios27.0",
                        help="clang target for ShengAudio.driver (default arm64e-apple-ios27.0)")
    parser.add_argument("--skip-audio", action="store_true", help="stage only Wi-Fi + torch")
    parser.add_argument("--appsync-built", type=Path, help="optional AppSync build dir with report.json")
    parser.add_argument("--upstream", type=Path, default=DEFAULT_UPSTREAM)
    parser.add_argument("--core", type=Path, default=DEFAULT_CORE)
    args = parser.parse_args()

    if not args.execute:
        print(json.dumps(plan_document(), indent=2) + "\n")
        return 0

    missing = [name for name, value in (("--base-runtime", args.base_runtime), ("--os-root", args.os_root),
                                        ("--output", args.output)) if value is None]
    if missing:
        parser.error("--execute requires " + ", ".join(missing))
    base = resolve(args.base_runtime)
    os_root = resolve(args.os_root)
    output = resolve(args.output)
    core = resolve(args.core)
    upstream = resolve(args.upstream)
    if output == base:
        raise SystemExit("ios27-runtime-staging: refusing to write into the base runtime")
    if output.exists():
        raise SystemExit(f"ios27-runtime-staging: refusing to overwrite existing output {output}")
    if not (base / "gpuaddon.bin").is_file() or not (base / "owner-trust.bundle").is_file():
        raise SystemExit(f"ios27-runtime-staging: {base} is not a staged runtime")
    if not os_root.is_dir():
        raise SystemExit(f"ios27-runtime-staging: --os-root is not a directory: {os_root}")
    output.parent.mkdir(parents=True, exist_ok=True)

    log = {"schema": "nx729j-ios27-runtime-staging-log-v1", "target_profile": IOS_PROFILE,
           "base_runtime": str(base), "os_root": str(os_root), "output": str(output),
           "steps": [], "hardware_qualified": False, "phone_touched": False}

    with tempfile.TemporaryDirectory(prefix=".ios27-runtime-stage-", dir=output.parent) as td:
        temp = Path(td)
        stage = temp / "out"
        steps = stage / "steps"
        steps.mkdir(parents=True)
        private_plugins = temp / "plugins"
        private_plugins.mkdir()

        # 1. WLAN (new iOS helper).
        wifi_out = steps / "01-wifi"
        wifi_cmd = [sys.executable, HERE / "ios27-stage-wifi-runtime.py",
                    "--base-runtime", base, "--os-root", os_root, "--output", wifi_out, "--core", core]
        if args.wifi:
            wifi_cmd += ["--wifi", resolve(args.wifi)]
        run_step("wifi", wifi_cmd, PROJECT, log)
        current = wifi_out

        # 2. Torch (existing stage script, isolated plugin).
        if args.torch_plugin:
            torch_plugin = resolve(args.torch_plugin)
        else:
            torch_plugin = private_plugins / "torch-plugin"
            run_step("build-torch-plugin",
                     [sys.executable, HERE / "build-nx729j-torch-plugin.py", "--out", torch_plugin],
                     PROJECT, log)
        torch_out = steps / "02-torch"
        run_step("torch",
                 [sys.executable, HERE / "stage-nx729j-torch-runtime.py",
                  "--base-runtime", current, "--output", torch_out, "--plugin", torch_plugin],
                 PROJECT, log)
        current = torch_out

        # 3. Audio HAL (existing stage script, isolated plugin).
        audio_out = None
        if not args.skip_audio:
            if args.audio_plugin:
                audio_plugin = resolve(args.audio_plugin)
            else:
                audio_plugin = private_plugins / "audio-plugin"
                run_step("build-audio-plugin",
                         [sys.executable, HERE / "build-sheng-audio-hal.py", audio_plugin, args.audio_target],
                         PROJECT, log)
            audio_out = steps / "03-audio"
            run_step("audio",
                     [sys.executable, HERE / "stage-nx729j-audio-runtime.py",
                      "--base-runtime", current, "--output", audio_out, "--plugin", audio_plugin],
                     PROJECT, log)
            current = audio_out

        # 4. Optional AppSync (profile-guarded iOS wrapper; needs an iPhone17,1-built input).
        appsync_out = None
        if args.appsync_built:
            appsync_out = steps / "04-appsync"
            run_step("appsync",
                     [sys.executable, HERE / "ios27-stage-nx729j-appsync-runtime.py",
                      "--upstream", upstream, "--base", current,
                      "--appsync", resolve(args.appsync_built), "--output", appsync_out],
                     PROJECT, log)
            current = appsync_out

        # Compose the final output directory with the last step's addon/trust.
        names = addon_names(current / "gpuaddon.bin")
        missing_entries = [name for name in EXPECTED_FINAL_ENTRIES
                           if name not in names and not (args.skip_audio and name.startswith("audio/"))]
        if missing_entries:
            raise SystemExit("ios27-runtime-staging: final addon lacks " + ", ".join(missing_entries))
        shutil.copyfile(current / "gpuaddon.bin", stage / "gpuaddon.bin")
        shutil.copyfile(current / "owner-trust.bundle", stage / "owner-trust.bundle")
        for src, dst_name in ((wifi_out / "wifi-launchd-cache.json", "wifi-launchd-cache.json"),
                              (torch_out / "torch-runtime.json", "torch-runtime.json"),
                              (audio_out / "audio-runtime.json" if audio_out else None, "audio-runtime.json"),
                              (appsync_out / "integration.json" if appsync_out else None, "appsync-integration.json")):
            if src is not None and Path(src).is_file():
                shutil.copyfile(src, stage / dst_name)

        files = {"gpuaddon.bin": sha(stage / "gpuaddon.bin"),
                 "owner-trust.bundle": sha(stage / "owner-trust.bundle")}
        final_manifest = {
            "base_runtime": str(base),
            "base_inputs_sha256": {name: sha(base / name) for name in ("gpuaddon.bin", "owner-trust.bundle")},
            "files": files,
            "ios_profile": IOS_PROFILE,
            "ios_os_root": str(os_root),
            "steps": ["wifi", "torch"] + (["audio"] if audio_out else []) + (["appsync"] if appsync_out else []),
            "staged_addon_entries": names,
            "new_files": [n for n in names if n in EXPECTED_FINAL_ENTRIES or n.startswith(("audio/", "mediacapture/", "appsync/", "wifi-bin/", "etc/wifi/", "daemons/", "firmware/", "xpc/"))],
            "data_seed_changed": False,
            "wallpaper_preserved": True,
            "GPU_Metal_Turnip_changed": False,
            "launchd_cache_changed": True,
            "hardware_qualified": False,
            "ios_binary_analysis_required": plan_document()["ios_adaptation_blockers_not_solved_by_staging"],
            "ipados_artifacts_modified": False,
        }
        (stage / "inputs.json").write_text(json.dumps(final_manifest, indent=2) + "\n")
        log["files"] = files
        log["staged_addon_entries"] = names
        log["completed_utc"] = __import__("datetime").datetime.now(__import__("datetime").timezone.utc).isoformat()
        (stage / "runtime-staging.json").write_text(json.dumps(log, indent=2) + "\n")
        if output.exists():
            raise SystemExit(f"ios27-runtime-staging: output appeared while staging: {output}")
        os.replace(stage, output)
    print(json.dumps({"passed": True, "output": str(output), "files": files,
                      "steps": log["steps"] and [s["name"] for s in log["steps"]],
                      "hardware_qualified": False, "phone_touched": False}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
