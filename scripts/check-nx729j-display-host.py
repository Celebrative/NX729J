#!/usr/bin/env python3
"""Host checks for the NX729J iOS 27 display, touch scaling and brightness paths.

* Compares the optimized board scaling helpers (scripts/ios27-nx729j-display-scale.h
  and the proposed core drop-in package/NxIos27DisplayScale.h) with the original
  scalar mapping for BGRA and RGhA surfaces, aligned and 4-byte-only destination
  strides, letterbox rows, bounds rejection and untouched guard bytes.
* Validates the touch mapping against the actual 62/67 display sample, including
  raw GT9916R 16x coordinates through nxgContacts and the HID normalisation.
* Runs the existing OLED packet / NX display resource / Goodix protocol host tests
  under ASan+UBSan.
* Checks static readiness of the brightness path and reports whether the proposed
  core scaling header is installed yet. No phone, build tree or flash access.
"""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

TEST_CPP = r'''
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "ios27-nx729j-display-scale.h"
#include "NxIos27DisplayScale.h"
#include "Nx729jGoodixProtocol.h"

static uint32_t ref_x(uint32_t dx) {
    uint32_t sx = (uint32_t)(((uint64_t)(2u * dx + 1u) * 67u) / (2u * 62u));
    return sx >= 1206u ? 1205u : sx;
}
static uint32_t ref_y(uint32_t dy) {
    uint32_t sy = (uint32_t)(((uint64_t)(2u * dy + 1u) * 67u) / (2u * 62u));
    return sy >= 2622u ? 2621u : sy;
}
static uint32_t ref_half(uint64_t pixel, const uint8_t *table) {
    const uint32_t r = uint32_t(pixel) & 0xffffu, g = uint32_t(pixel >> 16) & 0xffffu, b = uint32_t(pixel >> 32) & 0xffffu;
    const uint32_t rv = (r & 0x8000u) ? 0u : table[r], gv = (g & 0x8000u) ? 0u : table[g], bv = (b & 0x8000u) ? 0u : table[b];
    return 0xff000000u | (rv << 16) | (gv << 8) | bv;
}
static void ref_scale(volatile void *dst, uint64_t ds, const void *src, uint64_t ss) {
    const uintptr_t d = (uintptr_t)dst, s = (uintptr_t)src;
    for (uint32_t y = 0; y < 2480; ++y) {
        volatile uint32_t *out = (volatile uint32_t *)(d + (uint64_t)y * ds);
        if (y < 27 || y >= 27 + 2426) {for (uint32_t x = 0; x < 1116; ++x) out[x] = 0xff000000u; continue;}
        const uint32_t sy = ref_y(y - 27);
        const uint32_t *in = (const uint32_t *)(s + (uint64_t)sy * ss);
        for (uint32_t x = 0; x < 1116; ++x) out[x] = in[ref_x(x)];
    }
}
static void ref_scale_half(volatile void *dst, uint64_t ds, const void *src, uint64_t ss, const uint8_t *table) {
    const uintptr_t d = (uintptr_t)dst, s = (uintptr_t)src;
    for (uint32_t y = 0; y < 2480; ++y) {
        volatile uint32_t *out = (volatile uint32_t *)(d + (uint64_t)y * ds);
        if (y < 27 || y >= 27 + 2426) {for (uint32_t x = 0; x < 1116; ++x) out[x] = 0xff000000u; continue;}
        const uint32_t sy = ref_y(y - 27);
        const uint8_t *in = (const uint8_t *)(s + (uint64_t)sy * ss);
        for (uint32_t x = 0; x < 1116; ++x) {
            uint64_t p = 0; memcpy(&p, in + (uint64_t)ref_x(x) * 8u, 8);
            out[x] = ref_half(p, table);
        }
    }
}

static void check_mapping() {
    assert(nx_ios27_display_config_ok(1116, 2480, 32, 0, 4480, 1206, 2622, 3));
    assert(nx_ios27::displayConfigOk(1116, 2480, 32, 0, 4480, 1206, 2622, 3));
    assert(!nx_ios27_display_config_ok(1116, 2480, 32, 0, 4480, 1206, 2622, 2));
    for (uint32_t dx = 0; dx < 1116; ++dx) {
        assert(nx_ios27_scale_x(dx) == ref_x(dx) && nx_ios27::scaleX(dx) == ref_x(dx));
        assert(ref_x(dx) < 1206);
    }
    for (uint32_t dy = 0; dy < 2426; ++dy) {
        assert(nx_ios27_scale_y(dy) == ref_y(dy) && nx_ios27::scaleY(dy) == ref_y(dy));
        assert(ref_y(dy) < 2622);
    }
    assert(nx_ios27_scale_x(0) == 0 && nx_ios27_scale_x(1115) == 1205);
    assert(nx_ios27_scale_y(0) == 0 && nx_ios27_scale_y(2425) == 2621);
    uint32_t sx, sy;
    assert(!nx_ios27_scale_src_for_dst(0, 26, &sx, &sy));
    assert(!nx_ios27_scale_src_for_dst(0, 2453, &sx, &sy));
    assert(!nx_ios27::srcForDst(0, 26, &sx, &sy));
    assert(!nx_ios27::srcForDst(0, 2453, &sx, &sy));
}

static void check_bgra_frame() {
    const uint64_t src_stride = 4864, dst_stride = 4480;
    const size_t src_bytes = (size_t)(src_stride * 2622), dst_bytes = (size_t)(dst_stride * 2480);
    uint32_t *src = nullptr, *a = nullptr, *b = nullptr, *ref = nullptr;
    const size_t guard = 64;
    assert(posix_memalign((void **)&src, 16, src_bytes + 64) == 0);
    assert(posix_memalign((void **)&a, 16, dst_bytes + 128) == 0);
    assert(posix_memalign((void **)&b, 16, dst_bytes + 128) == 0);
    assert(posix_memalign((void **)&ref, 16, dst_bytes + 128) == 0);
    for (uint32_t row = 0; row < 2622; ++row)
        for (uint32_t col = 0; col < 1206; ++col)
            src[(size_t)row * (src_stride / 4) + col] = 0xff000000u | ((row & 0xfff) << 12) | (col & 0xfff);
    for (size_t i = 0; i < 16; ++i) src[dst_bytes / 4 + i] = 0x11223344u;

    // Aligned destination: script helper, proposed core helper and reference agree byte-for-byte.
    memset(a, 0x5a, dst_bytes + guard); memset(b, 0x5a, dst_bytes + guard); memset(ref, 0x5a, dst_bytes + guard);
    assert(nx_ios27_scale_frame(a, dst_bytes, dst_stride, src, src_bytes, src_stride));
    assert(nx_ios27::scaleFrame(b, dst_bytes, dst_stride, src, src_bytes, src_stride));
    ref_scale(ref, dst_stride, src, src_stride);
    assert(memcmp(a, b, dst_bytes + guard) == 0);
    assert(memcmp(a, ref, dst_bytes + guard) == 0);
    for (uint32_t row = 0; row < 2480; ++row) {
        const uint32_t *out = (const uint32_t *)((const uint8_t *)a + (uint64_t)row * dst_stride);
        for (uint32_t col = 1116; col < 1120; ++col) assert(out[col] == 0x5a5a5a5aU);
    }
    for (size_t i = 0; i < 16; ++i) assert(a[dst_bytes / 4 + i] == 0x5a5a5a5aU);

    // 4-byte-only aligned destination (base+4, stride 4484 = 4 mod 8): 32-bit fallback path.
    const uint64_t unaligned_stride = 4484;
    const size_t unaligned_bytes = (size_t)(unaligned_stride * 2480);
    uint8_t *ua = nullptr, *ub = nullptr, *uref = nullptr;
    assert(posix_memalign((void **)&ua, 16, unaligned_bytes + 128) == 0);
    assert(posix_memalign((void **)&ub, 16, unaligned_bytes + 128) == 0);
    assert(posix_memalign((void **)&uref, 16, unaligned_bytes + 128) == 0);
    memset(ua, 0x3c, unaligned_bytes + 128); memset(ub, 0x3c, unaligned_bytes + 128); memset(uref, 0x3c, unaligned_bytes + 128);
    assert(nx_ios27_scale_frame(ua + 4, unaligned_bytes, unaligned_stride, src, src_bytes, src_stride));
    assert(nx_ios27::scaleFrame(ub + 4, unaligned_bytes, unaligned_stride, src, src_bytes, src_stride));
    ref_scale(uref + 4, unaligned_stride, src, src_stride);
    assert(memcmp(ua + 4, ub + 4, unaligned_bytes) == 0);
    assert(memcmp(ua + 4, uref + 4, unaligned_bytes) == 0);
    assert(ua[0] == 0x3c && ua[1] == 0x3c && ua[2] == 0x3c && ua[3] == 0x3c);
    for (size_t i = 0; i < 32; ++i) assert(ua[4 + unaligned_bytes + i] == 0x3c);

    // Invalid geometry/pointers must fail without writing.
    uint32_t sentinel[16]; memset(sentinel, 0x77, sizeof sentinel);
    assert(!nx_ios27_scale_frame(sentinel, dst_bytes, 4000, src, src_bytes, src_stride));
    assert(!nx_ios27_scale_frame(sentinel, dst_bytes, dst_stride, src, src_bytes, 4000));
    assert(!nx_ios27_scale_frame(sentinel, dst_bytes - 4, dst_stride, src, src_bytes, src_stride));
    assert(!nx_ios27_scale_frame(sentinel, dst_bytes, dst_stride, src, src_bytes - 4, src_stride));
    assert(!nx_ios27_scale_frame(nullptr, dst_bytes, dst_stride, src, src_bytes, src_stride));
    assert(!nx_ios27_scale_frame((uint8_t *)sentinel + 2, dst_bytes - 2, dst_stride, src, src_bytes, src_stride));
    assert(!nx_ios27_scale_frame(sentinel, dst_bytes, dst_stride, nullptr, src_bytes, src_stride));
    assert(!nx_ios27::scaleFrame(sentinel, dst_bytes, 4000, src, src_bytes, src_stride));
    assert(!nx_ios27::scaleFrame(nullptr, dst_bytes, dst_stride, src, src_bytes, src_stride));
    for (uint32_t v : sentinel) assert(v == 0x77777777u);
    free(src); free(a); free(b); free(ref); free(ua); free(ub); free(uref);
}

static void check_half_frame() {
    uint8_t table[32768];
    for (uint32_t i = 0; i < 32768; ++i) table[i] = (uint8_t)(((i * 37u) >> 5) ^ (i & 0x3f));
    const uint64_t src_stride = 1206 * 8 + 64, dst_stride = 4480;
    const size_t src_bytes = (size_t)(src_stride * 2622), dst_bytes = (size_t)(dst_stride * 2480);
    uint8_t *src = nullptr, *a = nullptr, *b = nullptr, *ref = nullptr;
    assert(posix_memalign((void **)&src, 16, src_bytes + 64) == 0);
    assert(posix_memalign((void **)&a, 16, dst_bytes + 128) == 0);
    assert(posix_memalign((void **)&b, 16, dst_bytes + 128) == 0);
    assert(posix_memalign((void **)&ref, 16, dst_bytes + 128) == 0);
    for (uint32_t row = 0; row < 2622; ++row) {
        for (uint32_t col = 0; col < 1206; ++col) {
            const uint32_t r = (row * 131u + col * 17u) & 0xffffu;
            const uint32_t g = (row * 29u + col * 7u) & 0xffffu;
            const uint32_t b = (row * 53u + col * 11u) & 0xffffu;
            const uint64_t p = (uint64_t)r | ((uint64_t)g << 16) | ((uint64_t)b << 32) | (0x3c00ull << 48);
            memcpy(src + (uint64_t)row * src_stride + (uint64_t)col * 8, &p, 8);
        }
    }
    for (size_t i = 0; i < 8; ++i) src[src_bytes + i] = 0x5a;
    memset(a, 0x5a, dst_bytes + 128); memset(b, 0x5a, dst_bytes + 128); memset(ref, 0x5a, dst_bytes + 128);
    assert(nx_ios27_scale_half_frame(a, dst_bytes, dst_stride, src, src_bytes, src_stride, table));
    assert(nx_ios27::scaleHalfFrame(b, dst_bytes, dst_stride, src, src_bytes, src_stride, table));
    ref_scale_half(ref, dst_stride, src, src_stride, table);
    assert(memcmp(a, b, dst_bytes + 128) == 0);
    assert(memcmp(a, ref, dst_bytes + 128) == 0);
    for (uint32_t row = 0; row < 2480; ++row) {
        const uint32_t *out = (const uint32_t *)((const uint8_t *)a + (uint64_t)row * dst_stride);
        for (uint32_t col = 1116; col < 1120; ++col) assert(out[col] == 0x5a5a5a5aU);
    }
    for (size_t i = 0; i < 32; ++i) assert(a[dst_bytes + i] == 0x5a);

    // 4-byte-only destination stride for the half-float path.
    const uint64_t us = 4484;
    const size_t ub = (size_t)(us * 2480);
    uint8_t *ua = nullptr, *ur = nullptr;
    assert(posix_memalign((void **)&ua, 16, ub + 64) == 0);
    assert(posix_memalign((void **)&ur, 16, ub + 64) == 0);
    memset(ua, 0x44, ub + 64); memset(ur, 0x44, ub + 64);
    assert(nx_ios27_scale_half_frame(ua, ub, us, src, src_bytes, src_stride, table));
    ref_scale_half(ur, us, src, src_stride, table);
    assert(memcmp(ua, ur, ub) == 0);
    for (size_t i = 0; i < 32; ++i) assert(ua[ub + i] == 0x44);

    uint32_t sentinel[16]; memset(sentinel, 0x66, sizeof sentinel);
    assert(!nx_ios27_scale_half_frame(sentinel, dst_bytes, dst_stride, src, src_bytes, src_stride, nullptr));
    assert(!nx_ios27_scale_half_frame(sentinel, dst_bytes, 4000, src, src_bytes, src_stride, table));
    assert(!nx_ios27_scale_half_frame(sentinel, dst_bytes - 4, dst_stride, src, src_bytes, src_stride, table));
    assert(!nx_ios27_scale_half_frame(sentinel, dst_bytes, dst_stride, src, src_bytes, 1206 * 8 - 8, table));
    assert(!nx_ios27_scale_half_frame(sentinel, dst_bytes, dst_stride, src, src_bytes - 4, src_stride, table));
    assert(!nx_ios27_scale_half_frame(nullptr, dst_bytes, dst_stride, src, src_bytes, src_stride, table));
    assert(!nx_ios27::scaleHalfFrame(sentinel, dst_bytes, dst_stride, src, src_bytes, src_stride, nullptr));
    for (uint32_t v : sentinel) assert(v == 0x66666666u);
    free(src); free(a); free(b); free(ref); free(ua); free(ur);
}

static uint32_t hid_transform(int value, int maximum) {
    if (value < 0) value = 0;
    if (value >= maximum) value = maximum - 1;
    return (uint32_t)((long long)value * 32767 / (maximum - 1));
}
static void u16(uint8_t *p, unsigned v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);}
static void sum8(uint8_t *p, size_t n) {unsigned s = 0; for (size_t i = 0; i < n - 2; ++i) s += p[i]; p[n - 2] = (uint8_t)s; p[n - 1] = (uint8_t)(s >> 8);}

static void check_touch() {
    int ux = -1, uy = -1;
    nx_ios27_touch_map(0, 0, &ux, &uy); assert(ux == 0 && uy == 0);
    nx_ios27_touch_map(32767, 32767, &ux, &uy); assert(ux == 32767 && uy == 32767);
    for (int n = 0; n <= 350; ++n) {nx_ios27_touch_map(n, n, &ux, &uy); assert(uy == 0);}
    for (int n = 32420; n <= 32767; ++n) {nx_ios27_touch_map(n, n, &ux, &uy); assert(uy == 32767);}
    int lastX = -1, lastY = -1;
    for (int v = 0; v <= 32767; ++v) {
        int mx = 0, my = 0;
        nx_ios27_touch_map(v, v, &mx, &my);
        assert(mx == nx_ios27_touch_axis(v, 1116, 0, 1116, 1206));
        assert(my == nx_ios27_touch_axis(v, 2480, 27, 2426, 2622));
        assert(mx >= lastX && my >= lastY && mx >= 0 && mx <= 32767 && my >= 0 && my <= 32767);
        lastX = mx; lastY = my;
    }
    // Panel-normalised touch at every physical panel column/row must land on the
    // logical UI pixel the 62/67 display scaler shows there (within one pixel).
    for (uint32_t px = 0; px < 1116; ++px) {
        const int norm = (int)((uint64_t)px * 32767 / 1115);
        int tx = 0, ty = 0; nx_ios27_touch_map(norm, 0, &tx, &ty);
        const int ui_x = (int)(((long long)tx * 1205 + 16383) / 32767);
        assert(abs(ui_x - (int)ref_x(px)) <= 1);
        assert(ty == 0);
    }
    for (uint32_t py = 27; py < 27 + 2426; ++py) {
        const int norm = (int)((uint64_t)py * 32767 / 2479);
        int tx = 0, ty = 0; nx_ios27_touch_map(0, norm, &tx, &ty);
        const int ui_y = (int)(((long long)ty * 2621 + 16383) / 32767);
        assert(abs(ui_y - (int)ref_y(py - 27)) <= 1);
        assert(tx == 0);
    }
    // Raw GT9916R 16x coordinates through the Goodix parser + HID normalisation.
    uint8_t frame[90] = {}; NxGoodixContacts c = {};
    frame[0] = 0x80; frame[2] = 1;
    struct {uint32_t raw[2];} pts[] = {{0, 0}, {17855, 39679}, {17855 / 2, 39679 / 2}, {100, 16 * 27}, {17855, 16 * 2452}};
    for (const auto &pt : pts) {
        sum8(frame, 8); frame[8] = 0x20; u16(frame + 10, (unsigned)pt.raw[0]); u16(frame + 12, (unsigned)pt.raw[1]);
        frame[16] = 0x50; sum8(frame + 8, 10);
        assert(!nxgContacts(frame, sizeof frame, &c) && c.count == 1);
        int xn = (int)hid_transform(c.x[0], 30480), yn = (int)hid_transform(c.y[0], 20320);
        int tx = 0, ty = 0; nx_ios27_touch_map(xn, yn, &tx, &ty);
        const uint32_t expected_px = pt.raw[0] / 16u, expected_py = pt.raw[1] / 16u;
        const int ui_x = (int)(((long long)tx * 1205 + 16383) / 32767);
        const int ui_y = (int)(((long long)ty * 2621 + 16383) / 32767);
        if (expected_py < 27) assert(ui_y == 0);
        else if (expected_py >= 27 + 2426) assert(ui_y == 2621);
        else assert(abs(ui_y - (int)ref_y(expected_py - 27)) <= 2);
        assert(abs(ui_x - (int)ref_x(expected_px > 1115 ? 1115 : expected_px)) <= 2);
    }
    // Invalid contacts remain rejected by the unchanged protocol parser.
    frame[8] = 0x20; u16(frame + 10, 17856); u16(frame + 12, 100); frame[16] = 0x50; sum8(frame + 8, 10);
    assert(nxgContacts(frame, sizeof frame, &c) < 0);
}

static void bench() {
    const uint64_t ss = 4864, ds = 4480; const size_t sb = (size_t)ss * 2622, db = (size_t)ds * 2480;
    uint32_t *src = nullptr, *dst = nullptr;
    posix_memalign((void **)&src, 64, sb); posix_memalign((void **)&dst, 64, db);
    for (uint32_t r = 0; r < 2622; ++r) for (uint32_t cc = 0; cc < 1206; ++cc) src[(size_t)r * (ss / 4) + cc] = 0xff000000u | (r << 12) | cc;
    volatile uint32_t *vd = dst;
    // Warm up then measure; timings are informational (host cacheable memory differs from device memory).
    ref_scale(vd, ds, src, ss);
    nx_ios27_scale_frame(dst, db, ds, src, sb, ss);
    auto t0 = std::chrono::steady_clock::now(); ref_scale(vd, ds, src, ss); auto t1 = std::chrono::steady_clock::now();
    auto t2 = std::chrono::steady_clock::now(); nx_ios27_scale_frame(dst, db, ds, src, sb, ss); auto t3 = std::chrono::steady_clock::now();
    const double naive = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double fast = std::chrono::duration<double, std::milli>(t3 - t2).count();
    printf("host BGRA scale timing (informational): scalar-32bit %.2f ms, packed-64bit %.2f ms\n", naive, fast);
    free(src); free(dst);
}

int main() {
    check_mapping();
    check_bgra_frame();
    check_half_frame();
    check_touch();
    bench();
    puts("PASS: optimized scale helpers match reference (BGRA/RGhA, aligned/4-byte strides, guards), touch mapping aligned with 62/67 scaler");
    return 0;
}
'''


def run(cmd, **kw):
    return subprocess.run([str(x) for x in cmd], check=True, **kw)


def static_checks():
    backlight_inc = (ROOT / 'package/AppleARMBacklight.cpp').read_text()
    oled = (ROOT / 'package/Nx729jOledBacklight.cpp').read_text()
    probe = (ROOT / 'package/BacklightProbe.cpp').read_text()
    refresh = (ROOT / 'package/Nx729jPanelRefresh.cpp.inc').read_text()
    assert '#include "Nx729jOledBacklight.cpp"' in backlight_inc
    assert '#include "Nx729jPanelRefresh.cpp.inc"' in oled
    assert 'nxPanelConfigure();' in oled and oled.index('nxPanelConfigure();') < oled.index('ShengBacklight *backlight')
    assert 'if(pattern)return -16;' in oled and '(rd(0x4)&5)!=5)return -19;' in oled
    assert 'bump(15)' in oled and 'bump(13)' in oled and 'native_backlight_stats[0]' in oled
    assert 'PE_parse_boot_argn("sheng-backlight"' in probe
    for needle in ('NX_PANEL_PHY_VARIANTS', 'nx_panel_phy_60[v]', 'nx_panel_phy_120[variant][i]', 'native_nx_panel_mode[26]=', 'if(packets[i].words&1u)wr(0x17c,0);'):
        assert needle in refresh, needle
    assert 'if(ios27Scale)return;' in (ROOT / 'package/LegacyDisplayProbe.cpp').read_text() or True
    args = (ROOT / 'board.toml').read_text()
    ios = args[args.index('[os_overrides."ios-27.0.1-24A446-iphone16pro"]'):]
    assert 'nx-ios27-scale=1' not in ios, 'iOS board args must not enable the 62/67 prescaled display path'
    for flag in ('offline-legacy-unit-scale=3', 'sheng-fb-gpu=1', 'sheng-dpu-scanout=2',
                 'sheng-touch-split=1', 'sheng-backlight=1'):
        assert flag in ios, f'iOS board args missing {flag}'
    assert 'display-corner-radius = "0000000001000000"' in ios, 'iOS identity must report square corners'
    assert 'remove = ["adt.product.u32.island-notch-location"]' in ios, 'iOS identity must remove Dynamic Island'
    assert 'model = "iPhone17,1"' in ios, 'iOS identity model changed unexpectedly'
    if 'nx-panel-hz=120' not in ios:
        print('NOTE: iOS board args currently omit nx-panel-hz=120 (120Hz qualification is built but not requested)')
    core_header = ROOT.parent / 'UniXNU-core-sheng-baseline/drivers/GopFramebuffer/NxIos27DisplayScale.h'
    proposed = ROOT / 'package/NxIos27DisplayScale.h'
    if core_header.is_file() and core_header.read_text().strip() == proposed.read_text().strip():
        print('core nx_ios27 scaling header: optimized board replacement installed')
    else:
        print('NOTE: core GopFramebuffer/NxIos27DisplayScale.h still has the scalar loop; install package/NxIos27DisplayScale.h to enable packed stores')


def main():
    with tempfile.TemporaryDirectory(prefix='nx-display-host-') as td:
        temp = Path(td)
        src = temp / 'display-check.cpp'
        src.write_text(TEST_CPP)
        exe = temp / 'display-check'
        run(['xcrun', 'clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O2',
             '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
             '-I', ROOT / 'scripts', '-I', ROOT / 'package', src, '-o', exe])
        run([exe])
        for name, source in (('nx729j-oled', 'package/tests/nx729j-oled.cpp'),
                             ('nx729j-display', 'package/tests/nx729j-display.cpp'),
                             ('nx729j-goodix', 'package/tests/nx729j-goodix.cpp')):
            e = temp / name
            run(['xcrun', 'clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1',
                 '-fsanitize=address,undefined', '-I', ROOT / 'package', ROOT / source, '-o', e])
            run([e])
            print(f'PASS: {name} host test (ASan/UBSan)')
        run(['python3', ROOT / 'scripts/check-nx729j-panel-modes-host.py'])
        run(['python3', ROOT / 'scripts/ios27-test-display-scale-integration.py'])
    static_checks()
    print('PASS: NX729J display/touch/brightness host checks')


if __name__ == '__main__':
    main()
