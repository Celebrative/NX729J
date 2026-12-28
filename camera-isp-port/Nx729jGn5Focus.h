/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NX729J_GN5_FOCUS_H
#define NX729J_GN5_FOCUS_H
#include "Nx729jGn5Dma.h"
#ifdef __cplusplus
extern "C" {
#endif

/* CCI0 master 1 is already clocked, configured and serialized with GN5.
 * The board holds actuator0's shared 2.904 V VAF vote until park succeeds.
 * Reset this transport only after resetting the controller on a bus error. */
typedef struct {
    NxGn5Mmio io;
    void (*delay_us)(void *, unsigned);
    unsigned report[2], fault;
} NxGn5LensCci;
int nx_gn5_lens_write(void *, uint8_t, const uint8_t *, size_t);
int nx_gn5_lens_eeprom(NxGn5LensCci *, uint8_t raw[4]);

typedef enum {
    NX_AF_OFF, NX_AF_MANUAL, NX_AF_COARSE, NX_AF_FINE, NX_AF_SETTLING,
    NX_AF_LOCKED, NX_AF_NO_DETAIL, NX_AF_ERROR
} NxGn5FocusState;

typedef struct {
    NxGn5Bus bus;
    NxGn5FocusState state;
    uint16_t infinity, macro, position, previous, best;
    unsigned first, last, index, samples, weak, continuous, low_detail;
    unsigned x, y; /* sensor-space ROI center, 0..1000 */
    uint32_t peak, floor, baseline, last_frame;
    uint64_t after, timestamp;
    unsigned settle_us;
} NxGn5Focus;

/* Supply calibrated 10-bit endpoints, in either direction. No automatic
 * interpretation of unverified EEPROM byte order or infinity/macro order. */
int nx_gn5_focus_open(NxGn5Focus *, NxGn5Bus, unsigned infinity, unsigned macro,
                      unsigned settle_us);
int nx_gn5_focus_manual(NxGn5Focus *, unsigned code);
int nx_gn5_focus_start(NxGn5Focus *, unsigned x, unsigned y, bool continuous, uint64_t now_ns);
int nx_gn5_focus_frame(NxGn5Focus *, const NxCamFrameDesc *, const void *raw10, size_t size);
/* Dispatch helper for AF-only frames. For shared preview frames call
 * focus_frame while the consumer owns the DMA lease instead. */
int nx_gn5_focus_dispatch(NxGn5Focus *, NxGn5Dma *);
int nx_gn5_focus_park(NxGn5Focus *);
#ifdef __cplusplus
}
#endif
#endif
