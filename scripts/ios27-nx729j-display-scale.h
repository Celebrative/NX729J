// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J iOS 27 board-only display scaling helper.
//
// iPhone 16 Pro (iPhone17,1) presents a 1206 x 2622 logical framebuffer
// (402 x 874 points at display-scale 3). The NX729J panel is 1116 x 2480, so a
// 1:1 Aston-style window cannot fit. This helper uniformly fits the 1206-wide
// logical frame into the 1116-wide panel (scale 1116/1206 = 62/67) and centres
// the resulting 1116 x 2426 image with 27 black rows above and below.
// The physical GOP/DPU/DSI mode stays 1116 x 2480. Guarded: only call these
// helpers when the iOS 27 board option (e.g. nx-ios27-scale=1) is active; the
// iPadOS path never includes or calls this adapter.
//
// The scaler writes the GOP scanout, which the display driver maps as
// kIOMapInhibitCache device memory. Pixel-at-a-time 32-bit volatile stores are
// the dominant frame cost (the generic copy helper in NativeLegacyRequest.h
// already packs 8 pixels into four 64-bit stores for that reason), so the row
// loops assemble 8 output pixels in registers and issue four 64-bit stores (or
// one 64-bit store per pair) when the destination base and stride are 8-byte
// aligned. A 4-byte aligned destination keeps a 32-bit fallback; the pixels
// written are identical in both cases.
#ifndef NX729J_IOS27_DISPLAY_SCALE_H
#define NX729J_IOS27_DISPLAY_SCALE_H
#include <stdint.h>

#define NX_IOS27_UI_WIDTH        1206u
#define NX_IOS27_UI_HEIGHT       2622u
#define NX_IOS27_UI_SCALE        3u
#define NX_IOS27_PANEL_WIDTH     1116u
#define NX_IOS27_PANEL_HEIGHT    2480u
// gcd(1116, 1206) = 18 -> exact uniform scale is 62/67.
#define NX_IOS27_SCALE_NUM       62u
#define NX_IOS27_SCALE_DEN       67u
#define NX_IOS27_OUT_X           0u
#define NX_IOS27_OUT_Y           27u
#define NX_IOS27_OUT_WIDTH       1116u
#define NX_IOS27_OUT_HEIGHT      2426u
#define NX_IOS27_BLACK           0xff000000u

// True only for the exact NX729J panel/GOP geometry and the iPhone17,1 logical mode.
static inline int nx_ios27_display_config_ok(uint32_t panel_w, uint32_t panel_h, uint32_t depth,
    uint32_t rotate, uint32_t row_bytes, uint32_t ui_w, uint32_t ui_h, uint32_t scale) {
    return panel_w == NX_IOS27_PANEL_WIDTH && panel_h == NX_IOS27_PANEL_HEIGHT && depth == 32 &&
        !rotate && row_bytes >= NX_IOS27_PANEL_WIDTH * 4u && row_bytes <= 65535u &&
        ui_w == NX_IOS27_UI_WIDTH && ui_h == NX_IOS27_UI_HEIGHT && scale == NX_IOS27_UI_SCALE;
}

static inline void nx_ios27_scale_rect(uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h) {
    if (x) *x = NX_IOS27_OUT_X;
    if (y) *y = NX_IOS27_OUT_Y;
    if (w) *w = NX_IOS27_OUT_WIDTH;
    if (h) *h = NX_IOS27_OUT_HEIGHT;
}

static inline uint32_t nx_ios27_scale_x(uint32_t dx) {
    uint32_t sx = (uint32_t)(((uint64_t)(2u * dx + 1u) * NX_IOS27_SCALE_DEN) / (2u * NX_IOS27_SCALE_NUM));
    return sx >= NX_IOS27_UI_WIDTH ? NX_IOS27_UI_WIDTH - 1u : sx;
}

static inline uint32_t nx_ios27_scale_y(uint32_t dy) {
    uint32_t sy = (uint32_t)(((uint64_t)(2u * dy + 1u) * NX_IOS27_SCALE_DEN) / (2u * NX_IOS27_SCALE_NUM));
    return sy >= NX_IOS27_UI_HEIGHT ? NX_IOS27_UI_HEIGHT - 1u : sy;
}

// Map one physical panel pixel to the source logical pixel. Returns 0 for the
// black letterbox rows (or out-of-panel coordinates), 1 for an active pixel.
static inline int nx_ios27_scale_src_for_dst(uint32_t dst_x, uint32_t dst_y, uint32_t *src_x, uint32_t *src_y) {
    if (dst_x >= NX_IOS27_PANEL_WIDTH || dst_y >= NX_IOS27_PANEL_HEIGHT) return 0;
    if (dst_y < NX_IOS27_OUT_Y || dst_y >= NX_IOS27_OUT_Y + NX_IOS27_OUT_HEIGHT) return 0;
    const uint32_t dx = dst_x - NX_IOS27_OUT_X, dy = dst_y - NX_IOS27_OUT_Y;
    // Nearest-neighbour centre sample for exact 62/67 downscale.
    if (src_x) *src_x = nx_ios27_scale_x(dx);
    if (src_y) *src_y = nx_ios27_scale_y(dy);
    return 1;
}

// Map a panel-normalised digitizer axis (0..32767, like Aston's tb_window_axis)
// into the logical UI's normalised axis. Pixels in the letterbox clamp to the
// nearest UI edge so edge gestures still start at the screen edge.
static inline int nx_ios27_touch_axis(int norm, uint32_t panel_extent, uint32_t origin,
    uint32_t extent, uint32_t ui_extent) {
    if (norm < 0) norm = 0;
    if (norm > 32767) norm = 32767;
    if (panel_extent < 2u || extent < 2u || ui_extent < 2u || origin > panel_extent || extent > panel_extent - origin)
        return norm;
    int64_t px = ((int64_t)norm * (panel_extent - 1u) + 16383) / 32767; // nearest panel pixel
    px -= origin;
    if (px < 0) px = 0;
    if (px > (int64_t)extent - 1) px = (int64_t)extent - 1;
    const int64_t ui = (px * ((int64_t)ui_extent - 1) + ((int64_t)extent - 1) / 2) / ((int64_t)extent - 1);
    int out = (int)((ui * 32767 + ((int64_t)ui_extent - 1) / 2) / ((int64_t)ui_extent - 1));
    if (out < 0) out = 0;
    if (out > 32767) out = 32767;
    return out;
}

// Goodix/panel-normalised X/Y -> UI-normalised X/Y. For the width-fit mapping
// X spans the full panel width and Y excludes the 27-row letterbox bands.
static inline void nx_ios27_touch_map(int norm_x, int norm_y, int *ui_x, int *ui_y) {
    const int x = nx_ios27_touch_axis(norm_x, NX_IOS27_PANEL_WIDTH, NX_IOS27_OUT_X,
                                      NX_IOS27_OUT_WIDTH, NX_IOS27_UI_WIDTH);
    const int y = nx_ios27_touch_axis(norm_y, NX_IOS27_PANEL_HEIGHT, NX_IOS27_OUT_Y,
                                      NX_IOS27_OUT_HEIGHT, NX_IOS27_UI_HEIGHT);
    if (ui_x) *ui_x = x;
    if (ui_y) *ui_y = y;
}

static inline uint32_t nx_ios27_half_to_bgra(uint64_t pixel, const uint8_t *table) {
    const uint32_t r = uint32_t(pixel) & 0xffffu;
    const uint32_t g = uint32_t(pixel >> 16) & 0xffffu;
    const uint32_t b = uint32_t(pixel >> 32) & 0xffffu;
    const uint32_t rv = (r & 0x8000u) ? 0u : table[r];
    const uint32_t gv = (g & 0x8000u) ? 0u : table[g];
    const uint32_t bv = (b & 0x8000u) ? 0u : table[b];
    return 0xff000000u | (rv << 16) | (gv << 8) | bv;
}

static inline uint64_t nx_ios27_pack2(uint32_t lo, uint32_t hi) {
    return (uint64_t)lo | ((uint64_t)hi << 32);
}

static inline void nx_ios27_fill_row(uint8_t *row, int wide) {
    if (wide) {
        volatile uint64_t *out = (volatile uint64_t *)row;
        const uint64_t value = nx_ios27_pack2(NX_IOS27_BLACK, NX_IOS27_BLACK);
        uint32_t x = 0;
        for (; x + 8 <= NX_IOS27_PANEL_WIDTH; x += 8) {
            out[x / 2] = value; out[x / 2 + 1] = value;
            out[x / 2 + 2] = value; out[x / 2 + 3] = value;
        }
        for (; x + 2 <= NX_IOS27_PANEL_WIDTH; x += 2) out[x / 2] = value;
        if (x < NX_IOS27_PANEL_WIDTH) ((volatile uint32_t *)row)[x] = NX_IOS27_BLACK;
    } else {
        volatile uint32_t *out = (volatile uint32_t *)row;
        for (uint32_t x = 0; x < NX_IOS27_PANEL_WIDTH; ++x) out[x] = NX_IOS27_BLACK;
    }
}

// CPU BGRA frame scalar: scale the 1206x2622 source into the 1116x2480 device
// scanout and paint both 27-row letterbox bands opaque black. Returns 1 on a
// validated write, 0 without touching memory on a bad geometry/pointer.
static inline int nx_ios27_scale_frame(volatile void *dst, uint64_t dst_bytes, uint64_t dst_stride,
    const void *src, uint64_t src_bytes, uint64_t src_stride) {
    const uintptr_t d = (uintptr_t)dst, s = (uintptr_t)src;
    if (!d || !s || (d & 3u) || (dst_stride & 3u) || dst_stride < (uint64_t)NX_IOS27_PANEL_WIDTH * 4u ||
        dst_stride > UINT64_MAX / NX_IOS27_PANEL_HEIGHT || dst_bytes < dst_stride * NX_IOS27_PANEL_HEIGHT ||
        d > UINTPTR_MAX - dst_bytes || (s & 3u) || (src_stride & 3u) ||
        src_stride < (uint64_t)NX_IOS27_UI_WIDTH * 4u || src_stride > UINT64_MAX / NX_IOS27_UI_HEIGHT ||
        src_bytes < src_stride * NX_IOS27_UI_HEIGHT || s > UINTPTR_MAX - src_bytes)
        return 0;
    const int wide = !((d | dst_stride) & 7u);
    for (uint32_t y = 0; y < NX_IOS27_PANEL_HEIGHT; ++y) {
        uint8_t *row = (uint8_t *)(d + (uint64_t)y * dst_stride);
        if (y < NX_IOS27_OUT_Y || y >= NX_IOS27_OUT_Y + NX_IOS27_OUT_HEIGHT) {nx_ios27_fill_row(row, wide); continue;}
        const uint32_t sy = nx_ios27_scale_y(y - NX_IOS27_OUT_Y);
        const uint32_t *in = (const uint32_t *)(s + (uint64_t)sy * src_stride);
        if (wide) {
            volatile uint64_t *out = (volatile uint64_t *)row;
            uint32_t x = 0;
            for (; x + 8 <= NX_IOS27_PANEL_WIDTH; x += 8) {
                const uint32_t v0 = in[nx_ios27_scale_x(x + 0)], v1 = in[nx_ios27_scale_x(x + 1)];
                const uint32_t v2 = in[nx_ios27_scale_x(x + 2)], v3 = in[nx_ios27_scale_x(x + 3)];
                const uint32_t v4 = in[nx_ios27_scale_x(x + 4)], v5 = in[nx_ios27_scale_x(x + 5)];
                const uint32_t v6 = in[nx_ios27_scale_x(x + 6)], v7 = in[nx_ios27_scale_x(x + 7)];
                out[x / 2 + 0] = nx_ios27_pack2(v0, v1); out[x / 2 + 1] = nx_ios27_pack2(v2, v3);
                out[x / 2 + 2] = nx_ios27_pack2(v4, v5); out[x / 2 + 3] = nx_ios27_pack2(v6, v7);
            }
            for (; x + 2 <= NX_IOS27_PANEL_WIDTH; x += 2)
                out[x / 2] = nx_ios27_pack2(in[nx_ios27_scale_x(x)], in[nx_ios27_scale_x(x + 1)]);
            if (x < NX_IOS27_PANEL_WIDTH) ((volatile uint32_t *)row)[x] = in[nx_ios27_scale_x(x)];
        } else {
            volatile uint32_t *out = (volatile uint32_t *)row;
            for (uint32_t x = 0; x < NX_IOS27_PANEL_WIDTH; ++x) out[x] = in[nx_ios27_scale_x(x)];
        }
    }
    return 1;
}

// RGhA half-float source equivalent: converts and downscales in one row pass so
// a 1206x2622 half surface never writes beyond the physical 1116x2480 scanout.
static inline int nx_ios27_scale_half_frame(volatile void *dst, uint64_t dst_bytes, uint64_t dst_stride,
    const void *src, uint64_t src_bytes, uint64_t src_stride, const uint8_t *table) {
    const uintptr_t d = (uintptr_t)dst, s = (uintptr_t)src;
    if (!table || !d || !s || (d & 3u) || (dst_stride & 3u) || dst_stride < (uint64_t)NX_IOS27_PANEL_WIDTH * 4u ||
        dst_stride > UINT64_MAX / NX_IOS27_PANEL_HEIGHT || dst_bytes < dst_stride * NX_IOS27_PANEL_HEIGHT ||
        d > UINTPTR_MAX - dst_bytes || src_stride < (uint64_t)NX_IOS27_UI_WIDTH * 8u ||
        src_stride > UINT64_MAX / NX_IOS27_UI_HEIGHT || src_bytes < src_stride * NX_IOS27_UI_HEIGHT ||
        s > UINTPTR_MAX - src_bytes)
        return 0;
    const int wide = !((d | dst_stride) & 7u);
    for (uint32_t y = 0; y < NX_IOS27_PANEL_HEIGHT; ++y) {
        uint8_t *row = (uint8_t *)(d + (uint64_t)y * dst_stride);
        if (y < NX_IOS27_OUT_Y || y >= NX_IOS27_OUT_Y + NX_IOS27_OUT_HEIGHT) {nx_ios27_fill_row(row, wide); continue;}
        const uint32_t sy = nx_ios27_scale_y(y - NX_IOS27_OUT_Y);
        const uint8_t *in = (const uint8_t *)(s + (uint64_t)sy * src_stride);
        if (wide) {
            volatile uint64_t *out = (volatile uint64_t *)row;
            uint32_t x = 0;
            for (; x + 8 <= NX_IOS27_PANEL_WIDTH; x += 8) {
                uint64_t p = 0; uint32_t v[8];
                for (unsigned j = 0; j < 8; ++j) {
                    __builtin_memcpy(&p, in + (uint64_t)nx_ios27_scale_x(x + j) * 8u, 8);
                    v[j] = nx_ios27_half_to_bgra(p, table);
                }
                out[x / 2 + 0] = nx_ios27_pack2(v[0], v[1]); out[x / 2 + 1] = nx_ios27_pack2(v[2], v[3]);
                out[x / 2 + 2] = nx_ios27_pack2(v[4], v[5]); out[x / 2 + 3] = nx_ios27_pack2(v[6], v[7]);
            }
            for (; x + 2 <= NX_IOS27_PANEL_WIDTH; x += 2) {
                uint64_t p0 = 0, p1 = 0; uint32_t v0, v1;
                __builtin_memcpy(&p0, in + (uint64_t)nx_ios27_scale_x(x) * 8u, 8);
                __builtin_memcpy(&p1, in + (uint64_t)nx_ios27_scale_x(x + 1) * 8u, 8);
                v0 = nx_ios27_half_to_bgra(p0, table); v1 = nx_ios27_half_to_bgra(p1, table);
                out[x / 2] = nx_ios27_pack2(v0, v1);
            }
            if (x < NX_IOS27_PANEL_WIDTH) {
                uint64_t p = 0; __builtin_memcpy(&p, in + (uint64_t)nx_ios27_scale_x(x) * 8u, 8);
                ((volatile uint32_t *)row)[x] = nx_ios27_half_to_bgra(p, table);
            }
        } else {
            volatile uint32_t *out = (volatile uint32_t *)row;
            for (uint32_t x = 0; x < NX_IOS27_PANEL_WIDTH; ++x) {
                uint64_t p = 0; __builtin_memcpy(&p, in + (uint64_t)nx_ios27_scale_x(x) * 8u, 8);
                out[x] = nx_ios27_half_to_bgra(p, table);
            }
        }
    }
    return 1;
}

#endif
