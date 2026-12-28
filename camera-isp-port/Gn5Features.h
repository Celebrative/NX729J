/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NX729J_GN5_FEATURES_H
#define NX729J_GN5_FEATURES_H

/* Keep the frame source, advertised outputs, diagnostics and Metal recovery
 * independent. The old GN_PATTERN_ONLY/GN_LINK_TEST names only provide
 * defaults for existing host-test variants; device builds should set these
 * explicitly. */
#if defined(GN_PATTERN_ONLY)
# if !defined(GN_SYNTHETIC_FRAME_SOURCE)
#  define GN_SYNTHETIC_FRAME_SOURCE 1
# endif
# if !defined(GN_FULL_CAPABILITIES)
#  define GN_FULL_CAPABILITIES 0
# endif
#endif

#if !defined(GN_SYNTHETIC_FRAME_SOURCE)
# if defined(GN_LINK_TEST)
#  define GN_SYNTHETIC_FRAME_SOURCE 1
# else
#  define GN_SYNTHETIC_FRAME_SOURCE 0
# endif
#endif

#if !defined(GN_FULL_CAPABILITIES)
# if defined(GN_PATTERN_ONLY)
#  define GN_FULL_CAPABILITIES 0
# else
#  define GN_FULL_CAPABILITIES 1
# endif
#endif

/* The preview graph diagnostics and the NativeMetal device recovery were
 * previously compiled only with GN_PATTERN_ONLY. Keep them available without
 * tying either one to the synthetic frame source. */
#if !defined(GN_GRAPH_DIAGNOSTICS)
# if defined(GN_HOST_TEST)
#  define GN_GRAPH_DIAGNOSTICS 0
# else
#  define GN_GRAPH_DIAGNOSTICS 1
# endif
#endif

#if !defined(GN_NATIVE_METAL_RECOVERY)
# if defined(GN_HOST_TEST)
#  define GN_NATIVE_METAL_RECOVERY 0
# else
#  define GN_NATIVE_METAL_RECOVERY 1
# endif
#endif

/* The hardware probe belongs to the simulated RAW10 descriptor path and is
 * never a substitute for real frame acquisition. */
#if !defined(GN_HARDWARE_PROBE)
# if !defined(GN_HOST_TEST) && GN_SYNTHETIC_FRAME_SOURCE && GN_FULL_CAPABILITIES && \
     defined(GN_LINK_TEST) && !defined(GN_PATTERN_ONLY)
#  define GN_HARDWARE_PROBE 1
# else
#  define GN_HARDWARE_PROBE 0
# endif
#endif

/* Ensure a metadata dictionary attached to the delivered pixel buffer reaches
 * the CMSampleBuffer used by downstream graph nodes. */
#if !defined(GN_METADATA_PROPAGATION)
# if defined(GN_HOST_TEST)
#  define GN_METADATA_PROPAGATION 0
# else
#  define GN_METADATA_PROPAGATION 1
# endif
#endif

/* CMCapture's optional focus-peaking/exposure-clipping overlay renderer drops
 * every preview sample when its CoreVideo/Metal texture path is unavailable.
 * Pass the stitcher output through unchanged so the preview still reaches the
 * image queue; this skips only the optional overlay, not camera frame data. */
#if !defined(GN_ASSISTIVE_OVERLAY_BYPASS)
# if defined(GN_HOST_TEST)
#  define GN_ASSISTIVE_OVERLAY_BYPASS 0
# else
#  define GN_ASSISTIVE_OVERLAY_BYPASS 1
# endif
#endif

/* The live BWPixelTransferNode in this preview graph rejects a sample even
 * when its input matches the requested output size and format. Forward that
 * unchanged sample to the node output when all three output properties match
 * the input pixel buffer; leave every conversion node and mismatched sample
 * on the original implementation. */
#if !defined(GN_PIXEL_TRANSFER_BYPASS)
# if defined(GN_HOST_TEST)
#  define GN_PIXEL_TRANSFER_BYPASS 0
# else
#  define GN_PIXEL_TRANSFER_BYPASS 1
# endif
#endif

#endif
