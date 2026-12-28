#!/usr/bin/env python3
"""Host-check the guarded NX729J iOS 27 display scaling helper and write the display plan.

The helper implements the only geometry that fits the iPhone17,1 1206x2622
logical UI into the physical 1116x2480 NX panel without changing the panel/GOP/
DPU mode: uniform 62/67 downscale into an 1116x2426 active rectangle with 27
black rows above and below. It also maps touch into the logical UI space.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT.parent
HELPER = Path(__file__).resolve().with_name('ios27-nx729j-display-scale.h')
DEFAULT_OUT = WORK / 'ios27-source/ios27-display-scaling-plan.json'

TEST_C = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ios27-nx729j-display-scale.h"

static int64_t dist(int a, int b) { int64_t d = (int64_t)a - b; return d < 0 ? -d : d; }

int main(void) {
    assert(nx_ios27_display_config_ok(1116, 2480, 32, 0, 4480, 1206, 2622, 3));
    assert(!nx_ios27_display_config_ok(1116, 2480, 32, 0, 4480, 1116, 2480, 3));
    assert(!nx_ios27_display_config_ok(1116, 2480, 32, 0, 4480, 1206, 2622, 2));
    assert(!nx_ios27_display_config_ok(1206, 2622, 32, 0, 4864, 1206, 2622, 3));
    assert(!nx_ios27_display_config_ok(1116, 2480, 32, 1, 4480, 1206, 2622, 3));
    assert(!nx_ios27_display_config_ok(1116, 2480, 32, 0, 4000, 1206, 2622, 3));

    uint32_t x, y, w, h;
    nx_ios27_scale_rect(&x, &y, &w, &h);
    assert(x == 0 && y == 27 && w == 1116 && h == 2426);
    assert(y + h + y == 2480);
    assert(62u * 1206u == 67u * 1116u);

    // Pixel scaling covers the complete active rectangle and rejects both bars.
    uint32_t sx0, sy0, sx1, sy1, sx, sy, px, py;
    assert(nx_ios27_scale_src_for_dst(0, 27, &sx0, &sy0) && sx0 == 0 && sy0 == 0);
    assert(nx_ios27_scale_src_for_dst(1115, 2452, &sx1, &sy1) && sx1 == 1205 && sy1 == 2621);
    assert(!nx_ios27_scale_src_for_dst(0, 26, &sx, &sy));
    assert(!nx_ios27_scale_src_for_dst(0, 2453, &sx, &sy));
    assert(!nx_ios27_scale_src_for_dst(1116, 100, &sx, &sy));
    for (uint32_t dy = 0; dy < 2426; ++dy) {
        for (uint32_t dx = 0; dx < 1116; ++dx) {
            assert(nx_ios27_scale_src_for_dst(dx, dy + 27, &sx, &sy));
            assert(sx < 1206 && sy < 2622);
            if (dx) {
                assert(nx_ios27_scale_src_for_dst(dx - 1, dy + 27, &px, &py));
                assert(sx >= px && sy >= py);
            }
        }
    }
    // A 62/67 downscale visits monotonically with increments 1 or 2 and covers both ends.
    for (uint32_t dy = 1; dy < 2426; ++dy) {
        assert(nx_ios27_scale_src_for_dst(0, dy + 26, &px, &py));
        assert(nx_ios27_scale_src_for_dst(0, dy + 27, &sx, &sy));
        assert(sy - py == 1 || sy - py == 2);
    }
    for (uint32_t dx = 1; dx < 1116; ++dx) {
        assert(nx_ios27_scale_src_for_dst(dx - 1, 27, &px, &py));
        assert(nx_ios27_scale_src_for_dst(dx, 27, &sx, &sy));
        assert(sx - px == 1 || sx - px == 2);
    }

    // Touch: endpoints, clamping in bars, monotonic and aligned to the active window.
    assert(nx_ios27_touch_axis(0, 1116, 0, 1116, 1206) == 0);
    assert(nx_ios27_touch_axis(32767, 1116, 0, 1116, 1206) == 32767);
    assert(nx_ios27_touch_axis(0, 2480, 27, 2426, 2622) == 0);
    assert(nx_ios27_touch_axis(32767, 2480, 27, 2426, 2622) == 32767);
    assert(dist(nx_ios27_touch_axis(357, 2480, 27, 2426, 2622), 0) <= 2);
    assert(dist(nx_ios27_touch_axis(32410, 2480, 27, 2426, 2622), 32767) <= 2);
    int last_x = -1, last_y = -1;
    for (int v = 0; v <= 32767; v += 7) {
        int ux, uy;
        nx_ios27_touch_map(v, v, &ux, &uy);
        assert(ux >= last_x && uy >= last_y && ux >= 0 && ux <= 32767 && uy >= 0 && uy <= 32767);
        last_x = ux; last_y = uy;
    }
    assert(dist(nx_ios27_touch_axis(16383, 2480, 27, 2426, 2622), 16384) <= 80);
    assert(dist(nx_ios27_touch_axis(16383, 1116, 0, 1116, 1206), 16383) <= 20);
    assert(nx_ios27_touch_axis(1234, 1116, 100, 1206, 1206) == 1234);

    // Full frame scalar check with non-tight surface/panel strides.
    const uint64_t src_stride = 4864, dst_stride = 4480;
    const size_t src_bytes = (size_t)(src_stride * 2622), dst_bytes = (size_t)(dst_stride * 2480);
    uint32_t *src = NULL, *dst = NULL;
    assert(posix_memalign((void **)&src, 16, src_bytes) == 0);
    assert(posix_memalign((void **)&dst, 16, dst_bytes + 64) == 0);
    for (uint32_t row = 0; row < 2622; ++row)
        for (uint32_t col = 0; col < 1206; ++col)
            src[(size_t)row * (src_stride / 4) + col] = 0xff000000u | ((row & 0xfff) << 12) | (col & 0xfff);
    memset(dst, 0x5a, dst_bytes + 64);
    assert(nx_ios27_scale_frame(dst, dst_bytes, dst_stride, src, src_bytes, src_stride));
    for (uint32_t row = 0; row < 2480; ++row) {
        const uint32_t *in = src;
        const uint32_t *out = (const uint32_t *)((const uint8_t *)dst + (uint64_t)row * dst_stride);
        for (uint32_t col = 0; col < 1116; ++col) {
            if (row < 27 || row >= 27 + 2426) { assert(out[col] == 0xff000000u); continue; }
            assert(nx_ios27_scale_src_for_dst(col, row, &sx, &sy));
            in = (const uint32_t *)((const uint8_t *)src + (uint64_t)sy * src_stride);
            assert(out[col] == in[sx]);
        }
        for (uint32_t col = 1116; col < 1120; ++col) assert(out[col] == 0x5a5a5a5aU);
    }
    for (size_t i = 0; i < 16; ++i) assert(dst[dst_bytes / 4 + i] == 0x5a5a5a5aU);
    assert(!nx_ios27_scale_frame(dst, dst_bytes, 4000, src, src_bytes, src_stride));
    assert(!nx_ios27_scale_frame(dst, dst_bytes, dst_stride, src, src_bytes, 4000));
    assert(!nx_ios27_scale_frame(dst, dst_bytes - 4, dst_stride, src, src_bytes, src_stride));
    assert(!nx_ios27_scale_frame(dst, dst_bytes, dst_stride, src, src_bytes - 4, src_stride));
    assert(!nx_ios27_scale_frame(NULL, dst_bytes, dst_stride, src, src_bytes, src_stride));
    assert(!nx_ios27_scale_frame((uint8_t *)dst + 2, dst_bytes - 2, dst_stride, src, src_bytes, src_stride));
    free(src); free(dst);
    puts("PASS: 1206x2622 -> 1116x2480 uniform 62/67 scale, 27-row letterbox, touch clamp and BGRA frame check");
    return 0;
}
'''


def check_current_sources():
    facts = {}
    board = ROOT / 'board.toml'
    prep = ROOT / 'scripts/prepare-nx729j-display.py'
    res = ROOT / 'package/Nx729jDisplayResources.h'
    builder = ROOT / 'scripts/build-gop-legacy-display-27.py'
    profile = WORK / 'UniXNU-core-sheng-baseline/profiles/os/ios-27.0.1-24A446-iphone16pro/profile.toml'
    checks = [
        (board, 'board.toml native 1116x2480 GPU/DPU + split touch', ['offline-legacy-unit-scale=3', 'sheng-fb-gpu=1', 'sheng-dpu-scanout=2', 'sheng-touch-split=1']),
        (prep, 'prepare-nx729j-display.py physical 1116x2480 qualification', ['nxVideo.v_width!=1116', 'nxVideo.v_height!=2480']),
        (res, 'Nx729jDisplayResources.h pipe bounds', ['stride<1116u*4u', 'x>=1116', 'y>=2480', 'w>1116-x', 'h>2480-y']),
        (builder, 'build-gop-legacy-display-27.py default surface stride', ['const uint64_t stride=(uint64_t(width)*4+127)&~uint64_t(127);']),
        (profile, 'iPhone17,1 profile artwork identity', ['"artwork-device-subtype" = 2622', '"artwork-scale-factor" = 3']),
    ]
    for path, name, needles in checks:
        text = path.read_text()
        for needle in needles:
            if needle not in text:
                raise SystemExit(f'{path}: missing current-source fact {needle!r}')
        facts[name] = {'path': str(path.relative_to(WORK)),
                       'sha256': hashlib.sha256(text.encode()).hexdigest()}
    return facts


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--out', type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='ios27-display-scale-') as td:
        src = Path(td) / 'check.c'
        exe = Path(td) / 'check'
        src.write_text(TEST_C)
        subprocess.run(['xcrun', 'clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2',
                        '-I', str(HELPER.parent), str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    facts = check_current_sources()
    plan = {
        'screen_class': {
            'product': 'iPhone17,1 (iPhone 16 Pro)',
            'logical_pixels': [1206, 2622],
            'display_scale': 3,
            'logical_points': [402, 874],
            'artwork_device_subtype': 2622,
            'reason': 'Aston records that iOS ProgressUI found no screen class for the whole 1264x2780 panel at scale 3; it presents the known 1206x2622 @3x screen class instead. NX729J must also present 1206x2622 with /chosen display-scale=3.',
        },
        'physical_panel': {
            'pixels': [1116, 2480],
            'gop_dsc': 'uefi-sheng/Platforms/ZTE/nx729jPkg/nx729j.dsc PcdFrameBufferWidth=1116 Height=2480 Depth=32',
            'boot_framebuffer_stride': 'firmware GOP video.v_rowBytes (4480 in existing host tests), preserved at runtime',
            'panel_path_unchanged': ['prepare-nx729j-display.py 1116x2480 GOP check', 'Nx729jDisplayResources.h 1116x2480 pipe bounds',
                                     'Nx729jPanelRefresh.cpp.inc 60/120Hz DCS/PHY', 'Nx729jPanelModes.h'],
        },
        'decision': {
            'approach': 'framebuffer_scaling_not_1to1_window',
            'why_not_window': 'Aston 1:1 window requires UI width/height <= panel; 1206 > 1116 and 2622 > 2480, so a 1206x2622 window cannot fit the NX729J panel.',
            'why_not_physical_ui_size': 'Reporting 1116x2480 at scale 3 gives 372x826.67 points (no iPhone17,1 screen class); at scale 2 gives 558x1240 points. The staged iPhone17,1 product identity expects 402x874 @3x.',
            'why_not_height_fit': 'Height-fit scale 2480/2622 would need 1141 columns and crop 25 columns (12/13 px) from each side; width-fit keeps all UI content.',
            'chosen_geometry': {
                'scale': '62/67 = 1116/1206 = 0.9253731343 (uniform on both axes)',
                'active_panel_rect': {'x': 0, 'y': 27, 'width': 1116, 'height': 2426},
                'letterbox': {'top_rows': 27, 'bottom_rows': 27, 'color': '0xff000000 opaque black'},
                'sample': 'nearest-neighbour centre sample; future GPU shader can use linear sampling with the same 1116x2426 rectangle',
                'touch': 'X spans full panel width; Y maps panel rows 27..2452 to UI rows 0..2621 and clamps bar touches to edge pixels (Aston tb_window_axis analogue across the scaled active rect).',
            },
            'alternatives_considered': [
                {'option': 'Aston-style 1:1 window 1206x2622 with same stride', 'result': 'impossible on 1116x2480; rejected by window origin bounds'},
                {'option': 'non-uniform stretch fill whole panel (sx=1116/1206=0.925373, sy=2480/2622=0.945843)', 'result': 'viable simpler fallback without bars, but distorts Y by ~2.2%; not preferred'},
                {'option': 'different smaller iPhone screen class (e.g. 1080x2340) in 1:1 letterbox', 'result': 'could fit panel but changes iPhone17,1 artwork/identity and policy assumptions; rejected for this iPhone16 Pro milestone'},
                {'option': 'report physical 1116x2480 to iOS', 'result': 'mismatch with staged artwork 2622/@3 and risks missing screen class; rejected'},
            ],
        },
        'helper': {
            'path': str(HELPER.relative_to(WORK)),
            'sha256': hashlib.sha256(HELPER.read_bytes()).hexdigest(),
            'guard': 'board-only helper; call only when iOS 27 guard (e.g. nx-ios27-scale=1) active; absent on iPadOS path',
            'functions': ['nx_ios27_display_config_ok', 'nx_ios27_scale_rect', 'nx_ios27_scale_src_for_dst',
                          'nx_ios27_touch_axis', 'nx_ios27_touch_map', 'nx_ios27_scale_frame'],
        },
        'current_source_facts': facts,
        'integration_steps': [
            '1. Keep the physical panel path untouched: GOP remains 1116x2480, prepare-nx729j-display.py/Nx729jDisplayResources.h panel bounds and Nx729jPanelRefresh.cpp.inc DCS/PHY unchanged. The firmware DPU keeps scanning the 1116x2480 boot framebuffer.',
            '2. Copy ios27-nx729j-display-scale.h into the iOS 27 build tree (build-gop-legacy-display-27.py iOS_ABI path or a new ios27 prepare script that patches only the build copy; do not edit shared GopFramebuffer). Enable only for iOS profile via a guarded boot arg such as nx-ios27-scale=1, not by default.',
            '3. NativeLegacyDisplay.cpp startHardware(): validate physical PE video 1116x2480/stride/mapping as now; when nx-ios27-scale=1 and nx_ios27_display_config_ok(...), call installBootDimensions(1206, 2622) so getDisplayDimensions() and installDefaultSurface() use the logical iPhone17,1 UI geometry. Pass physical 1116x2480 to native_legacy_gop_mapping_observed() or make LegacyDisplayProbe validate physical panel dims while keeping logical reported width/height.',
            '4. NativeLegacyDisplay.cpp validateSwap()/kickOnce(): validate request dims and source surface against logical 1206x2622 (source stride >=1206*4, allocation/descriptor bounds); validate destination bootMapping against physical PE video 1116x2480/rowBytes. Blank swaps fill physical 1116x2480 with 0xff000000.',
            '5. NativeLegacyDisplay.cpp CPU BGRA copy path: replace native_legacy_copy_pixels() with nx_ios27_scale_frame(bootMapping VA, length, video.v_rowBytes, surface VA, source length, sourceStride) when guarded. For half-float surfaces, convert via existing table and scale using nx_ios27_scale_src_for_dst or add a fused half-scale row helper. For first bring-up disable GPU handoff/direct scanout (iOS profile boot args must not inherit sheng-fb-gpu=1 or sheng-dpu-scanout=2); those paths require a panel-size scaled staging surface/GPU scaler and must not scan 1206x2622 directly because NxDisplayPipe bounds reject it.',
            '6. LegacyDisplayProbe.cpp native_legacy_gop_mapping_observed(): publish /chosen display-scale=3 (set offline-legacy-unit-scale=3 in iOS profile boot args, not current 2) and validate/pulse-anchor against physical 1116x2480 video rather than logical 1206x2622 dimensions (iOS 27 LegacyDisplaySupport27 already stubs pulse anchor off).',
            '7. Touch: in NX board touch path (Nx729jGoodixTouch.cpp publish() or Nx board adapter around NativeHidInput::touchSend()), after raw 16x -> 0..32767 panel-normalised conversion apply nx_ios27_touch_map() before writing native_touch_xs/ys in HID units (rescale back to 30479/20319) or apply in NativeHidInput before transformCoordinate; keep edge-contact/hid dispatch unchanged. Horizontal stays full width; vertical excludes the 27+27 letterbox rows and clamps border touches.',
            '8. Device tree/product identity: keep staged iPhone17,1 artwork-device-subtype=2622, artwork-scale-factor=3, artwork-device-idiom=phone. Ensure /chosen display-scale=3 matches.',
            '9. Validation order: run this host check; build iOS profile with guard + CPU copy mode first; confirm 402x874 @3x screen class, 1206x2622 surfaces accepted, panel shows 1116x2426 active image with 27-row bars; verify touch corners/edges and Home/edge gestures. Only then add GPU/DPU scaling performance path (Metal render/compute downscale into 1116x2480 scanout or DPU-compatible staging slots) keeping panel/PHY/DSI and 120Hz work intact.',
        ],
        'notes': [
            'Existing board.toml is shared with iPadOS and currently sets offline-legacy-unit-scale=2, sheng-fb-gpu=1 and sheng-dpu-scanout=2; no existing file or board.toml was modified by this analysis.',
            'The helper header is a new guarded board file under scripts; it is not yet wired into the build or any running image.',
        ],
    }
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(plan, indent=2) + '\n')
    print(f'wrote {args.out}')


if __name__ == '__main__':
    main()
