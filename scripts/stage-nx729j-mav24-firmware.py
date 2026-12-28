#!/usr/bin/env python3
"""Verify and extract the stock iPhone17,1 24A446 Mav24 inventory."""
import argparse
import hashlib
import json
import zipfile
from pathlib import Path

EXPECTED_BBFW = {
    "Info.plist", "Options.plist", "xbl_cfg.elf", "uefi.elf", "aop.mbn",
    "sec.elf", "restoresbl1.mbn", "sbl1.mbn", "multi_image_qti.mbn", "apps.mbn",
    "qdsp6sw.mbn", "hyp.mbn", "multi_image.mbn", "apdp.mbn", "acdb.mbn",
    "devcfg.mbn", "tz.mbn", "bbcfg.mbn", "xbl_support.elf",
}
STREAM_ON_DEVICE = {"qdsp6sw.mbn", "bbcfg.mbn"}


def check_inventory(archive):
    with open(archive.filename, "rb") as source:
        if hashlib.sha256(source.read()).hexdigest() != "39cbc0b0bc78dd40acfafa674686e30b7206c5a0e219a9a49803402dc6fb17ad":
            raise ValueError("unexpected iPhone17,1 24A446 Mav24 archive")
    names = archive.namelist()
    if len(names) != len(EXPECTED_BBFW) or set(names) != EXPECTED_BBFW:
        raise ValueError("expected exactly the 19 stock Mav24 entries")


def build(bbfw, out, report_path=None):
    with zipfile.ZipFile(bbfw) as archive:
        check_inventory(archive)
        out.mkdir(parents=True, exist_ok=True)
        if any(out.iterdir()):
            raise ValueError("use an empty staging directory")
        files = []
        for name in sorted(EXPECTED_BBFW):
            body = archive.read(name)
            (out / name).write_bytes(body)
            files.append(dict(name=name, bytes=len(body), sha256=hashlib.sha256(body).hexdigest()))
    report = dict(source_bbfw=str(bbfw), source_bbfw_sha256=hashlib.sha256(bbfw.read_bytes()).hexdigest(),
                  files=files, placeholder_count=0, placeholders=[], total_bytes=sum(f["bytes"] for f in files))
    if report_path:
        report_path.write_text(json.dumps(report, indent=2) + "\n")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bbfw", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    result = build(args.bbfw, args.out, args.report)
    print(f"NX729J Mav24: {len(result['files'])} genuine files, {result['total_bytes']} bytes")
