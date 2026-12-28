// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J iOS 27 board-only display scaling helpers.
// Physical GOP/DPU/DSI stays 1116x2480. When nx-ios27-scale=1 is set, the
// 1206x2622 logical UI is uniformly downscaled (62/67) into an 1116x2426
// active rectangle with 27 opaque-black rows above and below.
//
// Drop-in replacement for drivers/GopFramebuffer/NxIos27DisplayScale.h. The
// public names, geometry and pixel values are unchanged. The row loops assemble
// eight output pixels in registers and issue four 64-bit stores into the
// kIOMapInhibitCache GOP scanout (one 64-bit store per pair on the tail), with
// a 32-bit fallback for a 4-byte-only aligned destination. This matches the
// device-storage pattern in NativeLegacyRequest.h native_legacy_copy_pixels.
#pragma once
#include <stdint.h>

namespace nx_ios27 {
enum : uint32_t {
    kUiWidth = 1206u,
    kUiHeight = 2622u,
    kUiScale = 3u,
    kPanelWidth = 1116u,
    kPanelHeight = 2480u,
    kScaleNum = 62u,
    kScaleDen = 67u,
    kOutX = 0u,
    kOutY = 27u,
    kOutWidth = 1116u,
    kOutHeight = 2426u,
    kBlack = 0xff000000u
};

static inline bool displayConfigOk(uint32_t panelW, uint32_t panelH, uint32_t depth,
    uint32_t rotate, uint32_t rowBytes, uint32_t uiW, uint32_t uiH, uint32_t scale) {
    return panelW == kPanelWidth && panelH == kPanelHeight && depth == 32u && !rotate &&
        rowBytes >= kPanelWidth * 4u && rowBytes <= 65535u &&
        uiW == kUiWidth && uiH == kUiHeight && scale == kUiScale;
}

static inline uint32_t scaleX(uint32_t dx) {
    uint32_t sx = (uint32_t)(((uint64_t)(2u * dx + 1u) * kScaleDen) / (2u * kScaleNum));
    return sx >= kUiWidth ? kUiWidth - 1u : sx;
}

static inline uint32_t scaleY(uint32_t dy) {
    uint32_t sy = (uint32_t)(((uint64_t)(2u * dy + 1u) * kScaleDen) / (2u * kScaleNum));
    return sy >= kUiHeight ? kUiHeight - 1u : sy;
}

// Map one physical panel pixel to the logical source pixel. Returns 0 for the
// top/bottom letterbox rows (or out-of-panel coordinates), 1 for active pixels.
static inline int srcForDst(uint32_t dstX, uint32_t dstY, uint32_t *srcX, uint32_t *srcY) {
    if (dstX >= kPanelWidth || dstY >= kPanelHeight) return 0;
    if (dstY < kOutY || dstY >= kOutY + kOutHeight) return 0;
    const uint32_t dx = dstX - kOutX, dy = dstY - kOutY;
    if (srcX) *srcX = scaleX(dx);
    if (srcY) *srcY = scaleY(dy);
    return 1;
}

// Convert one RGhA half-float pixel to the scanout BGRA word (alpha opaque),
// matching the existing iPadOS convertHalfRows/halfTable semantics.
static inline uint32_t halfToBgra(uint64_t pixel, const uint8_t *table) {
    const uint32_t r = uint32_t(pixel) & 0xffffu;
    const uint32_t g = uint32_t(pixel >> 16) & 0xffffu;
    const uint32_t b = uint32_t(pixel >> 32) & 0xffffu;
    const uint32_t rv = (r & 0x8000u) ? 0u : table[r];
    const uint32_t gv = (g & 0x8000u) ? 0u : table[g];
    const uint32_t bv = (b & 0x8000u) ? 0u : table[b];
    return 0xff000000u | (rv << 16) | (gv << 8) | bv;
}

static inline uint64_t pack2(uint32_t lo, uint32_t hi) {
    return (uint64_t)lo | ((uint64_t)hi << 32);
}

static inline void fillRow(uint8_t *row, bool wide) {
    if (wide) {
        volatile uint64_t *out = (volatile uint64_t *)row;
        const uint64_t value = pack2(kBlack, kBlack);
        uint32_t x = 0;
        for (; x + 8 <= kPanelWidth; x += 8) {
            out[x / 2] = value; out[x / 2 + 1] = value;
            out[x / 2 + 2] = value; out[x / 2 + 3] = value;
        }
        for (; x + 2 <= kPanelWidth; x += 2) out[x / 2] = value;
        if (x < kPanelWidth) ((volatile uint32_t *)row)[x] = kBlack;
    } else {
        volatile uint32_t *out = (volatile uint32_t *)row;
        for (uint32_t x = 0; x < kPanelWidth; ++x) out[x] = kBlack;
    }
}

// CPU BGRA frame scalar: 1206x2622 logical source -> 1116x2480 physical scanout,
// 62/67 nearest centre sample, with opaque-black 27-row top and bottom bars.
// Returns 1 on a validated write, 0 without touching memory on bad geometry.
static inline int scaleFrame(volatile void *dst, uint64_t dstBytes, uint64_t dstStride,
    const void *src, uint64_t srcBytes, uint64_t srcStride) {
    const uintptr_t d = (uintptr_t)dst, s = (uintptr_t)src;
    if (!d || !s || (d & 3u) || (dstStride & 3u) ||
        dstStride < (uint64_t)kPanelWidth * 4u ||
        dstStride > UINT64_MAX / kPanelHeight || dstBytes < dstStride * kPanelHeight ||
        d > UINTPTR_MAX - dstBytes || (s & 3u) || (srcStride & 3u) ||
        srcStride < (uint64_t)kUiWidth * 4u ||
        srcStride > UINT64_MAX / kUiHeight || srcBytes < srcStride * kUiHeight ||
        s > UINTPTR_MAX - srcBytes)
        return 0;
    const bool wide = !((d | dstStride) & 7u);
    for (uint32_t y = 0; y < kPanelHeight; ++y) {
        uint8_t *row = (uint8_t *)(d + (uint64_t)y * dstStride);
        if (y < kOutY || y >= kOutY + kOutHeight) {fillRow(row, wide); continue;}
        const uint32_t sy = scaleY(y - kOutY);
        const uint32_t *in = (const uint32_t *)(s + (uint64_t)sy * srcStride);
        if (wide) {
            volatile uint64_t *out = (volatile uint64_t *)row;
            uint32_t x = 0;
            for (; x + 8 <= kPanelWidth; x += 8) {
                const uint32_t v0 = in[scaleX(x + 0)], v1 = in[scaleX(x + 1)];
                const uint32_t v2 = in[scaleX(x + 2)], v3 = in[scaleX(x + 3)];
                const uint32_t v4 = in[scaleX(x + 4)], v5 = in[scaleX(x + 5)];
                const uint32_t v6 = in[scaleX(x + 6)], v7 = in[scaleX(x + 7)];
                out[x / 2 + 0] = pack2(v0, v1); out[x / 2 + 1] = pack2(v2, v3);
                out[x / 2 + 2] = pack2(v4, v5); out[x / 2 + 3] = pack2(v6, v7);
            }
            for (; x + 2 <= kPanelWidth; x += 2)
                out[x / 2] = pack2(in[scaleX(x)], in[scaleX(x + 1)]);
            if (x < kPanelWidth) ((volatile uint32_t *)row)[x] = in[scaleX(x)];
        } else {
            volatile uint32_t *out = (volatile uint32_t *)row;
            for (uint32_t x = 0; x < kPanelWidth; ++x) out[x] = in[scaleX(x)];
        }
    }
    return 1;
}

// Half-float (RGhA) equivalent: converts and downscales in one row pass so a
// 1206x2622 half surface never writes beyond the physical 1116x2480 scanout.
static inline int scaleHalfFrame(volatile void *dst, uint64_t dstBytes, uint64_t dstStride,
    const void *src, uint64_t srcBytes, uint64_t srcStride, const uint8_t *table) {
    const uintptr_t d = (uintptr_t)dst, s = (uintptr_t)src;
    if (!table || !d || !s || (d & 3u) || (dstStride & 3u) ||
        dstStride < (uint64_t)kPanelWidth * 4u ||
        dstStride > UINT64_MAX / kPanelHeight || dstBytes < dstStride * kPanelHeight ||
        d > UINTPTR_MAX - dstBytes ||
        srcStride < (uint64_t)kUiWidth * 8u ||
        srcStride > UINT64_MAX / kUiHeight || srcBytes < srcStride * kUiHeight ||
        s > UINTPTR_MAX - srcBytes)
        return 0;
    const bool wide = !((d | dstStride) & 7u);
    for (uint32_t y = 0; y < kPanelHeight; ++y) {
        uint8_t *row = (uint8_t *)(d + (uint64_t)y * dstStride);
        if (y < kOutY || y >= kOutY + kOutHeight) {fillRow(row, wide); continue;}
        const uint32_t sy = scaleY(y - kOutY);
        const uint8_t *in = (const uint8_t *)(s + (uint64_t)sy * srcStride);
        if (wide) {
            volatile uint64_t *out = (volatile uint64_t *)row;
            uint32_t x = 0;
            for (; x + 8 <= kPanelWidth; x += 8) {
                uint64_t p = 0; uint32_t v[8];
                for (unsigned j = 0; j < 8; ++j) {
                    __builtin_memcpy(&p, in + (uint64_t)scaleX(x + j) * 8u, 8);
                    v[j] = halfToBgra(p, table);
                }
                out[x / 2 + 0] = pack2(v[0], v[1]); out[x / 2 + 1] = pack2(v[2], v[3]);
                out[x / 2 + 2] = pack2(v[4], v[5]); out[x / 2 + 3] = pack2(v[6], v[7]);
            }
            for (; x + 2 <= kPanelWidth; x += 2) {
                uint64_t p0 = 0, p1 = 0;
                __builtin_memcpy(&p0, in + (uint64_t)scaleX(x) * 8u, 8);
                __builtin_memcpy(&p1, in + (uint64_t)scaleX(x + 1) * 8u, 8);
                out[x / 2] = pack2(halfToBgra(p0, table), halfToBgra(p1, table));
            }
            if (x < kPanelWidth) {
                uint64_t p = 0; __builtin_memcpy(&p, in + (uint64_t)scaleX(x) * 8u, 8);
                ((volatile uint32_t *)row)[x] = halfToBgra(p, table);
            }
        } else {
            volatile uint32_t *out = (volatile uint32_t *)row;
            for (uint32_t x = 0; x < kPanelWidth; ++x) {
                uint64_t p = 0; __builtin_memcpy(&p, in + (uint64_t)scaleX(x) * 8u, 8);
                out[x] = halfToBgra(p, table);
            }
        }
    }
    return 1;
}
} // namespace nx_ios27
