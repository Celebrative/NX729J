/* SPDX-License-Identifier: GPL-2.0-only */
#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#include <dlfcn.h>
#include <dispatch/dispatch.h>
#include <math.h>
#include "Nx729jGn5Metadata.h"

static NSString *metaKey(const char *symbol,NSString *fallback)
{
    CFStringRef *key=dlsym(RTLD_DEFAULT,symbol);
    return key && *key ? (__bridge NSString *)*key : fallback;
}

static NSDictionary *metaRect(double x,double y,double w,double h)
{
    return @{@"X":@(x),@"Y":@(y),@"Width":@(w),@"Height":@(h)};
}

static void metaPut(NSMutableDictionary *d,NSString *key,id value)
{
    if (key && value) d[key]=value;
}

void nx_gn5_metadata_init(NxGn5Metadata *info,const NxCamStreamConfig *mode,
                          uint32_t output_width,uint32_t output_height,
                          double zoom,uint32_t frame_index,bool still)
{
    if (!info) return;
    *info=(NxGn5Metadata){0};
    if (mode) {
        info->mode_width=mode->width;
        info->mode_height=mode->height;
        info->fps=mode->fps ? mode->fps : 30u;
    }
    info->gain32=32;
    info->exposure_time_ns=info->fps ? 1000000000u/info->fps : 33333333u;
    info->focus_position=512;
    info->ae_stable=info->af_stable=info->awb_stable=1;
    info->af_status=4;       /* H16ISP stable/not-scanning value */
    info->focusing_method=1; /* contrast-based */
    /* Physical sensor array and the binned readout are fixed GN5 facts. */
    info->full_width=8160;
    info->full_height=6120;
    info->binned=(info->mode_width && info->mode_height &&
                  info->mode_width<=4080 && info->mode_height<=3060) ? 1u : 0u;
    info->output_width=output_width;
    info->output_height=output_height;
    info->frame_index=frame_index;
    info->zoom=(zoom>1.0 && zoom<=2.0) ? zoom : 1.0;
    info->still=still;
}

static NSDictionary *metadataTemplate(const NxGn5Metadata *info)
{
    NSMutableDictionary *meta=[NSMutableDictionary dictionary];
    NSString *port=metaKey("kFigCapturePortType_BackFacingCamera",@"PortTypeBack");
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_PortType",@"PortType"),port);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_SensorID",@"SensorID"),@(0x0903));
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_ZoomFactor",@"ZoomFactor"),@(info->zoom));
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_DigitalZoomRatio",@"DigitalZoomRatio"),@(info->zoom));

    /* Raw sensor space is the binned/full mode readout. The output buffer has
     * its own pixel dimensions; FinalCropRect is the normalized crop of the
     * sensor mode that fills the output aspect ratio at the requested zoom. */
    double mw=(double)info->mode_width, mh=(double)info->mode_height;
    double base_w=mw, base_h=mh;
    double output_aspect=(double)info->output_width/(double)info->output_height;
    double mode_aspect=mw/mh;
    if (output_aspect > mode_aspect) base_h=mw/output_aspect;
    else if (output_aspect < mode_aspect) base_w=mh*output_aspect;
    double cw=base_w/info->zoom, ch=base_h/info->zoom;
    double cx=(mw-cw)/2.0, cy=(mh-ch)/2.0;
    NSDictionary *crop=metaRect(cx,cy,cw,ch);
    NSDictionary *total=metaRect(0,0,mw,mh);
    NSDictionary *readout=metaRect(0,0,mw,mh);
    NSDictionary *finalCrop=metaRect(cx/mw,cy/mh,cw/mw,ch/mh);
    NSDictionary *valid=metaRect(0,0,(double)info->output_width,(double)info->output_height);
    NSDictionary *rawValid=metaRect(0,0,mw,mh);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_SensorReadoutRect",@"SensorReadoutRect"),readout);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_ValidBufferRect",@"ValidBufferRect"),valid);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_SensorCropRect",@"SensorCropRect"),crop);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_TotalSensorCropRect",@"TotalSensorCropRect"),total);
    metaPut(meta,metaKey("kFigCaptureSampleBufferMetadata_FinalCropRect",@"FinalCropRect"),finalCrop);
    /* CMCapture's source node promotes an output-specific valid rect into the
     * generic ValidBufferRect and removes the specific keys. Supply the
     * output-specific names so the generic key is not deleted before the
     * preview stitcher reads it. */
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_SensorRawValidBufferRect",@"SensorRawValidBufferRect"),rawValid);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_SecondaryScalerValidBufferRect",@"SecondaryScalerValidBufferRect"),valid);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_SecondaryScalerSensorRawValidBufferRect",@"SecondaryScalerSensorRawValidBufferRect"),rawValid);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_IntermediateTapValidBufferRect",@"IntermediateTapValidBufferRect"),valid);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_IntermediateTapSensorRawValidBufferRect",@"IntermediateTapSensorRawValidBufferRect"),rawValid);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_ProResRawValidBufferRect",@"ProResRawValidBufferRect"),valid);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_ProResRawSensorRawValidBufferRect",@"ProResRawSensorRawValidBufferRect"),rawValid);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_ProResRawTotalSensorCropRect",@"ProResRawTotalSensorCropRect"),rawValid);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_StillImageRawValidBufferRect",@"StillImageRawValidBufferRect"),valid);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_RawSensorWidth",@"RawSensorWidth"),@(info->mode_width));
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_RawSensorHeight",@"RawSensorHeight"),@(info->mode_height));
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_CurrentFrameRate",@"CurrentFrameRate"),@(info->fps));
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_ExposureTime",@"ExposureTime"),
            @(1.0/(double)(info->fps?info->fps:30u)));
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_ScalingFactor",@"ScalingFactor"),
            @(mw/(double)info->output_width));
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_TotalScalingFromPhysicalSensor",
                         @"TotalScalingFromPhysicalSensor"),
            @((double)info->full_width/(double)info->output_width));
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_QuadraBinningFactor",@"QuadraBinningFactor"),
            @(info->binned ? 2u : 1u));
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_AEStable",@"AEStable"),@YES);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_AFStable",@"AFStable"),@YES);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_AWBStable",@"AWBStable"),@YES);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_LuxLevel",@"LuxLevel"),@100.0);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_NormalizedSNR",@"NormalizedSNR"),@30.0);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_FocalLenIn35mmFilm",@"FocalLenIn35mmFilm"),@23.0);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_CurrentFocusPosition",@"CurrentFocusPosition"),@512);
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_AGC",@"AGC"),@32.0);
    static uint8_t zeroMotion[8];
    metaPut(meta,metaKey("kFigCaptureStreamMetadata_ISPMotionData",@"ISPMotionData"),
            [NSData dataWithBytes:zeroMotion length:sizeof zeroMotion]);

    return [meta copy];
}

void nx_gn5_attach_metadata(CVBufferRef buffer,const NxGn5Metadata *info)
{
    if (!buffer || !info || !info->mode_width || !info->mode_height ||
        !info->output_width || !info->output_height) return;
    static dispatch_once_t keysOnce;
    static NSString *attachmentKey,*frameCountKey,*exposureTimeKey,*agcKey;
    static NSString *aeStableKey,*afStableKey,*awbStableKey,*focusPositionKey;
    static NSString *afStatusKey,*focusingMethodKey,*focusNowCommandIDKey;
    dispatch_once(&keysOnce,^{
        attachmentKey=metaKey("kFigCaptureSampleBufferAttachmentKey_MetadataDictionary",
                              @"MetadataDictionary");
        frameCountKey=metaKey("kFigCaptureStreamMetadata_FrameCount",@"FrameCount");
        exposureTimeKey=metaKey("kFigCaptureStreamMetadata_ExposureTime",@"ExposureTime");
        agcKey=metaKey("kFigCaptureStreamMetadata_AGC",@"AGC");
        aeStableKey=metaKey("kFigCaptureStreamMetadata_AEStable",@"AEStable");
        afStableKey=metaKey("kFigCaptureStreamMetadata_AFStable",@"AFStable");
        awbStableKey=metaKey("kFigCaptureStreamMetadata_AWBStable",@"AWBStable");
        focusPositionKey=metaKey("kFigCaptureStreamMetadata_CurrentFocusPosition",
                                 @"CurrentFocusPosition");
        afStatusKey=metaKey("kFigCaptureStreamMetadata_AFStatus",@"AFStatus");
        focusingMethodKey=metaKey("kFigCaptureStreamMetadata_FocusingMethod",@"FocusingMethod");
        focusNowCommandIDKey=metaKey("kFigCaptureStreamMetadata_FocusNowCommandID",@"FocusNowCommandID");
    });
    /* Geometry, scales, exposure time and fixed camera facts only change when
     * the stream configuration changes. Rebuilding this dictionary (and its
     * dlsym lookups) on every frame was a measurable 60 fps cost. */
    static NSDictionary *template;
    static struct {
        uint32_t mw,mh,fps,ow,oh;
        double zoom;
        bool still;
    } key;
    if (!template || key.mw!=info->mode_width || key.mh!=info->mode_height ||
        key.fps!=info->fps || key.ow!=info->output_width || key.oh!=info->output_height ||
        key.zoom!=info->zoom || key.still!=info->still) {
        NSDictionary *built=metadataTemplate(info);
        template=built;
        key=(typeof(key)){info->mode_width,info->mode_height,info->fps,
                          info->output_width,info->output_height,info->zoom,info->still};
    }
    NSMutableDictionary *meta=[template mutableCopy];
    metaPut(meta,frameCountKey,@(info->frame_index));
    if (info->exposure_time_ns)
        metaPut(meta,exposureTimeKey,@((double)info->exposure_time_ns/1.0e9));
    if (info->gain32) metaPut(meta,agcKey,@((double)info->gain32));
    metaPut(meta,aeStableKey,@(info->ae_stable!=0));
    metaPut(meta,afStableKey,@(info->af_stable!=0));
    metaPut(meta,awbStableKey,@(info->awb_stable!=0));
    metaPut(meta,focusPositionKey,@(info->focus_position));
    metaPut(meta,afStatusKey,@(info->af_status));
    metaPut(meta,focusingMethodKey,@(info->focusing_method));
    if (info->focus_command_id)
        metaPut(meta,focusNowCommandIDKey,@(info->focus_command_id));
    CVBufferSetAttachment(buffer,(__bridge CFStringRef)attachmentKey,
                          (__bridge CFDictionaryRef)meta,kCVAttachmentMode_ShouldPropagate);
}
