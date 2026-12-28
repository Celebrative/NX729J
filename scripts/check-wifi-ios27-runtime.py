#!/usr/bin/env python3
"""Host checks for the iOS 27 WLAN runtime, launchd overlay and event filter.

Read-only: never modifies the staged runtime, the phone, or any partition.
Covers:
  * APPLE80211_IOC_FILTER_MONITOR_EVENTS (564) event-filter semantics against
    the production eventFilterAllows() code from package/WifiNet.cpp;
  * staged iOS runtime addon/launchd/supplicant ownership, executable mode,
    arguments, firmware hashes and trust CDHashes;
  * absence of the historical /private/var/ngpu/bin executable path.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import plistlib
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parent
WORK = DEVICE.parent
CORE = WORK / "UniXNU-core-sheng-baseline"
IOS_RUNTIME = CORE / "out/nx729j/ios-27.0.1-24A446-iphone16pro/nx729j_ios27/runtime-staged"
OWNER_JOB = "/System/Library/LaunchDaemons/org.unixnu.wifi.supplicant.plist"
EXPECTED_ARGS = ["/usr/libexec/unixnu-wpa_supplicant", "-Dsheng", "-ien0",
                 "-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf", "-q"]
FORBIDDEN_PATH = b"/private/var/ngpu/bin/unixnu-wpa_supplicant"


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read_addon(path: Path) -> dict[str, tuple[int, bytes]]:
    data = path.read_bytes()
    if data[:8] != b"NGPUADD2":
        raise SystemExit(f"{path}: not an NGPUADD2 addon")
    at, files = 24, {}
    for _ in range(struct.unpack_from("<I", data, 8)[0]):
        length, mode, size, packed = struct.unpack_from("<IIQQ", data, at)
        at += 24
        name = data[at:at + length - 1].decode()
        at += (length + 7) & ~7
        body = zlib.decompress(data[at:at + packed])
        at += (packed + 7) & ~7
        if len(body) != size or name in files:
            raise SystemExit(f"{path}: bad addon entry {name}")
        files[name] = (mode, body)
    if at != len(data):
        raise SystemExit(f"{path}: trailing addon bytes")
    return files


def trust_hashes(path: Path) -> set[str]:
    data = path.read_bytes()
    count = struct.unpack_from("<I", data)[0]
    starts = list(struct.unpack_from(f"<{count}I", data, 4)) + [len(data)]
    strides = {0: 20, 1: 22, 2: 24}
    hashes = set()
    for i in range(count):
        module = data[starts[i]:starts[i + 1]]
        version, _, entries = struct.unpack_from("<I16sI", module)
        stride = strides.get(version)
        if stride is None or len(module) != 24 + entries * stride:
            raise SystemExit(f"{path}: invalid trust module {i}")
        hashes.update(module[24 + j * stride:44 + j * stride].hex() for j in range(entries))
    return hashes


def check_event_filter() -> None:
    source = (DEVICE / "package/WifiNet.cpp").read_text()
    for required in ("kFilterMonitorEvents = 564", "kHeartbeat = 481", "kExternalPowerState = 483",
                     "case kFilterMonitorEvents:", "eventFilterAllows"):
        if required not in source:
            raise AssertionError(f"WifiNet.cpp missing {required!r}")
    body = source.split("bool eventFilterAllows(uint32_t code) {", 1)[1].split("\n}", 1)[0]
    out = DEVICE / "build/wifi-ios27-runtime"
    out.mkdir(parents=True, exist_ok=True)
    test = out / "event_filter_test.cpp"
    test.write_text(
        "#include <cassert>\n#include <cstdint>\n#include <cstring>\n#include <initializer_list>\n"
        "static uint8_t gEventFilterEnabled;\nstatic uint8_t gEventFilterMask[32];\n"
        "bool eventFilterAllows(uint32_t code) {" + body + "}\n"
        "int main() {\n"
        "  memset(gEventFilterMask, 0, sizeof gEventFilterMask);\n"
        "  gEventFilterEnabled = 0; assert(eventFilterAllows(10) && eventFilterAllows(4));\n"
        "  gEventFilterEnabled = 1; assert(!eventFilterAllows(10));\n"
        "  for (uint32_t code : {1u, 2u, 3u, 9u, 10u}) gEventFilterMask[(code - 1) / 8] |= 1u << ((code - 1) % 8);\n"
        "  for (uint32_t code : {1u, 2u, 3u, 9u, 10u}) assert(eventFilterAllows(code));\n"
        "  for (uint32_t code : {4u, 5u, 6u, 7u, 8u}) assert(!eventFilterAllows(code));\n"
        "  assert(eventFilterAllows(0) && eventFilterAllows(257));\n"
        "}\n")
    subprocess.run(["clang++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", str(test), "-o", str(out / "event_filter_test")], check=True)
    subprocess.run([str(out / "event_filter_test")], check=True)


def check_staged_runtime(runtime: Path) -> dict:
    manifest = json.loads((runtime / "inputs.json").read_text())
    for name, expected in manifest["files"].items():
        if sha(runtime / name) != expected:
            raise AssertionError(f"staged runtime {name} differs from inputs.json")
    files = read_addon(runtime / "gpuaddon.bin")
    job = plistlib.loads(files["daemons/org.unixnu.wifi.supplicant.plist"][1])
    assert job["Label"] == "org.unixnu.wifi.supplicant"
    assert job["ProgramArguments"] == EXPECTED_ARGS, job["ProgramArguments"]
    assert job["UserName"] == "root" and job["RunAtLoad"] is True and job["KeepAlive"] is True
    assert files["wifi-bin/unixnu-wpa_supplicant"][0] & 0o111, "supplicant is not executable"
    binary = files["wifi-bin/unixnu-wpa_supplicant"][1]
    assert binary[:4] in (b"\xcf\xfa\xed\xfe", b"\xfe\xed\xfa\xcf", b"\xca\xfe\xba\xbe"), "supplicant is not Mach-O"
    assert b"ap_scan=1" in files["etc/wifi/wpa_supplicant.conf"][1]
    cache = plistlib.loads(files["xpc/launchd.plist"][1])
    assert cache["LaunchDaemons"][OWNER_JOB] == job, "launchd cache job differs from owner job"
    assert "xpc/launchd.plist.sig" in files
    for name in ("daemons/org.unixnu.wifi.supplicant.plist", "xpc/launchd.plist"):
        assert FORBIDDEN_PATH not in files[name][1], f"old executable path in {name}"

    firmware = json.loads((DEVICE / "firmware/wcn7850/manifest.json").read_text())["files"]
    for name in ("amss.bin", "m3.bin", "board-2.bin"):
        entry = files.get("firmware/ath12k/WCN7850/hw2.0/" + name)
        assert entry is not None, f"missing staged firmware {name}"
        assert hashlib.sha256(entry[1]).hexdigest() == firmware[name]["sha256"], f"firmware mismatch {name}"

    core = CORE / "scripts/build-boot-runtime.py"
    spec = importlib.util.spec_from_file_location("ios27_wifi_runtime_check", core)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    with tempfile.TemporaryDirectory() as td:
        work = Path(td)
        (work / "unixnu-wpa_supplicant").write_bytes(binary)
        (work / "launchd.plist").write_bytes(files["xpc/launchd.plist"][1])
        (work / "launchd.plist.sig").write_bytes(files["xpc/launchd.plist.sig"][1])
        supplicant_cdhash = module.verified_cdhash(work / "unixnu-wpa_supplicant")
        cache_cdhash = module.verified_cdhash(work / "launchd.plist", work / "launchd.plist.sig")
    known = trust_hashes(runtime / "owner-trust.bundle")
    for cdhash in (supplicant_cdhash, cache_cdhash):
        assert cdhash in known, f"trust bundle missing CDHash {cdhash}"
    assert manifest.get("data_seed_changed") is False
    assert manifest.get("GPU_Metal_Turnip_changed") is False
    return {"supplicant_cdhash": supplicant_cdhash, "launchd_cache_cdhash": cache_cdhash,
            "staged_addon_entries": len(files)}


def check_stage_validation(files: dict[str, tuple[int, bytes]]) -> None:
    """Exercise the iOS 27 staging helper's owner-job validation, positive and negative."""
    spec = importlib.util.spec_from_file_location("ios27_wifi_stage", HERE / "ios27-stage-wifi-runtime.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    out = DEVICE / "build/wifi-ios27-runtime/stage-fixture"
    import shutil
    shutil.rmtree(out, ignore_errors=True)
    fixture = out / "wifi"
    for name, source in (("bin/unixnu-wpa_supplicant", "wifi-bin/unixnu-wpa_supplicant"),
                         ("etc/wifi/wpa_supplicant.conf", "etc/wifi/wpa_supplicant.conf"),
                         ("daemons/org.unixnu.wifi.supplicant.plist", "daemons/org.unixnu.wifi.supplicant.plist"),
                         ("firmware/amss.bin", "firmware/ath12k/WCN7850/hw2.0/amss.bin"),
                         ("firmware/m3.bin", "firmware/ath12k/WCN7850/hw2.0/m3.bin"),
                         ("firmware/board-2.bin", "firmware/ath12k/WCN7850/hw2.0/board-2.bin")):
        target = fixture / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(files[source][1])
    (fixture / "bin/unixnu-wpa_supplicant").chmod(0o755)
    report = {"built": True, "target": "ios27", "cdhash": "0" * 40, "firmware_prefix": "firmware/ath12k/WCN7850/hw2.0"}
    (fixture / "report.json").write_text(json.dumps(report))
    staged = module.stage_wifi_tree(fixture, None, check_binary=False)
    assert staged["cdhash"] == "0" * 40
    bad = out / "wifi-bad"
    shutil.copytree(fixture, bad)
    job_path = bad / "daemons/org.unixnu.wifi.supplicant.plist"
    job = plistlib.loads(job_path.read_bytes())
    job["ProgramArguments"][0] = "/private/var/ngpu/bin/unixnu-wpa_supplicant"
    job_path.write_bytes(plistlib.dumps(job))
    try:
        module.stage_wifi_tree(bad, None, check_binary=False)
    except SystemExit:
        pass
    else:
        raise AssertionError("staging accepted the disallowed /private/var/ngpu/bin executable path")
    job["ProgramArguments"][0] = "/usr/libexec/unixnu-wpa_supplicant"
    job["UserName"] = "mobile"
    job_path.write_bytes(plistlib.dumps(job))
    try:
        module.stage_wifi_tree(bad, None, check_binary=False)
    except SystemExit:
        pass
    else:
        raise AssertionError("staging accepted a non-root supplicant job")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, default=IOS_RUNTIME)
    args = parser.parse_args()
    check_event_filter()
    runtime = args.runtime.resolve()
    if not (runtime / "inputs.json").is_file():
        raise SystemExit(f"missing staged iOS runtime: {runtime}")
    files = read_addon(runtime / "gpuaddon.bin")
    check_stage_validation(files)
    report = check_staged_runtime(runtime)
    out = DEVICE / "build/wifi-ios27-runtime"
    out.mkdir(parents=True, exist_ok=True)
    (out / "report.json").write_text(json.dumps({"passed": True, "hardware_verified": False,
        "runtime": str(runtime), **report,
        "source_sha256": hashlib.sha256((DEVICE / "package/WifiNet.cpp").read_bytes()).hexdigest()}, indent=2) + "\n")
    print("PASS: iOS 27 WLAN event filter, staged addon/launchd/supplicant ownership and trust checks:",
          report)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
