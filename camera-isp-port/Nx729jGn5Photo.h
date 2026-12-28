/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NX729J_GN5_PHOTO_H
#define NX729J_GN5_PHOTO_H
#include "Nx729jGn5Focus.h"
#ifdef __cplusplus
extern "C" {
#endif

/* All controls are serialized with CCI writes on the capture worker.
 * Gains use the GN5 analog code (32 = 1x) and linear WB Q10 (1024 = 1x).
 * A zero manual pair means automatic. Locks freeze the current setting. */
typedef struct {
    int ev_thirds;                     /* -9 .. +9 */
    unsigned mains_hz;                 /* 0, 50, 60 */
    unsigned x, y;                     /* metering point in sensor space 0..1000 */
    unsigned max_lines, max_gain32;    /* 0: frame margin, 16x */
    unsigned lines, gain32, red, blue;
    bool ae_lock, awb_lock;
} NxGn5Settings;

typedef struct {
    uint32_t frame_id, lines, gain32, red, blue;
    unsigned level, highlight, clipped_per_mille, neutrals;
    bool settled, exposure_limited;
} NxGn5PhotoFrame;

typedef struct {
    NxGn5Settings settings;
    NxGn5Bus bus;
    unsigned mode, fps, latency, pending, lines, gain32, red, blue;
    uint32_t last_id;
    uint64_t last_ns;
    int fault;
    bool ready, burst, limited, sampled;
    NxGn5Burst bracket;
    unsigned index;
} NxGn5Photo;

/* Call after sensor mode selection. latency is the number of frames to
 * discard after each group write; determine it on device (1..8). */
int nx_gn5_photo_open(NxGn5Photo *, NxGn5Bus, unsigned mode, unsigned fps, unsigned latency,
                      const NxGn5Settings *);
int nx_gn5_photo_settings(NxGn5Photo *, const NxGn5Settings *);
int nx_gn5_photo_frame(NxGn5Photo *, NxGn5Focus *, const NxCamFrameDesc *,
                       const void *raw10, size_t size, NxGn5PhotoFrame *);
/* Meter one frame and release it. For preview/capture use photo_frame on
 * the shared lease instead. Never render frames with settled=false. */
int nx_gn5_photo_dispatch(NxGn5Photo *, NxGn5Focus *, NxGn5Dma *, NxGn5PhotoFrame *);
/* Freeze 3A for the bracket. Advance only after retaining a settled exposure.
 * End restores the pre-burst shutter/gain, including on cancellation. */
int nx_gn5_photo_begin(NxGn5Photo *, NxGn5Intent);
int nx_gn5_photo_next(NxGn5Photo *);
int nx_gn5_photo_end(NxGn5Photo *);
#ifdef __cplusplus
}
#endif
#endif
