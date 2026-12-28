#ifndef NX729J_GN5_OUTPUT_H
#define NX729J_GN5_OUTPUT_H
#include "Nx729jGn5Isp.h"
#include "Nx729jGn5Photo.h"
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>

/* PixelBufferHandler block signature observed in 24A446 CMCapture.
 * Synchronous, borrowed buffer; retain it for asynchronous processing. */
typedef void (^NxGn5Output)(CVPixelBufferRef, CMTime);
int nx_gn5_deliver(const NxGn5Raw *frames, unsigned count, unsigned width, unsigned height,
                   CMTime timestamp, NxGn5Output handler);
int nx_gn5_deliver_wb(const NxGn5Raw *frames, unsigned count, unsigned width, unsigned height,
                      CMTime timestamp, NxGn5Output handler, unsigned red, unsigned blue);
/* Render retained frames off the capture worker. The first is the short
 * reference. All frames must use its mode and white balance. */
int nx_gn5_deliver_photo(const NxGn5Raw *, const NxGn5PhotoFrame *, unsigned count,
                         unsigned width, unsigned height, CMTime, NxGn5Output);

/* The transport resolves opaque leased IDs to CPU-readable, cache-synchronized
 * mappings and effective exposure metadata. It must keep them valid until release.
 * The bridge model requires serialized access, including during delivery. */
typedef int (^NxGn5Resolve)(const NxCamFrameDesc *desc, NxGn5Raw *mapping);
int nx_gn5_deliver_burst(NxCamBridge *bridge, unsigned count, NxGn5Resolve resolve,
                         NxGn5Output handler);
#endif
