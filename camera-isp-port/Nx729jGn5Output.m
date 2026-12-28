#import <Foundation/Foundation.h>
#import "Nx729jGn5Output.h"
#import "Nx729jCameraIsp.h"

static NxGn5Plane plane(CVPixelBufferRef pixel, size_t i)
{
    size_t stride = CVPixelBufferGetBytesPerRowOfPlane(pixel, i);
    return (NxGn5Plane){CVPixelBufferGetBaseAddressOfPlane(pixel, i),
                        stride * CVPixelBufferGetHeightOfPlane(pixel, i), stride};
}

int nx_gn5_deliver(const NxGn5Raw *frames, unsigned count, unsigned width, unsigned height,
                   CMTime timestamp, NxGn5Output handler)
{
    return nx_gn5_deliver_wb(frames,count,width,height,timestamp,handler,0,0);
}

int nx_gn5_deliver_wb(const NxGn5Raw *frames, unsigned count, unsigned width, unsigned height,
                      CMTime timestamp, NxGn5Output handler, unsigned red, unsigned blue)
{
    if (!handler || !CMTIME_IS_NUMERIC(timestamp) || timestamp.timescale <= 0 ||
        !frames || !count || count > NX_CAM_RING_SLOTS || !width || width > 8160 ||
        !height || height > 6120 || width % 4 || height % 2) return -1;
    NSDictionary *attrs = @{(__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{}};
    CVPixelBufferRef pixel = NULL;
    CVReturn rc = CVPixelBufferCreate(NULL, width, height,
        kCVPixelFormatType_420YpCbCr8BiPlanarFullRange, (__bridge CFDictionaryRef)attrs, &pixel);
    if (rc) return rc;
    rc = CVPixelBufferLockBaseAddress(pixel, 0);
    if (!rc) {
        rc = red || blue ?
            nx_gn5_render_wb(frames,count,width,height,plane(pixel,0),plane(pixel,1),NULL,red,blue) :
            nx_gn5_render(frames,count,width,height,plane(pixel,0),plane(pixel,1),NULL);
        CVReturn unlock = CVPixelBufferUnlockBaseAddress(pixel, 0);
        if (!rc) rc = unlock;
    }
    if (!rc) {
        CVBufferSetAttachment(pixel, kCVImageBufferColorPrimariesKey,
                              kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(pixel, kCVImageBufferTransferFunctionKey,
                              kCVImageBufferTransferFunction_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(pixel, kCVImageBufferYCbCrMatrixKey,
                              kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        handler(pixel, timestamp);
    }
    CVPixelBufferRelease(pixel);
    return rc;
}

int nx_gn5_deliver_photo(const NxGn5Raw *frames, const NxGn5PhotoFrame *meta, unsigned count,
                         unsigned width, unsigned height, CMTime timestamp, NxGn5Output handler)
{
    if (!frames || !meta || !count || count>NX_CAM_RING_SLOTS || !meta->red || !meta->blue)
        return -1;
    NxGn5Raw views[NX_CAM_RING_SLOTS];
    for (unsigned i=0;i<count;++i) {
        if (!meta[i].settled || !meta[i].frame_id || meta[i].red!=meta->red ||
            meta[i].blue!=meta->blue || (i && (meta[i].frame_id==meta[i-1].frame_id ||
            (uint32_t)(meta[i].frame_id-meta[i-1].frame_id)>=0x80000000u))) return -1;
        views[i]=frames[i];
        views[i].lines=meta[i].lines;
        views[i].gain32=meta[i].gain32;
    }
    return nx_gn5_deliver_wb(views,count,width,height,timestamp,handler,meta->red,meta->blue);
}

int nx_gn5_deliver_burst(NxCamBridge *bridge, unsigned count, NxGn5Resolve resolve,
                         NxGn5Output handler)
{
    if (!bridge || !resolve || !handler || !count || count > NX_CAM_RING_SLOTS ||
        bridge->state != NX_CAM_STATE_STREAMING || bridge->config.sensor_cell ||
        bridge->config.format != NX_CAM_FMT_RAW10_PACKED ||
        bridge->config.bayer != NX_CAM_BAYER_SGRBG) return -1;
    if (bridge->ring.head - bridge->ring.tail < count) return -2;
    NxCamFrameDesc desc[NX_CAM_RING_SLOTS];
    NxGn5Raw frames[NX_CAM_RING_SLOTS] = {0};
    int rc = 0;
    unsigned held = 0;
    for (; held < count; ++held) {
        rc = nx_cam_bridge_acquire_frame(bridge, &desc[held]);
        if (rc) break;
    }
    for (unsigned i = 0; !rc && i < held; ++i) {
        const NxCamFrameDesc *d = &desc[i];
        if (d->status || d->timestamp_ns > INT64_MAX ||
            (i && d->timestamp_ns <= desc[i-1].timestamp_ns) || resolve(d, &frames[i]) ||
            frames[i].size < d->bytes || frames[i].stride != d->stride) rc = -3;
    }
    if (!rc) {
        CMTime pts = CMTimeMake((int64_t)desc[0].timestamp_ns, 1000000000);
        rc = nx_gn5_deliver(frames, count, desc[0].width, desc[0].height, pts, handler);
    }
    for (unsigned i = 0; i < held; ++i) {
        if (nx_cam_bridge_release_frame(bridge, desc[i].buffer_id, desc[i].frame_id) && !rc) rc = -4;
    }
    return rc;
}
