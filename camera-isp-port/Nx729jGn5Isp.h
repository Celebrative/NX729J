#ifndef NX729J_GN5_ISP_H
#define NX729J_GN5_ISP_H
#include "Nx729jCameraIspBridge.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const uint8_t *raw;
    size_t size, stride;
    uint32_t lines, gain32; /* actual shutter and analog code, common sensor mode */
} NxGn5Raw;

typedef struct {
    uint8_t *data;
    size_t size, stride;
} NxGn5Plane;

typedef struct {
    int dx, dy; /* even-pixel translation relative to frame zero */
} NxGn5Shift;

/* Reference processing for VC0 packed MIPI RAW10, GRBG including on-chip
 * remosaic. Short reference first. Caller owns distinct buffers through return.
 * Output: full-range BT.709 matrix NV12, separate padded plane strides. */
int nx_gn5_render(const NxGn5Raw *frames, unsigned count, unsigned width, unsigned height,
                  NxGn5Plane luma, NxGn5Plane chroma, NxGn5Shift *shifts);
/* Q10 gains from the reference frame, held constant across a burst. */
int nx_gn5_render_wb(const NxGn5Raw *frames, unsigned count, unsigned width, unsigned height,
                     NxGn5Plane luma, NxGn5Plane chroma, NxGn5Shift *shifts,
                     unsigned red, unsigned blue);
#ifdef __cplusplus
}
#endif
#endif
