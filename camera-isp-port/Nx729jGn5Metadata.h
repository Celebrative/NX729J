/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NX729J_GN5_METADATA_H
#define NX729J_GN5_METADATA_H

#include <CoreVideo/CoreVideo.h>
#include <stdint.h>
#include "Nx729jCameraIspBridge.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One description of a delivered buffer. The sensor mode supplies the raw
 * readout and crop coordinate space; output_width/height are the actual
 * IOSurface dimensions after scaling. */
typedef struct {
    uint32_t mode_width, mode_height;
    uint32_t full_width, full_height;
    uint32_t output_width, output_height;
    uint32_t fps;
    uint32_t frame_index;
    uint32_t binned;
    uint32_t lines, gain32, exposure_time_ns;
    uint32_t focus_position, focus_state;
    uint32_t ae_stable, af_stable, awb_stable;
    uint32_t af_status, focusing_method, focus_command_id;
    double zoom;
    bool still;
} NxGn5Metadata;

void nx_gn5_metadata_init(NxGn5Metadata *info, const NxCamStreamConfig *mode,
                          uint32_t output_width, uint32_t output_height,
                          double zoom, uint32_t frame_index, bool still);
void nx_gn5_attach_metadata(CVBufferRef buffer, const NxGn5Metadata *info);

#ifdef __cplusplus
}
#endif
#endif
