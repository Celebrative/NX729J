#!/usr/bin/env python3
"""Verify the NX729J UIKitCore dictation-loop signed-text fixups.

The board's [payload] text_fixups entries are applied by
core/patches/xnu/native-text-fixup.patch after the signed dyld shared-cache page
passes codesign validation. This host check verifies that board.toml contains the
three expected iPhone17,1 iOS 27.0.1 (24A446) entries and, when a mounted
SystemOS dyld cache is available, that each file offset still holds the original
instruction bytes. It never modifies images or touches the phone.
"""
from __future__ import annotations

import argparse
import tomllib
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
ROOT = DEVICE.parents[2]

# (description, expected entry) as verified in iPhone17,1 24A446 SystemOS
# /System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e.01.
EXPECTED = (
    ('-[UIKeyboardInputModeController isDictationLanguageEnabled:] +132',
     'dyld_shared_cache_arm64e.01,4c8e65c,17010037,08000014'),
    ('-[UIDictationController init] +76',
     'dyld_shared_cache_arm64e.01,4702038,c0120034,96000014'),
    ('-[UIDictationController postNotificationName:userInfo:] +88',
     'dyld_shared_cache_arm64e.01,4c191dc,40030037,00130037'),
)

DEFAULT_DSC = (ROOT / 'work/research/r38-keyboard-analysis/mnt-sysos/'
               'System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e.01')


def fail(message: str) -> None:
    raise SystemExit('FAIL: ' + message)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--board', type=Path, default=DEVICE / 'board.toml')
    parser.add_argument('--dsc', type=Path, default=None,
                        help='path to SystemOS dyld_shared_cache_arm64e.01 '
                             '(default: mounted NX729J research cache if present)')
    parser.add_argument('--config-only', action='store_true',
                        help='skip the optional mounted-cache byte check')
    args = parser.parse_args()

    board = tomllib.loads(args.board.read_text())
    fixups = board.get('payload', {}).get('text_fixups', [])
    if not isinstance(fixups, list):
        fail('[payload] text_fixups is not a list')
    missing = [description for description, entry in EXPECTED if entry not in fixups]
    if missing:
        fail('board.toml is missing expected fixup(s): ' + '; '.join(missing))
    print(f'PASS board.toml: {len(EXPECTED)} NX729J 24A446 UIKitCore dictation fixups present')

    if args.config_only:
        return 0
    dsc = args.dsc
    if dsc is None and DEFAULT_DSC.is_file():
        dsc = DEFAULT_DSC
    if dsc is None:
        print('INFO mounted SystemOS dyld cache not found; byte check skipped '
              '(pass --dsc PATH to verify)')
        return 0
    if dsc.is_dir():
        dsc = dsc / 'dyld_shared_cache_arm64e.01'
    if not dsc.is_file():
        fail(f'dyld cache file not found: {dsc}')
    data = dsc.read_bytes()
    for description, entry in EXPECTED:
        name, offset_text, original_text, replacement_text = entry.split(',')
        if name != dsc.name:
            fail(f'{entry}: expected file {name}, got {dsc.name}')
        offset = int(offset_text, 16)
        original = bytes.fromhex(original_text)
        replacement = bytes.fromhex(replacement_text)
        if len(original) != len(replacement):
            fail(f'{entry}: replacement length differs')
        if original == replacement:
            fail(f'{entry}: replacement equals original')
        if offset + len(original) > len(data):
            fail(f'{entry}: offset beyond end of {dsc}')
        actual = data[offset:offset + len(original)]
        if actual != original:
            fail(f'{entry}: {dsc.name}+0x{offset:x} contains {actual.hex()}, '
                 f'expected {original_text}')
        print(f'PASS {description}: {dsc.name}+0x{offset:x} '
              f'{original_text} -> {replacement_text}')
    print(f'PASS dyld cache: {dsc} sha256-sized={len(data)} bytes')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
