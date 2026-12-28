/* SPDX-License-Identifier: GPL-2.0-only */
#import <Foundation/Foundation.h>
#import "Gn5Provider.h"
#import "Gn5Features.h"
#include "Nx729jGn5Metadata.h"
#include <dlfcn.h>
#include <math.h>
#include <string.h>

static OSStatus (*createObject)(CFAllocatorRef,const GNTable *,const void *,CFTypeRef *);
static void **(*storage)(CFTypeRef);
static const void *(*deviceID)(void), *(*streamID)(void);
static NSString *symbol(const char *name)
{
    CFStringRef *key=dlsym(RTLD_DEFAULT,name);
    return key ? (__bridge NSString *)*key : nil;
}
#define KEY(n) symbol("kFigCapture" #n)
#define STREAM(n) KEY(StreamProperty_##n)
#define DEVICE(n) KEY(DeviceProperty_##n)
#define FORMAT(n) symbol("kFigSupportedFormat_" #n)
#define PRIMARY KEY(StreamVideoOutputID_PrimaryScaler)
#define SECONDARY KEY(StreamVideoOutputID_SecondaryScaler)
#define METADATA KEY(StreamVideoOutputID_Metadata)
#define STILL KEY(StreamVideoOutputID_StillImage)
#define CONFIG(n) KEY(StreamVideoOutputConfigurationKey_##n)
#define CAP(n) KEY(StreamVideoOutputKey_##n)
#define STILLCAP(n) KEY(StreamStillImageOutputKey_##n)
enum { unsupported=-12782, invalid=-12787 };
static char queueKey;
static void put(NSMutableDictionary *d,NSString *key,id value)
{
    if (key && value) d[key]=value;
}
static NSString *propName(const char *name,const char *fallback)
{
    NSString *s=symbol(name);
    return s ?: [NSString stringWithUTF8String:fallback];
}
#if GN_GRAPH_DIAGNOSTICS && !defined(GN_HOST_TEST)
extern void gn_graph_trace(unsigned,unsigned);
static void stillDiag(unsigned point,unsigned value)
{
    gn_graph_trace(point,value&0xffffffu);
}
static void dumpStillOptions(NSDictionary *opts,unsigned seq)
{
    if (![opts isKindOfClass:NSDictionary.class]) return;
    unsigned total=(unsigned)MIN(opts.count,(NSUInteger)63);
    stillDiag(72,(seq&0xffu)|(total<<8));
    NSArray *keys=[[opts allKeys] sortedArrayUsingSelector:@selector(compare:)];
    unsigned limit=(unsigned)MIN(keys.count,(NSUInteger)6);
    for (unsigned i=0;i<limit;++i) {
        id key=keys[i], val=opts[key];
        if (![key isKindOfClass:NSString.class]) continue;
        unsigned kind=0, low=0;
        if ([val isKindOfClass:NSNumber.class]) { kind=0; low=[val unsignedIntValue]&0x3fffffu; }
        else if ([val isKindOfClass:NSDictionary.class]) { kind=1; low=(unsigned)MIN([val count],(NSUInteger)4095); }
        else if ([val isKindOfClass:NSArray.class]) { kind=2; low=(unsigned)MIN([val count],(NSUInteger)4095); }
        else if ([val isKindOfClass:NSString.class]) { kind=3; low=(unsigned)MIN([val length],(NSUInteger)4095); }
        else { kind=4; low=0; }
        stillDiag(72,0x100000u|((i&0xffu)<<12)|((kind&0xfu)<<8)|(seq&0xffu));
        const char *text=[key UTF8String];
        size_t len=text?strlen(text):0;
        if (len>18) len=18;
        for (size_t off=0;off<len;off+=3) {
            unsigned chunk=0;
            for (unsigned j=0;j<3 && off+j<len;++j)
                chunk|=(unsigned)(unsigned char)text[off+j]<<(8*j);
            stillDiag(61,chunk);
        }
        stillDiag(94,((kind&0x3u)<<22)|low);
    }
}
#else
static void stillDiag(unsigned point,unsigned value)
{
    (void)point; (void)value;
}
static void dumpStillOptions(NSDictionary *opts,unsigned seq)
{
    (void)opts; (void)seq;
}
#endif
#if GN_GRAPH_DIAGNOSTICS && !defined(GN_HOST_TEST)
static void traceOutputKeys(unsigned point,NSDictionary *d)
{
    NSString *known[]={PRIMARY,SECONDARY,STILL,METADATA,
        symbol("kFigCaptureStreamVideoOutputID_Raw"),
        symbol("kFigCaptureStreamVideoOutputID_StillImageRaw"),
        symbol("kFigCaptureStreamVideoOutputID_SashimiRaw"),
        symbol("kFigCaptureStreamVideoOutputID_SushiRaw"),
        symbol("kFigCaptureStreamVideoOutputID_FocusPixelData"),
        symbol("kFigCaptureStreamVideoOutputID_IntermediateTap"),
        symbol("kFigCaptureStreamVideoOutputID_HueMap")};
    unsigned mask=0,unknown=0;
    for (id key in d) {
        unsigned bit=0;
        for (unsigned i=0;i<sizeof(known)/sizeof(*known);++i)
            if (known[i] && [key isEqual:known[i]]) { bit=1u<<i; break; }
        if (bit) mask|=bit;
        else ++unknown;
    }
    unsigned count=[d isKindOfClass:NSDictionary.class] ? (unsigned)MIN(d.count,(NSUInteger)255) : 0;
    gn_graph_trace(point,(count<<16)|((unknown?1u:0u)<<15)|mask);
}
#endif
static uint32_t fourcc(const char s[4])
{
    return ((uint32_t)(unsigned char)s[0]<<24)|((uint32_t)(unsigned char)s[1]<<16)|
           ((uint32_t)(unsigned char)s[2]<<8)|(uint32_t)(unsigned char)s[3];
}
#if GN_FULL_CAPABILITIES
static NSArray *rawFormats(void)
{
    static NSArray *list;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        list=@[ @(fourcc("bgg4")),@(fourcc("rgg4")),@(fourcc("grb4")),@(fourcc("gbr4")),
                @(fourcc("bp10")),@(fourcc("bp12")),@(fourcc("bp14")),@(fourcc("rggb")),
                @(fourcc("L016")),@(fourcc("hdep")),@(fourcc("fdep")),@(fourcc("hdis")),
                @(fourcc("fdis")),@(0x62786338),@(fourcc("bxc8")) ];
    });
    return list;
}
#endif
static NSMutableDictionary *baseOutput(unsigned w,unsigned h,NSArray *formats,BOOL scaler)
{
    NSMutableDictionary *d=[NSMutableDictionary dictionary];
    put(d,CAP(NativeWidth),@(w));
    put(d,CAP(NativeHeight),@(h));
    put(d,CAP(SupportedPixelFormats),formats);
    put(d,CAP(DefaultCropRect),@{@"X":@0,@"Y":@0,@"Width":@(w),@"Height":@(h)});
    put(d,CAP(NativeWidthPostGeometricDistortionCorrection),@(w));
    put(d,CAP(NativeHeightPostGeometricDistortionCorrection),@(h));
    put(d,CAP(FaceTrackingSupported),@NO);
    put(d,CAP(VisionDataConfigurationSupported),@NO);
    put(d,CAP(StreamingForegroundSegmentationSupported),@NO);
    put(d,@"StyleEngineSupported",@NO);
    put(d,@"GeometricDistortionCorrectionSupported",@NO);
    put(d,@"StabilizationSupported",@NO);
    if (scaler) {
        put(d,CAP(MaxDownscaleFactor),@16);
        put(d,CAP(MinScaleFactor),@(1.0/16));
        put(d,CAP(MaxScaleFactor),@1);
    }
    return d;
}
#if GN_FULL_CAPABILITIES
static NSDictionary *supportedMetadata(unsigned w,unsigned h)
{
    NSMutableDictionary *d=[NSMutableDictionary dictionary];
    NSArray *names=@[@"HumanFullBodiesMask",@"HumanSkinsMask",@"HumanHairMask",@"SkyMask",
        @"FocusSegmentationMask",@"LightSourceMask",@"KeypointDescriptorData",@"WeightSegmentMap",
        @"PreLTMThumbnail",@"PostColorProcessingThumbnail",@"DetectedObjectsInfo",@"LuxLevelEstimate"];
    for (NSString *name in names) put(d,name,@{});
    put(d,@"LTMThumbnail",@{@"PostLTMThumbnailSupported":@NO,
                            @"MaxOutputDimensions":@{@"width":@(w),@"height":@(h)}});
    return [d copy];
}
static NSDictionary *metadataConfigurations(void)
{
    NSMutableDictionary *meta=[NSMutableDictionary dictionary];
    NSArray *names=@[@"HumanFullBodiesMask",@"HumanSkinsMask",@"HumanHairMask",@"SkyMask",
        @"FocusSegmentationMask",@"LightSourceMask",@"KeypointDescriptorData",@"WeightSegmentMap",
        @"LTMThumbnail",@"PreLTMThumbnail",@"PostColorProcessingThumbnail",@"DetectedObjectsInfo",
        @"LuxLevelEstimate"];
    for (NSString *name in names) {
        NSMutableDictionary *c=[NSMutableDictionary dictionary];
        put(c,CONFIG(Width),@640);
        put(c,CONFIG(Height),@480);
        put(c,CONFIG(PixelFormat),@(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange));
        put(c,CONFIG(BufferPoolBytesPerRowAlignmentRequirement),@64);
        put(c,CONFIG(BufferPoolPlaneAlignmentRequirement),@64);
        put(c,CONFIG(RetainedBufferCount),@2);
        put(c,CONFIG(BufferPoolCountForCaptureStream),@1);
        if ([name isEqual:@"KeypointDescriptorData"]) put(c,CONFIG(DataBufferSize),@(16*1024));
        if ([name isEqual:@"LTMThumbnail"]) {
            put(c,symbol("kFigCaptureStreamLTMThumbnailConfigurationKey_PreLTMThumbnailEnabled") ?: @"PreLTMThumbnailEnabled",@NO);
            put(c,symbol("kFigCaptureStreamLTMThumbnailConfigurationKey_PostLTMThumbnailEnabled") ?: @"PostLTMThumbnailEnabled",@NO);
        }
        meta[[name stringByAppendingString:@"Configuration"]]=[c copy];
    }
    return [meta copy];
}
#endif
// High-resolution still sizes advertised by the 12MP format.
// Synthetic frames can render any requested size. For physical capture the
// provider switches the underlying GN5 stream to its 8160x6120 full readout
// whenever the requested still exceeds the active binned mode; the client
// format and preview output dimensions remain unchanged.
static bool highResStillSize(unsigned w,unsigned h)
{
    return (w==4032 && h==3024) || (w==5712 && h==4284) ||
           (w==8064 && h==6048) || (w==8160 && h==6120);
}
// The client-side FigCaptureSourceFormat reads HighResStillImageDimensions
// from the stream format dictionary returned by SupportedFormatsArray (not
// only from AVCaptureSession.plist). AVFCapture uses this array to build
// supportedMaxPhotoDimensionsPrivate; without it CameraUI rejects 8064x6048
// and stills fall back to the 4080x3060 default. Match the synthetic D93
// profile's advertised high-resolution still sizes.
static NSArray *highResStillImageDimensions(void)
{
    return @[
        @{@"Width":@4032,@"Height":@3024,
          @"DeferredPhotoProxyWidth":@4032,@"DeferredPhotoProxyHeight":@3024},
        @{@"Width":@5712,@"Height":@4284,@"Flavor":@1,
          @"DeferredPhotoProxyWidth":@4032,@"DeferredPhotoProxyHeight":@3024},
        @{@"Width":@8064,@"Height":@6048,@"Flavor":@2,
          @"MaxUpscalingWidth":@4080,@"MaxUpscalingHeight":@3060,
          @"DeferredPhotoProxyWidth":@4032,@"DeferredPhotoProxyHeight":@3024}
    ];
}

static NSDictionary *sensorRawRequirements(NxCamStreamConfig mode)
{
    NSMutableDictionary *d=[NSMutableDictionary dictionary];
    put(d,(__bridge NSString *)kCVPixelBufferPoolMinimumBufferCountKey,@3);
    put(d,(__bridge NSString *)kCVPixelBufferWidthKey,@(mode.width));
    put(d,(__bridge NSString *)kCVPixelBufferHeightKey,@(mode.height));
    put(d,(__bridge NSString *)kCVPixelBufferBytesPerRowAlignmentKey,@64);
    put(d,(__bridge NSString *)kCVPixelBufferPlaneAlignmentKey,@64);
    put(d,(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey,@(fourcc("bxc8")));
    return [d copy];
}
static NSDictionary *rectInfo(unsigned w,unsigned h)
{
    return @{@"X":@0,@"Y":@0,@"Width":@(w),@"Height":@(h)};
}

// BWVideoFormat -pixelBufferAttachmentsForColorSpaceProperties:1 (sRGB 420f).
static NSDictionary *colorInfo(void)
{
    static NSDictionary *info;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        NSMutableDictionary *d=[NSMutableDictionary dictionary];
        put(d,(__bridge NSString *)kCVImageBufferColorPrimariesKey,
            (__bridge NSString *)kCVImageBufferColorPrimaries_ITU_R_709_2);
        put(d,(__bridge NSString *)kCVImageBufferTransferFunctionKey,
            (__bridge NSString *)kCVImageBufferTransferFunction_ITU_R_709_2);
        put(d,(__bridge NSString *)kCVImageBufferYCbCrMatrixKey,
            (__bridge NSString *)kCVImageBufferYCbCrMatrix_ITU_R_601_4);
        info=[d copy];
    });
    return info;
}
static NSDictionary *stillColorInfo(void)
{
    static NSDictionary *info;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        NSMutableDictionary *d=[NSMutableDictionary dictionary];
        put(d,(__bridge NSString *)kCVImageBufferColorPrimariesKey,
            (__bridge NSString *)kCVImageBufferColorPrimaries_ITU_R_709_2);
        put(d,(__bridge NSString *)kCVImageBufferTransferFunctionKey,
            (__bridge NSString *)kCVImageBufferTransferFunction_ITU_R_709_2);
        put(d,(__bridge NSString *)kCVImageBufferYCbCrMatrixKey,
            (__bridge NSString *)kCVImageBufferYCbCrMatrix_ITU_R_709_2);
        info=[d copy];
    });
    return info;
}
static NSDictionary *outputColorInfo(void)
{
    static NSDictionary *info;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        NSMutableDictionary *d=[NSMutableDictionary dictionary];
        for (NSString *key in @[PRIMARY,SECONDARY]) put(d,key,colorInfo());
        put(d,STILL,stillColorInfo());
        info=[d copy];
    });
    return info;
}
static NSDictionary *moduleInfo(void)
{
    NSMutableDictionary *d=[NSMutableDictionary dictionary];
    // D93 CameraSetup.plist identifies the wide sensor as 0x0903; the real
    // GN5 ID 0x08e5 stays in the hardware probe. CMCapture rejects all image
    // formats when ModuleInfo.sensorID has no matching D93 calibration.
    put(d,KEY(PropertyValue_SensorID) ?: @"sensorID",@(0x0903));
    put(d,KEY(PropertyValue_ModuleLensID) ?: @"ModuleLensID",@0);
    put(d,KEY(PropertyValue_ModuleActuatorID) ?: @"ModuleActuatorID",@0);
    put(d,KEY(PropertyValue_ModuleIntegratorID) ?: @"ModuleIntegratorID",@0);
    put(d,KEY(PropertyValue_ModuleFocusID) ?: @"ModuleFocusID",@0);
    return [d copy];
}
static NSDictionary *sensorDimensions(void)
{
    NSMutableDictionary *d=[NSMutableDictionary dictionary];
    put(d,KEY(PropertyValue_width) ?: @"width",@8160);
    put(d,KEY(PropertyValue_height) ?: @"height",@6120);
    return [d copy];
}
static NSDictionary *whiteBalanceGain(void)
{
    NSMutableDictionary *d=[NSMutableDictionary dictionary];
    put(d,symbol("kFigCaptureStreamWhiteBalanceGainKey_Red") ?: @"RedGain",@1.0);
    put(d,symbol("kFigCaptureStreamWhiteBalanceGainKey_Green") ?: @"GreenGain",@1.0);
    put(d,symbol("kFigCaptureStreamWhiteBalanceGainKey_Blue") ?: @"BlueGain",@1.0);
    return [d copy];
}
static NSDictionary *defaultConfigurations(GNSize preview,GNSize still,NxCamStreamConfig mode)
{
    NSMutableDictionary *cfg=[NSMutableDictionary dictionary];
    NSMutableDictionary *p=[NSMutableDictionary dictionary];
    put(p,CONFIG(Width),@(preview.width));
    put(p,CONFIG(Height),@(preview.height));
    put(p,CONFIG(PixelFormat),@(preview.format));
    put(p,CONFIG(BufferPoolBytesPerRowAlignmentRequirement),@64);
    put(p,CONFIG(BufferPoolPlaneAlignmentRequirement),@64);
    put(p,CONFIG(RetainedBufferCount),@6);
    put(p,CONFIG(BufferPoolCountForCaptureStream),@1);
    cfg[PRIMARY]=[p copy];
    NSMutableDictionary *s=[NSMutableDictionary dictionary];
    put(s,CONFIG(Width),@(still.width));
    put(s,CONFIG(Height),@(still.height));
    put(s,CONFIG(PixelFormat),@(still.format));
    put(s,CONFIG(BufferPoolBytesPerRowAlignmentRequirement),@64);
    put(s,CONFIG(BufferPoolPlaneAlignmentRequirement),@64);
    put(s,CONFIG(RetainedBufferCount),@2);
    put(s,CONFIG(BufferPoolCountForCaptureStream),@1);
    cfg[STILL]=[s copy];
#if GN_FULL_CAPABILITIES
    cfg[@"Metadata"]=metadataConfigurations();
#endif
    (void)mode;
    return [cfg copy];
}

// H16ISPPostNotification's block at 24eabe498 posts asynchronously, with
// the notification name before the retained Fig object, and zero options.
static void notifyStream(CFTypeRef stream,NSString *name)
{
    static dispatch_queue_t events;
    static CFTypeRef (*center)(void);
    static void (*post)(CFTypeRef,CFStringRef,CFTypeRef,CFDictionaryRef,uint32_t);
    static dispatch_once_t once;
    dispatch_once(&once,^{
        events=dispatch_queue_create("org.unixnu.nx729j.gn5.events",DISPATCH_QUEUE_SERIAL);
        center=dlsym(RTLD_DEFAULT,"FigCaptureDeviceGetNotificationCenter");
        post=dlsym(RTLD_DEFAULT,"CMNotificationCenterPostNotification");
    });
    if (!stream || !name || !center || !post) {
        gn_trace(NULL,GN_GRAPH_ERROR,-1);
        return;
    }
    CFRetain(stream);
    dispatch_async(events,^{
        CFTypeRef target=center();
        if (target) {
            post(target,(__bridge CFStringRef)name,stream,NULL,0);
#if GN_GRAPH_DIAGNOSTICS
            extern void gn_graph_trace(unsigned,unsigned);
            gn_graph_trace([name isEqual:KEY(StreamNotification_StreamStarted)] ? 1 : 2,1);
#endif
        } else gn_trace(NULL,GN_GRAPH_ERROR,-2);
        CFRelease(stream);
    });
}

// BWFigCaptureDevice and BWFigCaptureStream on 24A446 require this query
// to succeed before stream enumeration and control respectively.
static NSDictionary *properties(BOOL device)
{
    static NSDictionary *deviceInfo, *streamInfo;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        NSString *type=KEY(PropertyTypeKey), *access=KEY(PropertyReadWriteStatusKey);
        NSString *ro=KEY(PropertyReadWriteStatus_ReadOnly), *rw=KEY(PropertyReadWriteStatus_ReadWrite);
        NSString *wo=KEY(PropertyReadWriteStatus_WriteOnly);
        if (!type || !access || !ro || !rw || !wo) return;
        NSMutableDictionary *d=[NSMutableDictionary dictionary];
        void (^add)(NSString *,NSString *,NSString *)=^(NSString *name,NSString *kind,NSString *mode) {
            if (name && kind) d[name]=@{type:kind,access:mode};
        };
        NSString *collection=KEY(PropertyType_Collection), *number=KEY(PropertyType_Number);
        NSString *boolean=KEY(PropertyType_Boolean), *string=KEY(PropertyType_String);
        add(DEVICE(StreamArray),collection,ro);
        add(DEVICE(Hidden),boolean,ro);
        add(DEVICE(Clock),KEY(PropertyType_Clock),ro);
        add(DEVICE(SupportedSynchronizedStreamsGroups),collection,ro);
        add(DEVICE(SupportedISPProcessingSessionTypes),collection,ro);
        add(DEVICE(ClientIsActive),boolean,wo);
        deviceInfo=[d copy];
        [d removeAllObjects];
        add(STREAM(PortType),string,ro);
        add(STREAM(UniqueID),string,ro);
        if (KEY(PropertyValue_SensorID)) add(STREAM(ModuleInfo),collection,ro);
        add(STREAM(LocalizedName),string,ro);
        add(STREAM(NonLocalizedName),string,ro);
        add(STREAM(ModelID),string,ro);
        add(STREAM(Manufacturer),string,ro);
        add(STREAM(Clock),KEY(PropertyType_Clock),ro);
        add(STREAM(MultipleOutputSupportEnabled),boolean,rw);
        add(STREAM(CompressedStillImageCaptureSupported),boolean,ro);
        add(STREAM(SupportedFormatsArray),collection,ro);
        add(STREAM(FormatDescription),KEY(PropertyType_FormatDescription),ro);
        add(STREAM(FormatIndex),number,rw);
        add(STREAM(ZoomFactor),number,rw);
        add(STREAM(MaxZoomFactor),number,ro);
        add(STREAM(MinimumFrameRate),number,rw);
        add(STREAM(MaximumFrameRate),number,rw);
        add(STREAM(MaximumAllowedFrameRate),number,ro);
        add(STREAM(VideoOutputHandlers),collection,rw);
        add(STREAM(VideoOutputConfigurations),collection,rw);
        add(STREAM(VideoOutputsEnabled),collection,rw);
        add(STREAM(StillImageCaptureNow),collection,wo);
        add(STREAM(PixelSize),number,ro);
        add(STREAM(SensorDimensions),collection,ro);
        add(STREAM(VideoOutputsColorInfo),collection,ro);
        add(STREAM(SupportedColorSpaces),collection,ro);
        add(STREAM(AEMaxGain),number,rw);
        add(propName("kFigCaptureStreamProperty_AEMinGain","AEMinGain"),number,rw);
        add(STREAM(FocalLength),number,ro);
        add(STREAM(LensFNumber),number,ro);
        add(STREAM(WhiteBalanceGain),collection,ro);
        add(STREAM(GradedAmbientViewingLevel),number,ro);
        add(STREAM(FlashMode),number,rw);
        add(STREAM(ApertureHealthEnabled),boolean,rw);
        add(STREAM(ColorSpace),number,rw);
        add(STREAM(YCbCrMatrix),number,rw);
        add(STREAM(AutoFocusMode),string,rw);
        add(STREAM(ExposureMode),number,rw);
        add(propName("kFigCaptureStreamProperty_ExposureBias","ExposureBias"),number,rw);
        add(propName("kFigCaptureStreamProperty_ExposureConfiguration","ExposureConfiguration"),collection,rw);
        add(propName("kFigCaptureStreamProperty_LockAENow","LockAENow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_UnlockAENow","UnlockAENow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_LockAFNow","LockAFNow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_LockAWBNow","LockAWBNow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_UnlockAWBNow","UnlockAWBNow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_AEConvergenceSpeed","AEConvergenceSpeed"),number,rw);
        add(propName("kFigCaptureStreamProperty_AEStability","AEStability"),collection,rw);
        add(propName("kFigCaptureStreamProperty_AEMeteringMode","AEMeteringMode"),number,rw);
        add(propName("kFigCaptureStreamProperty_LimitAERange","LimitAERange"),collection,rw);
        add(propName("kFigCaptureStreamProperty_AEGainThresholdForFlickerZoneIntegrationTimeTransition","AEGainThresholdForFlickerZoneIntegrationTimeTransition"),number,rw);
        add(propName("kFigCaptureStreamProperty_AEIntegrationTimeForUnityGainToMinGainTransition","AEIntegrationTimeForUnityGainToMinGainTransition"),number,rw);
        add(propName("kFigCaptureStreamProperty_AEGainConvergenceNormalizationEnable","AEGainConvergenceNormalizationEnable"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_AEFaceDetectionMetering","AEFaceDetectionMetering"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_AEWindowParams","AEWindowParams"),collection,rw);
        add(propName("kFigCaptureStreamProperty_AFWindowParams","AFWindowParams"),collection,rw);
        add(propName("kFigCaptureStreamProperty_Apply3AWindowSettings","Apply3AWindowSettings"),number,rw);
        add(propName("kFigCaptureStreamProperty_FocusNow","FocusNow"),collection,rw);
        add(propName("kFigCaptureStreamProperty_ContinuousAutoFocusNow","ContinuousAutoFocusNow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_AutoFocusNow","AutoFocusNow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_AutoFocusHintNow","AutoFocusHintNow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_ManualFocusNow","ManualFocusNow"),collection,rw);
        add(propName("kFigCaptureStreamProperty_PeakTrackingFocusNow","PeakTrackingFocusNow"),collection,rw);
        add(propName("kFigCaptureStreamProperty_MatrixFocusParams","MatrixFocusParams"),collection,rw);
        add(propName("kFigCaptureStreamProperty_AFEarlyOutParams","AFEarlyOutParams"),collection,rw);
        add(propName("kFigCaptureStreamProperty_AFPeakPredictionEnabled","AFPeakPredictionEnabled"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_AFSearchPositions","AFSearchPositions"),collection,rw);
        add(propName("kFigCaptureStreamProperty_FocusLastScanHistory","FocusLastScanHistory"),collection,ro);
        add(propName("kFigCaptureStreamProperty_WhiteBalanceMode","WhiteBalanceMode"),number,rw);
        add(propName("kFigCaptureStreamProperty_ManualWhiteBalanceGain","ManualWhiteBalanceGain"),collection,rw);
        add(propName("kFigCaptureStreamProperty_UnlockDynamicToneCurveNow","UnlockDynamicToneCurveNow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_UnlockLTMNow","UnlockLTMNow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_UnlockBLCNow","UnlockBLCNow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_LockBLCNow","LockBLCNow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_LockDynamicToneCurveNow","LockDynamicToneCurveNow"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_LockLTMNow","LockLTMNow"),boolean,rw);
        add(STREAM(DecouplePrimaryScalerFromStreaming),boolean,rw);
        add(STREAM(DecoupleBackEndFromStreaming),boolean,rw);
        add(STREAM(VibeMitigationEnabled),boolean,rw);
        add(propName("kFigCaptureStreamProperty_ClientPriority","ClientPriority"),number,rw);
        add(propName("kFigCaptureStreamProperty_MaxExposureDuration","MaxExposureDuration"),number,rw);
        add(propName("kFigCaptureStreamProperty_FrameMetadataEnabled","FrameMetadataEnabled"),boolean,rw);
        add(propName("kFigCaptureStreamProperty_VideoStabilizationStrength","VideoStabilizationStrength"),number,rw);
        add(propName("kFigCaptureStreamProperty_CameraChannelIndex","CameraChannelIndex"),number,ro);
        add(STREAM(VideoOutputGeometricDistortionCorrectedRects),collection,ro);
        add(STREAM(SceneClassifierVersion),number,ro);
        add(STREAM(SensorRawOutputBufferPoolRequirements),collection,ro);
        add(STREAM(ActiveNondisruptiveSwitchingFormatsSensorRawOutputBufferPoolRequirements),collection,ro);
        add(STREAM(MaximumFrameRateForSensorRawOutputBufferPoolRequirements),number,ro);
        add(STREAM(SensorRawOutputBufferPool),collection,ro);
        add(STREAM(SensorRawOutputBufferPools),collection,ro);
        add(STREAM(SensorRawOutputRetainedBufferCount),number,ro);
        add(STREAM(SensorRawOutputRetainedBufferCounts),collection,ro);
        streamInfo=[d copy];
    });
    return device ? deviceInfo : streamInfo;
}

static BOOL findWindowCenter(id value,double *cx,double *cy,int depth)
{
    if (!value || depth>8) return NO;
    if ([value isKindOfClass:NSDictionary.class]) {
        double h=NAN,v=NAN,w=NAN,ht=NAN;
        NSDictionary *dict=(NSDictionary *)value;
        for (id key in dict) {
            if (![key isKindOfClass:NSString.class]) continue;
            id val=dict[key];
            if (![val isKindOfClass:NSNumber.class]) continue;
            NSString *k=[(NSString *)key lowercaseString];
            double n=[val doubleValue];
            if ([k isEqualToString:@"hstart"] || [k isEqualToString:@"x"]) h=n;
            else if ([k isEqualToString:@"vstart"] || [k isEqualToString:@"y"]) v=n;
            else if ([k isEqualToString:@"width"]) w=n;
            else if ([k isEqualToString:@"height"]) ht=n;
        }
        if (isfinite(h)&&isfinite(v)&&isfinite(w)&&isfinite(ht)&&w>0&&ht>0) {
            *cx=h+w/2.0; *cy=v+ht/2.0; return YES;
        }
        for (id key in dict)
            if (findWindowCenter(dict[key],cx,cy,depth+1)) return YES;
    } else if ([value isKindOfClass:NSArray.class]) {
        for (id item in (NSArray *)value)
            if (findWindowCenter(item,cx,cy,depth+1)) return YES;
    }
    return NO;
}

static BOOL biasEV(id value,double *ev,int depth)
{
    if (!value || depth>4) return NO;
    if ([value isKindOfClass:NSNumber.class]) {
        NSNumber *n=(NSNumber *)value;
        const char *t=[n objCType];
        double d=[n doubleValue];
        if (t && strchr("islqISLQ",t[0]) && d>=1 && d<=65535) {
            /* 24A446 FigImageControl encodes stream ExposureBias as
             * round(2^EV * 256), clamped to 1..65535. */
            *ev=log2(d/256.0);
        } else {
            *ev=d;
        }
        return YES;
    }
    if ([value isKindOfClass:NSDictionary.class]) {
        NSDictionary *dict=(NSDictionary *)value;
        for (id key in dict) {
            if ([key isKindOfClass:NSString.class]) {
                NSString *k=[(NSString *)key lowercaseString];
                if ([k containsString:@"commandid"] || [k containsString:@"requestid"]) continue;
            }
            if (biasEV(dict[key],ev,depth+1)) return YES;
        }
    }
    return NO;
}

static int exposureThirds(id value)
{
    double ev=0;
    if (!biasEV(value,&ev,0) || !isfinite(ev)) return 0;
    long thirds=lround(ev*3.0);
    if (thirds<-9) thirds=-9;
    if (thirds>9) thirds=9;
    return (int)thirds;
}

static BOOL findLensPosition(id value,unsigned *code,int depth)
{
    if (!value || depth>4) return NO;
    if ([value isKindOfClass:NSNumber.class]) {
        NSNumber *n=(NSNumber *)value;
        if (strchr("islqISLQ",[n objCType][0])) {
            long v=[n longValue];
            if (v>=0 && v<=1023) { *code=(unsigned)v; return YES; }
        }
        return NO;
    }
    if ([value isKindOfClass:NSDictionary.class]) {
        NSDictionary *dict=(NSDictionary *)value;
        for (id key in dict) {
            if ([key isKindOfClass:NSString.class]) {
                NSString *k=[(NSString *)key lowercaseString];
                if (![k containsString:@"lens"] && ![[(NSString *)key lowercaseString] containsString:@"position"]) continue;
            }
            if (findLensPosition(dict[key],code,depth+1)) return YES;
        }
        for (id key in dict)
            if (findLensPosition(dict[key],code,depth+1)) return YES;
    }
    return NO;
}

@interface NXGN5Capture : NSObject {
@public
    dispatch_queue_t queue;
    dispatch_source_t timer;
    GNConnection connection;
    NxCamStreamConfig modes[3];
    NxCamStreamConfig altMode;
    NSArray *formats, *descriptions;
    unsigned minRate, maxRate;
    NSDictionary *handlers, *configurations;
    NSMutableDictionary *props;
    NxGn5Output output, photoOutput;
    GNSize preview, stillSize;
    GN3ASettings settings;
    GNFocusCommand pendingFocus;
    uint32_t afX, afY;
    BOOL focusContinuous, havePendingFocus;
    double zoom;
    unsigned index, captureMode;
    BOOL dead, owned, enabled, photoEnabled, pending;
    uint64_t last;
    unsigned discovery, callbacks, attachments;
    CFTypeRef streamObject; // borrowed from device until invalidate stops the timer
    BOOL announced;
}
- (int)run:(int (^)(void))operation;
- (int)stop;
- (void)push3A;
- (void)pushFocus:(GNFocusCommand)command;
@end
@implementation NXGN5Capture
- (instancetype)init
{
    if (!(self=[super init])) return nil;
    queue=dispatch_queue_create("org.unixnu.nx729j.gn5",DISPATCH_QUEUE_SERIAL);
    dispatch_queue_set_specific(queue,&queueKey,(__bridge void *)self,NULL);
    if (gn_connect(&connection)) return nil;
    props=[NSMutableDictionary dictionary];
    settings=(GN3ASettings){.x=500,.y=500};
    afX=afY=500;
    enabled=photoEnabled=YES;
    zoom=1;
    preview=(GNSize){1440,1080,kCVPixelFormatType_420YpCbCr8BiPlanarFullRange};
    stillSize=(GNSize){4080,3060,kCVPixelFormatType_420YpCbCr8BiPlanarFullRange};
    NSMutableArray *list=[NSMutableArray array], *desc=[NSMutableArray array];
    for (unsigned i=0;i<3;++i) {
        static const struct { unsigned mode, fps; NxGn5Intent intent; BOOL binned; } choices[3]={
            {1,30,NX_GN5_PREVIEW,YES},
            {0,24,NX_GN5_FULL,NO},
            // 4:3 binned sensor readout at 60 fps with a 16:9 FES crop.
            {2,60,NX_GN5_PREVIEW,YES}};
        NxGn5Burst plan;
        if (nx_gn5_plan_stream(choices[i].mode,choices[i].fps,choices[i].intent,800,32,&plan)) return nil;
        NxCamStreamConfig c=modes[i]=plan.stream;
        if (i==2) {
            NxGn5Burst alt;
            if (nx_gn5_plan_stream(1,30,NX_GN5_PREVIEW,800,32,&alt)) return nil;
            altMode=alt.stream;
        }
        unsigned minfps=i==2 ? 30 : c.fps;
        CMVideoFormatDescriptionRef fmt=NULL;
        if (CMVideoFormatDescriptionCreate(NULL,kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
                                           c.width,c.height,NULL,&fmt)) return nil;
        [desc addObject:CFBridgingRelease(fmt)];
        // 24A446 csu_createSourceFormatDictFromDeviceFormat requires all
        // seventeen fields below, including VideoFieldOfView and integration
        // limits, before it will build an AVCaptureDeviceFormat.
        NSArray *videoFormats=@[ @(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange),
                                 @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) ];
        NSMutableDictionary *native=baseOutput(c.width,c.height,
            @[@(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)],NO);
        NSMutableDictionary *scaler=baseOutput(c.width,c.height,videoFormats,YES);
        NSMutableDictionary *still=[native mutableCopy];
#if GN_FULL_CAPABILITIES
        put(still,STILLCAP(SushiRawPixelFormat),@(fourcc("bxc8")));
        put(still,STILLCAP(SashimiRawPixelFormat),@(fourcc("bxc8")));
#endif
        put(still,STILLCAP(FocusPixelDataSupported),@NO);
        put(still,@"CompressedStillImageCaptureSupported",@NO);
        NSMutableDictionary *outputs=[NSMutableDictionary dictionary];
        put(outputs,PRIMARY,[scaler copy]);
        put(outputs,STILL,[still copy]);
#if GN_FULL_CAPABILITIES
        NSDictionary *raw=[baseOutput(c.width,c.height,rawFormats(),NO) copy];
        for (NSString *key in @[@"Raw",@"StillImageRaw",@"SashimiRaw",@"SushiRaw",
                                @"FocusPixelData",@"SynthRefFusMap",@"SensorInterfaceRaw"])
            put(outputs,key,[raw copy]);
        for (NSString *key in @[@"HueMap",@"ProResRaw",@"StillImageQuadra",@"StillImageIntermediateTap"])
            put(outputs,key,[scaler copy]);
        put(outputs,METADATA,supportedMetadata(c.width,c.height));
#endif
        NSMutableDictionary *entry=[NSMutableDictionary dictionary];
        put(entry,KEY(StreamVideoFormatKey_SensorWidth),@(c.width));
        put(entry,KEY(StreamVideoFormatKey_SensorHeight),@(c.height));
        put(entry,@"HighResStillImageDimensions",highResStillImageDimensions());
        put(entry,@"HighResStillImageWidth",@8064);
        put(entry,@"HighResStillImageHeight",@6048);
        put(entry,KEY(StreamVideoFormatKey_FrontEndScalerOutputWidth),@(i==2 ? 1920 : c.width));
        put(entry,KEY(StreamVideoFormatKey_FrontEndScalerOutputHeight),@(i==2 ? 1080 : c.height));
        put(entry,KEY(StreamVideoFormatKey_SupportedOutputs),[outputs copy]);
        put(entry,FORMAT(FormatDescription),desc[i]);
        put(entry,FORMAT(VideoIsBinned),@(choices[i].binned));
        put(entry,FORMAT(VideoMinFrameRate),@(minfps));
        put(entry,FORMAT(VideoMaxFrameRate),@(c.fps));
        put(entry,FORMAT(VideoFieldOfView),@64.0);
        put(entry,FORMAT(VideoMinIntegrationTime),@(1.0/10000.0));
        put(entry,FORMAT(VideoMaxIntegrationTime),@(1.0/c.fps));
        put(entry,KEY(StreamVideoFormatKey_ISOBase),@50);
        put(entry,KEY(StreamVideoFormatKey_DefaultAEMaxGain),@224);
        put(entry,FORMAT(VideoBinningFactorHorizontal),@(choices[i].binned ? 2 : 1));
        put(entry,FORMAT(VideoBinningFactorVertical),@(choices[i].binned ? 2 : 1));
        put(entry,KEY(StreamVideoFormatKey_SIFREnabled),@NO);
        put(entry,KEY(StreamVideoFormatKey_SIFRBinningFactor),@1);
        put(entry,KEY(StreamVideoFormatKey_QuadraBinningFactor),@2);
        put(entry,STREAM(FormatDescription),desc[i]);
        put(entry,STREAM(FormatIndex),@(i));
        put(entry,STREAM(MinimumFrameRate),@(minfps));
        put(entry,STREAM(MaximumFrameRate),@(c.fps));
        [list addObject:[entry copy]];
    }
    formats=[list copy];
    descriptions=[desc copy];
    minRate=maxRate=modes[0].fps;
    configurations=defaultConfigurations(preview,stillSize,modes[0]);
    return self;
}
- (int)run:(int (^)(void))operation
{
    if (dispatch_get_specific(&queueKey)==(__bridge void *)self) return operation();
    __block int rc;
    dispatch_sync(queue,^{ rc=operation(); });
    return rc;
}
- (void)push3A
{
    if (connection.running) (void)gn_set_3a(&connection,&settings);
}
- (void)pushFocus:(GNFocusCommand)command
{
    if (connection.running) {
        (void)gn_focus(&connection,&command);
    } else {
        pendingFocus=command;
        havePendingFocus=YES;
    }
}
- (int)stop
{
    pending=NO;
    if (timer) {
        gn_trace(&connection,GN_STOP,callbacks);
        dispatch_source_cancel(timer); timer=nil;
    }
    int rc=gn_stop(&connection);
    if (!rc && announced) {
        announced=NO;
        notifyStream(streamObject,KEY(StreamNotification_StreamStopped));
    }
    return rc;
}
- (void)dealloc { gn_disconnect(&connection); }
@end

// Discovery checkpoints and property hashes are separate from stream events.
static void observed(NXGN5Capture *s,unsigned step)
{
    if (s->discovery & (1u<<step)) return;
    s->discovery |= 1u<<step;
    gn_trace(&s->connection,GN_CREATED,step);
}
static __attribute__((unused)) uint32_t keyHash(NSString *key,BOOL write)
{
    uint32_t hash=2166136261u;
    for (const unsigned char *p=(const unsigned char *)key.UTF8String;p && *p;p++)
        hash=(hash^*p)*16777619u;
    return (hash&0x3fffffffU)|(write<<30);
}
static void queried(NXGN5Capture *s,NSString *key,BOOL write)
{
#ifndef GN_HOST_TEST
    // Record the first few accesses to every property in the replayable ring.
    static NSMutableDictionary *counts;
    uint32_t hash=keyHash(key,write);
    @synchronized (NXGN5Capture.class) {
        if (!counts) counts=[NSMutableDictionary dictionary];
        NSNumber *n=@(hash);
        unsigned count=[counts[n] unsignedIntValue];
        if (count>=3) return;
        counts[n]=@(count+1);
    }
    gn_trace(&s->connection,GN_QUERY,(int)hash);
#else
    (void)s; (void)key; (void)write;
#endif
}
static void missing(NXGN5Capture *s,NSString *key,BOOL write)
{
#ifndef GN_HOST_TEST
    static NSMutableSet *seen;
    uint32_t hash=keyHash(key,write);
    @synchronized (NXGN5Capture.class) {
        if (!seen) seen=[NSMutableSet set];
        if (seen.count>=128 || [seen containsObject:@(hash)]) return;
        [seen addObject:@(hash)];
    }
    gn_trace(&s->connection,GN_REJECT,(int)hash);
#else
    (void)s; (void)key; (void)write;
#endif
}

/* Device owns the stream, both retain state. No back-reference to the device. */
typedef struct { CFTypeRef state, stream; } Slot;
static Slot *slot(CFTypeRef obj) { return (Slot *)storage(obj); }
static NXGN5Capture *state(CFTypeRef obj) { return (__bridge NXGN5Capture *)slot(obj)->state; }
static OSStatus stopStream(CFTypeRef obj)
{
    NXGN5Capture *s=state(obj);
    return [s run:^int{ return [s stop]; }];
}
static OSStatus invalidate(CFTypeRef obj)
{
    NXGN5Capture *s=state(obj);
    return [s run:^int{
        s->dead=YES;
        s->output=s->photoOutput=nil;
        s->handlers=nil;
        int rc=[s stop];
        gn_disconnect(&s->connection);
        return rc;
    }];
}
static void finalize(CFTypeRef obj)
{
    Slot *p=slot(obj);
    if (p->stream) { invalidate(obj); CFRelease(p->stream); }
    if (p->state) CFRelease(p->state);
    *p=(Slot){0};
}
#if GN_SYNTHETIC_FRAME_SOURCE
// Diagnostic source: moving vertical bars with a white scan line. The
// metadata and geometry are shared with the physical delivery paths.
static CVPixelBufferRef bars(GNSize size,uint64_t tick,const NxCamStreamConfig *cfg,bool still,
                             uint32_t focus_command_id)
{
    // kCVPixelFormatType_420YpCbCr8BiPlanarFullRange: white/black are 255/0
    // and chroma uses full-range BT.601 scaling around 128.
    static const uint8_t yuv[8][3]={{255,128,128},{226,1,149},{179,171,1},{150,44,21},
        {105,212,235},{76,85,255},{29,255,107},{0,128,128}};
    NSDictionary *attrs=@{(__bridge id)kCVPixelBufferIOSurfacePropertiesKey:@{},
        (__bridge id)kCVPixelBufferMetalCompatibilityKey:@YES};
    CVPixelBufferRef p=NULL;
    if (CVPixelBufferCreate(NULL,size.width,size.height,size.format,(__bridge CFDictionaryRef)attrs,&p)) return NULL;
    if (CVPixelBufferGetPlaneCount(p)!=2 || CVPixelBufferLockBaseAddress(p,0)) {
        CVPixelBufferRelease(p); return NULL;
    }
    uint8_t *y=CVPixelBufferGetBaseAddressOfPlane(p,0),*uv=CVPixelBufferGetBaseAddressOfPlane(p,1);
    size_t ys=CVPixelBufferGetBytesPerRowOfPlane(p,0),cs=CVPixelBufferGetBytesPerRowOfPlane(p,1);
    for (unsigned x=0;x<size.width;x+=2) {
        const uint8_t *v=yuv[(x*8/size.width+tick/15)%8];
        y[x]=y[x+1]=v[0]; uv[x]=v[1]; uv[x+1]=v[2];
    }
    for (unsigned row=1;row<size.height;row++) memcpy(y+row*ys,y,size.width);
    for (unsigned row=1;row<size.height/2;row++) memcpy(uv+row*cs,uv,size.width);
    unsigned line=(tick*8)%size.height;
    for (unsigned row=line;row<size.height && row<line+8;row++) {
        memset(y+row*ys,255,size.width);
        memset(uv+(row/2)*cs,128,size.width);
    }
    CVPixelBufferUnlockBaseAddress(p,0);
    CVBufferSetAttachments(p,(__bridge CFDictionaryRef)colorInfo(),kCVAttachmentMode_ShouldPropagate);
    NxGn5Metadata meta;
    nx_gn5_metadata_init(&meta,cfg,size.width,size.height,size.zoom,(uint32_t)tick,still);
    meta.focus_command_id=focus_command_id;
    nx_gn5_attach_metadata(p,&meta);
    return p;
}

static int pattern(GNConnection *c,NxCamStreamConfig cfg,uint64_t *tick,GNSize view,GNSize photo,GNFrame handler)
{
    if (!handler) return 0;
    GNSize shot=photo;
    shot.zoom=view.zoom;
    CVPixelBufferRef p=bars(view,*tick,&cfg,false,c->focus_command_id),
                      still=photo.width ? bars(shot,*tick,&cfg,true,c->focus_command_id) : NULL;
    int rc=invalid;
    if (p && (!photo.width || still)) {
        ++*tick;
        handler(p,still,CMClockGetTime(CMClockGetHostTimeClock()));
        rc=0;
    }
    if (p) CVPixelBufferRelease(p);
    if (still) CVPixelBufferRelease(still);
    return rc;
}
#define pullFrame pattern
#else
#define pullFrame gn_pull
#endif

static NxCamStreamConfig activeConfig(NXGN5Capture *s)
{
    if (s->captureMode==s->index && s->index==2 && s->maxRate<=30)
        return s->altMode;
    return s->modes[s->captureMode];
}

static OSStatus startStream(CFTypeRef obj)
{
    NXGN5Capture *s=state(obj);
    return [s run:^int{
        if (s->dead || !s->owned) return invalid;
        if (s->timer) return 0;
        static unsigned serial;
        __atomic_store_n(&s->connection.stream,__atomic_add_fetch(&serial,1,__ATOMIC_RELAXED),__ATOMIC_RELAXED);
        s->callbacks=0;
        __atomic_store_n(&s->attachments,0,__ATOMIC_RELAXED);
        gn_trace(&s->connection,GN_START,s->owned | (!!s->output<<1) | (s->enabled<<2));
        NxCamStreamConfig cfg=activeConfig(s);
#if !GN_SYNTHETIC_FRAME_SOURCE
        int rc=gn_start(&s->connection,cfg);
        if (rc) { gn_trace(&s->connection,GN_ERROR,rc); return rc; }
        (void)gn_set_3a(&s->connection,&s->settings);
        if (s->havePendingFocus) {
            (void)gn_focus(&s->connection,&s->pendingFocus);
            s->havePendingFocus=NO;
        }
#endif
        s->focusContinuous=NO;
        s->last=0;
        s->timer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,s->queue);
        __weak NXGN5Capture *weak=s;
        if (cfg.fps>=60) {
            // Poll four times per sensor frame so delivery does not slip a full
            // 60 Hz tick when a frame arrives just after the timer fired.
            dispatch_source_set_timer(s->timer,DISPATCH_TIME_NOW,NSEC_PER_SEC/240,NSEC_PER_MSEC/4);
        } else {
            dispatch_source_set_timer(s->timer,DISPATCH_TIME_NOW,NSEC_PER_SEC/cfg.fps,NSEC_PER_MSEC);
        }
        dispatch_source_set_event_handler(s->timer,^{
            @autoreleasepool {
                NXGN5Capture *live=weak;
                if (!live || !live->timer) return;
                // Still output is independent of the primary scaler. Drain
                // unused snapshots without rendering once start was announced.
                if (live->announced && !live->pending && (!live->enabled || !live->output)) {
                    int err=pullFrame(&live->connection,cfg,&live->last,live->preview,(GNSize){0},nil);
                    if (err) { gn_trace(&live->connection,GN_ERROR,err); [live stop]; }
                    return;
                }
                NxGn5Output callback=live->output;
                NxGn5Output photo=live->pending && live->photoEnabled ? live->photoOutput : nil;
                GNSize view=live->preview;
                view.zoom=live->zoom;
                int err=pullFrame(&live->connection,cfg,&live->last,view,photo ? live->stillSize : (GNSize){0},
                    ^(CVPixelBufferRef pixel,CVPixelBufferRef still,CMTime time) {
                        if (!live->announced) {
                            live->announced=YES;
                            notifyStream(live->streamObject,KEY(StreamNotification_StreamStarted));
                        }
                        if (still && photo) {
                            static unsigned delivered,returned;
                            live->pending=NO;
                            unsigned w=(unsigned)CVPixelBufferGetWidth(still);
                            unsigned h=(unsigned)CVPixelBufferGetHeight(still);
                            unsigned dn=++delivered;
                            stillDiag(65,(dn&0xfu)|(((w>>2)&0x3ffu)<<4)|(((h>>2)&0x3ffu)<<14));
                            // Legacy point 65 packs 10-bit quarter dimensions and
                            // truncates 24/48 MP. Preserve it for old decoders and
                            // record lossless 24-bit width/height separately.
                            stillDiag(205,w);
                            stillDiag(206,h);
                            gn_trace(&live->connection,GN_PHOTO,(int)w);
                            photo(still,time);
                            unsigned rn=++returned;
                            stillDiag(66,(rn&0xfu)|(((w>>2)&0x3ffu)<<4)|(((h>>2)&0x3ffu)<<14));
                            gn_trace(&live->connection,GN_STILL_RETURN,(int)h);
                        }
                        if (callback && live->timer && live->output==callback && live->enabled) {
                            unsigned n=++live->callbacks;
                            if (n<=3 || !(n%60)) gn_trace(&live->connection,GN_ENTER,n);
                            callback(pixel,time);
                            if (n<=3 || !(n%60)) gn_trace(&live->connection,GN_RETURN,n);
                        }
                    });
                if (err) {
                    gn_trace(&live->connection,GN_ERROR,err);
                    [live stop];
                }
            }
        });
        dispatch_resume(s->timer);
        return 0;
    }];
}
static OSStatus control(CFTypeRef obj,CFArrayRef streams,BOOL take)
{
    gn_trace(&state(obj)->connection,GN_CONTROL,take ? 2 : 3);
    if (!streams || CFArrayGetCount(streams)!=1 || CFArrayGetValueAtIndex(streams,0)!=slot(obj)->stream)
        return invalid;
    NXGN5Capture *s=state(obj);
    return [s run:^int{
        if (s->dead || take==s->owned) return invalid;
        if (!take) {
            int rc=[s stop];
            if (rc) return rc;
            s->handlers=nil; s->output=s->photoOutput=nil;
        }
        s->owned=take;
        gn_trace(&s->connection,GN_CONTROL,take);
        return 0;
    }];
}
static OSStatus request(CFTypeRef o,CFArrayRef a,CFDictionaryRef opts) { return control(o,a,YES); }
static OSStatus relinquish(CFTypeRef o,CFArrayRef a,CFDictionaryRef opts) { return control(o,a,NO); }
static OSStatus get(CFTypeRef obj,CFStringRef key,CFAllocatorRef alloc,CFTypeRef *out)
{
    if (!out || !key) return invalid;
    *out=NULL;
    NXGN5Capture *s=state(obj);
    NSString *k=(__bridge NSString *)key;
    queried(s,k,NO);
    return [s run:^int{
        if (s->dead) return invalid;
        id value=nil;
        if ([k isEqual:KEY(Property_SupportedPropertiesDictionary)]) {
            BOOL device=slot(obj)->stream!=NULL;
            value=properties(device);
            if (value) observed(s,device ? 1 : 4);
        } else if (slot(obj)->stream) {
            if ([k isEqual:DEVICE(StreamArray)]) {
                observed(s,2);
                value=@[(__bridge id)slot(obj)->stream];
            }
            else if ([k isEqual:DEVICE(Clock)]) value=(__bridge id)CMClockGetHostTimeClock();
            else if ([k isEqual:DEVICE(Hidden)]) value=@NO;
            else if ([k isEqual:DEVICE(SupportedSynchronizedStreamsGroups)] ||
                     [k isEqual:DEVICE(SupportedISPProcessingSessionTypes)]) value=@[];
        } else {
            if ([k isEqual:STREAM(PortType)]) {
                observed(s,3);
                value=KEY(PortType_BackFacingCamera);
            }
            else if ([k isEqual:STREAM(UniqueID)]) { observed(s,6); value=@"NX729J.GN5.0"; }
            else if ([k isEqual:STREAM(ModuleInfo)]) {
                observed(s,7);
                value=moduleInfo();
            }
            else if ([k isEqual:STREAM(Clock)]) value=(__bridge id)CMClockGetHostTimeClock();
            else if ([k isEqual:STREAM(LocalizedName)] || [k isEqual:STREAM(NonLocalizedName)]) value=@"Back Camera";
            else if ([k isEqual:STREAM(ModelID)]) value=@"NX729J.GN5";
            else if ([k isEqual:STREAM(Manufacturer)]) value=@"Nubia";
            else if ([k isEqual:STREAM(MultipleOutputSupportEnabled)]) value=s->props[k] ?: @YES;
            else if ([k isEqual:STREAM(CompressedStillImageCaptureSupported)]) value=@NO;
            else if ([k isEqual:STREAM(SupportedFormatsArray)]) { observed(s,5); value=s->formats; }
            else if ([k isEqual:STREAM(FormatIndex)]) value=@(s->index);
            else if ([k isEqual:STREAM(ZoomFactor)]) value=@(s->zoom);
            else if ([k isEqual:STREAM(MaxZoomFactor)]) value=@2;
            else if ([k isEqual:STREAM(FormatDescription)]) value=s->descriptions[s->index];
            else if ([k isEqual:STREAM(VideoOutputHandlers)]) value=s->handlers ?: @{};
            else if ([k isEqual:STREAM(VideoOutputConfigurations)]) value=s->configurations ?: @{};
            else if ([k isEqual:STREAM(VideoOutputsEnabled)])
                value=s->props[k] ?: @{PRIMARY:@(s->enabled),STILL:@(s->photoEnabled)};
            else if ([k isEqual:STREAM(MaximumFrameRate)])
                value=@(s->index==2 ? s->maxRate : s->modes[s->index].fps);
            else if ([k isEqual:STREAM(MinimumFrameRate)])
                value=@(s->index==2 ? s->minRate : s->modes[s->index].fps);
            else if ([k isEqual:STREAM(MaximumAllowedFrameRate)])
                value=@(s->modes[s->index].fps);
            else if ([k isEqual:STREAM(PixelSize)]) value=@1.0f;
            else if ([k isEqual:STREAM(SensorDimensions)]) value=sensorDimensions();
            else if ([k isEqual:STREAM(VideoOutputsColorInfo)]) value=outputColorInfo();
            else if ([k isEqual:STREAM(SupportedColorSpaces)]) value=@[@0];
            else if ([k isEqual:STREAM(AEMaxGain)]) value=s->props[k] ?: @224;
            else if ([k isEqual:propName("kFigCaptureStreamProperty_AEMinGain","AEMinGain")]) value=s->props[k] ?: @32;
            else if ([k isEqual:STREAM(FocalLength)]) value=@6.7f;
            else if ([k isEqual:STREAM(LensFNumber)]) value=@1.8f;
            else if ([k isEqual:STREAM(WhiteBalanceGain)]) value=whiteBalanceGain();
            else if ([k isEqual:STREAM(GradedAmbientViewingLevel)]) value=@0.0f;
            else if ([k isEqual:STREAM(AutoFocusMode)])
                value=s->props[k] ?: @"AutoFocusModeMatrix";
            else if ([k isEqual:STREAM(FlashMode)] || [k isEqual:STREAM(ColorSpace)] ||
                     [k isEqual:STREAM(YCbCrMatrix)] || [k isEqual:STREAM(ExposureMode)] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_ClientPriority","ClientPriority")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_MaxExposureDuration","MaxExposureDuration")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_VideoStabilizationStrength","VideoStabilizationStrength")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_WhiteBalanceMode","WhiteBalanceMode")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_ExposureBias","ExposureBias")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AEConvergenceSpeed","AEConvergenceSpeed")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AEMeteringMode","AEMeteringMode")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AEGainThresholdForFlickerZoneIntegrationTimeTransition","AEGainThresholdForFlickerZoneIntegrationTimeTransition")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AEIntegrationTimeForUnityGainToMinGainTransition","AEIntegrationTimeForUnityGainToMinGainTransition")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_Apply3AWindowSettings","Apply3AWindowSettings")])
                value=s->props[k] ?: ([k isEqual:propName("kFigCaptureStreamProperty_MaxExposureDuration","MaxExposureDuration")] ?
                                      @(1.0/30.0) : @0);
            else if ([k isEqual:propName("kFigCaptureStreamProperty_CameraChannelIndex","CameraChannelIndex")]) value=@0;
            else if ([k isEqual:STREAM(ApertureHealthEnabled)] || [k isEqual:STREAM(DecouplePrimaryScalerFromStreaming)] ||
                     [k isEqual:STREAM(DecoupleBackEndFromStreaming)] || [k isEqual:STREAM(VibeMitigationEnabled)] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_FrameMetadataEnabled","FrameMetadataEnabled")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_LockAENow","LockAENow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_UnlockAENow","UnlockAENow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_LockAFNow","LockAFNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_LockAWBNow","LockAWBNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_UnlockAWBNow","UnlockAWBNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AEGainConvergenceNormalizationEnable","AEGainConvergenceNormalizationEnable")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AEFaceDetectionMetering","AEFaceDetectionMetering")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_ContinuousAutoFocusNow","ContinuousAutoFocusNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AutoFocusNow","AutoFocusNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AutoFocusHintNow","AutoFocusHintNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AFPeakPredictionEnabled","AFPeakPredictionEnabled")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_UnlockDynamicToneCurveNow","UnlockDynamicToneCurveNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_UnlockLTMNow","UnlockLTMNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_UnlockBLCNow","UnlockBLCNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_LockBLCNow","LockBLCNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_LockDynamicToneCurveNow","LockDynamicToneCurveNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_LockLTMNow","LockLTMNow")])
                value=s->props[k] ?: @NO;
            else if ([k isEqual:propName("kFigCaptureStreamProperty_ExposureConfiguration","ExposureConfiguration")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AEStability","AEStability")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_LimitAERange","LimitAERange")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AEWindowParams","AEWindowParams")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AFWindowParams","AFWindowParams")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_FocusNow","FocusNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_ManualFocusNow","ManualFocusNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_PeakTrackingFocusNow","PeakTrackingFocusNow")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_MatrixFocusParams","MatrixFocusParams")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AFEarlyOutParams","AFEarlyOutParams")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_AFSearchPositions","AFSearchPositions")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_ManualWhiteBalanceGain","ManualWhiteBalanceGain")] ||
                     [k isEqual:propName("kFigCaptureStreamProperty_FocusLastScanHistory","FocusLastScanHistory")])
                value=s->props[k] ?: @{};
            else if ([k isEqual:STREAM(VideoOutputGeometricDistortionCorrectedRects)]) {
                NSMutableDictionary *d=[NSMutableDictionary dictionary];
                GNSize view=s->preview;
                put(d,PRIMARY,rectInfo(view.width,view.height));
                put(d,SECONDARY,rectInfo(view.width,view.height));
                put(d,STILL,rectInfo(s->stillSize.width,s->stillSize.height));
                NSString *it=KEY(StreamVideoOutputID_IntermediateTap);
                if (it) put(d,it,rectInfo(view.width,view.height));
                value=[d copy];
            }
            else if ([k isEqual:STREAM(SceneClassifierVersion)]) value=@0;
            else if ([k isEqual:STREAM(SensorRawOutputBufferPoolRequirements)] ||
                     [k isEqual:STREAM(ActiveNondisruptiveSwitchingFormatsSensorRawOutputBufferPoolRequirements)])
                value=sensorRawRequirements(s->modes[s->index]);
            else if ([k isEqual:STREAM(MaximumFrameRateForSensorRawOutputBufferPoolRequirements)])
                value=@(s->modes[s->index].fps);
            else if ([k isEqual:STREAM(SensorRawOutputBufferPool)] || [k isEqual:STREAM(SensorRawOutputBufferPools)] ||
                     [k isEqual:STREAM(SensorRawOutputRetainedBufferCounts)]) value=@{};
            else if ([k isEqual:STREAM(SensorRawOutputRetainedBufferCount)]) value=@0;
        }
        if (!value) { missing(s,k,NO); return unsupported; }
        *out=CFBridgingRetain(value);
        return 0;
    }];
}
static unsigned configKind(id v)
{
    if (!v) return 1;
    if (v == NSNull.null) return 2;
    if ([v isKindOfClass:NSNumber.class]) return 3;
    if ([v isKindOfClass:NSString.class]) return 4;
    if ([v isKindOfClass:NSDictionary.class]) return 5;
    if ([v isKindOfClass:NSArray.class]) return 6;
    return 7;
}
#ifndef GN_HOST_TEST
static unsigned configFormat(uint32_t f)
{
    if (f==kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) return 1;
    if (f==kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) return 2;
    if (f==0x78663230u) return 3; /* xf20 */
    if (f==0x78343230u) return 4; /* x420 */
    if (f==0x78343232u) return 5; /* x422 */
    if (f==0x62786338u) return 6; /* bxc8 */
    return 7;
}
#endif
/* Diagnostic-only trace of a rejected VideoOutputConfigurations set. */
static void configDiag(NXGN5Capture *s,id value,unsigned reason,unsigned keyIdx,unsigned field,unsigned extra)
{
#ifdef GN_HOST_TEST
    (void)s; (void)value; (void)reason; (void)keyIdx; (void)field; (void)extra;
#else
    unsigned pw=0,ph=0,pf=0,sw=0,sh=0,sf=0;
    id p=nil,st=nil;
    unsigned top=configKind(value);
    if (top==5) {
        p=value[PRIMARY]; st=value[STILL];
        if (configKind(p)==5) {
            if ([p[CONFIG(Width)] isKindOfClass:NSNumber.class]) pw=[p[CONFIG(Width)] unsignedIntValue];
            if ([p[CONFIG(Height)] isKindOfClass:NSNumber.class]) ph=[p[CONFIG(Height)] unsignedIntValue];
            if ([p[CONFIG(PixelFormat)] isKindOfClass:NSNumber.class]) pf=[p[CONFIG(PixelFormat)] unsignedIntValue];
        }
        if (configKind(st)==5) {
            if ([st[CONFIG(Width)] isKindOfClass:NSNumber.class]) sw=[st[CONFIG(Width)] unsignedIntValue];
            if ([st[CONFIG(Height)] isKindOfClass:NSNumber.class]) sh=[st[CONFIG(Height)] unsignedIntValue];
            if ([st[CONFIG(PixelFormat)] isKindOfClass:NSNumber.class]) sf=[st[CONFIG(PixelFormat)] unsignedIntValue];
        }
    }
    unsigned packed=(reason<<24)|((keyIdx&15)<<20)|((field&15)<<16)|(extra&0xffff);
    gn_trace(&s->connection,GN_CONFIG,(int)packed);
    gn_trace(&s->connection,GN_PREVIEW_SIZE,(int)(((pw&8191)<<13)|(ph&8191)));
    gn_trace(&s->connection,GN_STILL_SIZE,(int)(((sw&8191)<<13)|(sh&8191)));
    gn_trace(&s->connection,GN_CONFIG_TYPES,(int)(configFormat(pf)|(configFormat(sf)<<4)|
        (configKind(p)<<8)|(configKind(st)<<12)|(top<<16)|
        (((pf>>28)&15)<<20)|(((sf>>28)&15)<<24)));
    gn_trace(&s->connection,GN_PREVIEW_FMT,(int)pf);
    gn_trace(&s->connection,GN_STILL_FMT,(int)sf);
#endif
}
static OSStatus set(CFTypeRef obj,CFStringRef key,CFTypeRef input)
{
    NXGN5Capture *s=state(obj);
    NSString *k=(__bridge NSString *)key;
    id value=(__bridge id)input;
    queried(s,k,YES);
    return [s run:^int{
        if (s->dead) return invalid;
        if (slot(obj)->stream) {
            if (![k isEqual:DEVICE(ClientIsActive)]) { missing(s,k,YES); return unsupported; }
            if (![value isKindOfClass:NSNumber.class]) return invalid;
            return [value boolValue] ? 0 : [s stop];
        }
        if ([k isEqual:STREAM(ZoomFactor)]) {
            if (![value isKindOfClass:NSNumber.class]) return invalid;
            double z=[value doubleValue];
            if (!(z>=1 && z<=2)) return unsupported;
            s->zoom=z;
            observed(s,8);
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_ExposureBias","ExposureBias")]) {
            if (!value || value==NSNull.null) return invalid;
            s->settings.ev_thirds=exposureThirds(value);
            s->props[k]=value;
            [s push3A];
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_AEWindowParams","AEWindowParams")]) {
            if (!value) return invalid;
            double cx=0,cy=0;
            if (findWindowCenter(value,&cx,&cy,0) && isfinite(cx) && isfinite(cy)) {
                long x=lround(cx), y=lround(cy);
                if (x<-1000) x=-1000;
                if (x>1000) x=1000;
                if (y<-1000) y=-1000;
                if (y>1000) y=1000;
                s->settings.x=(uint32_t)(x<0 ? 0 : x);
                s->settings.y=(uint32_t)(y<0 ? 0 : y);
                [s push3A];
            }
            s->props[k]=value;
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_AFWindowParams","AFWindowParams")]) {
            if (!value) return invalid;
            double cx=0,cy=0;
            if (findWindowCenter(value,&cx,&cy,0) && isfinite(cx) && isfinite(cy)) {
                long x=lround(cx), y=lround(cy);
                s->afX=(uint32_t)(x<0 ? 0 : x>1000 ? 1000 : x);
                s->afY=(uint32_t)(y<0 ? 0 : y>1000 ? 1000 : y);
            }
            s->props[k]=value;
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_Apply3AWindowSettings","Apply3AWindowSettings")]) {
            if (!value) return invalid;
            s->props[k]=value;
            [s push3A];
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_LockAENow","LockAENow")]) {
            if (!value) return invalid;
            s->settings.ae_lock=1;
            s->props[k]=value;
            [s push3A];
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_UnlockAENow","UnlockAENow")]) {
            if (!value) return invalid;
            s->settings.ae_lock=0;
            s->props[k]=value;
            [s push3A];
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_LockAWBNow","LockAWBNow")]) {
            if (!value) return invalid;
            s->settings.awb_lock=1;
            s->props[k]=value;
            [s push3A];
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_UnlockAWBNow","UnlockAWBNow")]) {
            if (!value) return invalid;
            s->settings.awb_lock=0;
            s->props[k]=value;
            [s push3A];
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_LockAFNow","LockAFNow")]) {
            if (!value) return invalid;
            GNFocusCommand command={GN_FOCUS_LOCK,s->afX,s->afY,0,0};
            [s pushFocus:command];
            s->props[k]=value;
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_FocusNow","FocusNow")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AutoFocusNow","AutoFocusNow")]) {
            if (!value) return invalid;
            if ([k isEqual:propName("kFigCaptureStreamProperty_FocusNow","FocusNow")] &&
                [value isKindOfClass:NSDictionary.class]) {
                id cid=value[symbol("kFigCapturePropertyValue_CommandID") ?: @"CommandID"];
                if (!cid) cid=value[@"CommandID"];
                if ([cid isKindOfClass:NSNumber.class])
                    s->connection.focus_command_id=[cid unsignedIntValue];
            }
            BOOL continuous=[k isEqual:propName("kFigCaptureStreamProperty_FocusNow","FocusNow")] &&
                            s->focusContinuous;
            GNFocusCommand command={GN_FOCUS_START,s->afX,s->afY,0,continuous?1u:0u};
            [s pushFocus:command];
            s->props[k]=value;
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_ContinuousAutoFocusNow","ContinuousAutoFocusNow")]) {
            if (!value) return invalid;
            s->focusContinuous=YES;
            GNFocusCommand command={GN_FOCUS_START,s->afX,s->afY,0,1};
            [s pushFocus:command];
            s->props[k]=value;
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_ManualFocusNow","ManualFocusNow")]) {
            if (!value) return invalid;
            unsigned code=0;
            if (findLensPosition(value,&code,0)) {
                GNFocusCommand command={GN_FOCUS_MANUAL,s->afX,s->afY,code,0};
                [s pushFocus:command];
            }
            s->props[k]=value;
            return 0;
        }
        if ([k isEqual:STREAM(AutoFocusMode)]) {
            if (!value || value==NSNull.null) return invalid;
            s->props[k]=value;
            return 0;
        }
        if ([k isEqual:propName("kFigCaptureStreamProperty_ExposureConfiguration","ExposureConfiguration")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AEStability","AEStability")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_LimitAERange","LimitAERange")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AEConvergenceSpeed","AEConvergenceSpeed")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AEMeteringMode","AEMeteringMode")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AEMaxGain","AEMaxGain")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AEMinGain","AEMinGain")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AEGainThresholdForFlickerZoneIntegrationTimeTransition","AEGainThresholdForFlickerZoneIntegrationTimeTransition")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AEIntegrationTimeForUnityGainToMinGainTransition","AEIntegrationTimeForUnityGainToMinGainTransition")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AEGainConvergenceNormalizationEnable","AEGainConvergenceNormalizationEnable")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AEFaceDetectionMetering","AEFaceDetectionMetering")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_PeakTrackingFocusNow","PeakTrackingFocusNow")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_MatrixFocusParams","MatrixFocusParams")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AFEarlyOutParams","AFEarlyOutParams")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AFPeakPredictionEnabled","AFPeakPredictionEnabled")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AFSearchPositions","AFSearchPositions")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_AutoFocusHintNow","AutoFocusHintNow")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_ManualWhiteBalanceGain","ManualWhiteBalanceGain")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_UnlockDynamicToneCurveNow","UnlockDynamicToneCurveNow")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_UnlockLTMNow","UnlockLTMNow")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_UnlockBLCNow","UnlockBLCNow")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_LockBLCNow","LockBLCNow")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_LockDynamicToneCurveNow","LockDynamicToneCurveNow")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_LockLTMNow","LockLTMNow")]) {
            if (!value) return invalid;
            s->props[k]=value;
            return 0;
        }
        if ([k isEqual:STREAM(MultipleOutputSupportEnabled)] || [k isEqual:STREAM(FlashMode)] ||
            [k isEqual:STREAM(ApertureHealthEnabled)] || [k isEqual:STREAM(ColorSpace)] ||
            [k isEqual:STREAM(YCbCrMatrix)] ||
            [k isEqual:STREAM(ExposureMode)] || [k isEqual:STREAM(DecouplePrimaryScalerFromStreaming)] ||
            [k isEqual:STREAM(DecoupleBackEndFromStreaming)] || [k isEqual:STREAM(VibeMitigationEnabled)] ||
            [k isEqual:propName("kFigCaptureStreamProperty_ClientPriority","ClientPriority")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_MaxExposureDuration","MaxExposureDuration")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_FrameMetadataEnabled","FrameMetadataEnabled")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_VideoStabilizationStrength","VideoStabilizationStrength")] ||
            [k isEqual:propName("kFigCaptureStreamProperty_WhiteBalanceMode","WhiteBalanceMode")]) {
            if (![value isKindOfClass:NSNumber.class]) return invalid;
            s->props[k]=value;
            return 0;
        }
        if ([k isEqual:STREAM(FormatIndex)]) {
            if (s->timer || ![@[@0,@1,@2] containsObject:value]) return invalid;
            s->index=[value unsignedIntValue];
            s->captureMode=s->index;
            NxCamStreamConfig mode=s->modes[s->index];
            s->stillSize=(GNSize){s->index==2 ? 1920 : mode.width,
                                  s->index==2 ? 1080 : mode.height,
                                  kCVPixelFormatType_420YpCbCr8BiPlanarFullRange};
            s->preview=(GNSize){s->index==2 ? 1920 : 1440,1080,
                                kCVPixelFormatType_420YpCbCr8BiPlanarFullRange};
            s->minRate=s->maxRate=mode.fps;
            if (s->index==2) s->minRate=30;
            s->configurations=defaultConfigurations(s->preview,s->stillSize,mode);
            return 0;
        }
        if ([k isEqual:STREAM(MaximumFrameRate)] || [k isEqual:STREAM(MinimumFrameRate)]) {
            if (s->index==2) {
                if (![value isKindOfClass:NSNumber.class]) return invalid;
                unsigned rate=[value unsignedIntValue];
                if (rate!=30 && rate!=60) return unsupported;
                if ([k isEqual:STREAM(MinimumFrameRate)]) {
                    s->minRate=rate;
                    if (s->maxRate<rate) s->maxRate=rate;
                } else {
                    s->maxRate=rate;
                    if (s->minRate>rate) s->minRate=rate;
                }
                s->props[k]=value;
                return 0;
            }
            return [value isEqual:@(s->modes[s->index].fps)] ? 0 : unsupported;
        }
        if ([k isEqual:STREAM(MaximumAllowedFrameRate)] ||
            [k isEqual:STREAM(MaximumFrameRateForSensorRawOutputBufferPoolRequirements)]) {
            if (![value isKindOfClass:NSNumber.class]) return invalid;
            double fps=[value doubleValue];
            if (!(fps>0 && fps<=s->modes[s->index].fps)) return unsupported;
            s->props[k]=value;
            return 0;
        }
        if ([k isEqual:STREAM(VideoOutputConfigurations)]) {
            gn_trace(&s->connection,GN_CONFIG,-1);
            if (![value isKindOfClass:NSDictionary.class]) {
                configDiag(s,value,1,0,0,configKind(value));
                return invalid;
            }
            GNSize sz=s->preview;
            GNSize shot=s->stillSize;
            NxCamStreamConfig mode=s->modes[s->index];
            unsigned keyIdx=0;
            for (NSString *key in @[PRIMARY,STILL]) {
                NSDictionary *options=value[key];
                if (!options) { ++keyIdx; continue; }
                if (![options isKindOfClass:NSDictionary.class]) {
                    configDiag(s,value,2,keyIdx,0,configKind(options));
                    stillDiag(68,0x800000u|0x100u|(keyIdx&1u));
                    return invalid;
                }
                unsigned fieldIdx=0;
                for (NSString *field in @[CONFIG(Width),CONFIG(Height),CONFIG(PixelFormat)]) {
                    if (options[field] && ![options[field] isKindOfClass:NSNumber.class]) {
                        configDiag(s,value,3,keyIdx,fieldIdx,configKind(options[field]));
                        stillDiag(68,0x800000u|0x200u|(keyIdx&1u)|((fieldIdx&3u)<<4));
                        return invalid;
                    }
                    ++fieldIdx;
                }
                BOOL primary=[key isEqual:PRIMARY];
                GNSize v=primary ? sz : (GNSize){mode.width,mode.height,kCVPixelFormatType_420YpCbCr8BiPlanarFullRange};
                if (options[CONFIG(Width)]) v.width=[options[CONFIG(Width)] unsignedIntValue];
                if (options[CONFIG(Height)]) v.height=[options[CONFIG(Height)] unsignedIntValue];
                unsigned requestedFormat=options[CONFIG(PixelFormat)] ? [options[CONFIG(PixelFormat)] unsignedIntValue] : 0;
                if (requestedFormat) v.format=requestedFormat;
                unsigned sub=0;
                if (!v.width || !v.height) sub=1;
                else if ((v.width|v.height)&1) sub=2;
                else if (v.width>mode.width || v.height>mode.height) {
                    if (primary || !highResStillSize(v.width,v.height)) sub=3;
                }
                else if (!primary && (v.width!=mode.width || v.height!=mode.height) &&
                         !highResStillSize(v.width,v.height) &&
                         !(s->index==2 && v.width==1920 && v.height==1080)) sub=4;
                else if (v.format!=kCVPixelFormatType_420YpCbCr8BiPlanarFullRange &&
                         !(primary && v.format==kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)) sub=5;
                if (sub) {
                    configDiag(s,value,4,keyIdx,sub,0);
                    stillDiag(68,0x800000u|(sub&0xffu)|((keyIdx&1u)<<8)|
                        ((requestedFormat?1u:0u)<<9));
                    return unsupported;
                }
                if (primary) sz=v;
                else shot=v;
                ++keyIdx;
            }
            s->preview=sz;
            s->stillSize=shot;
#if GN_SYNTHETIC_FRAME_SOURCE
            s->captureMode=s->index;
#else
            // The physical stream stays in binned mode for preview and 12 MP.
            // A 24/48/50 MP still needs the GN5 full-resolution readout, so run
            // the underlying stream in format 1 while keeping the selected client
            // format and its advertised preview dimensions unchanged. Metadata
            // reports the actual 8160x6120 sensor readout to downstream stages.
            s->captureMode=s->index;
            if (shot.width>s->modes[s->index].width || shot.height>s->modes[s->index].height)
                s->captureMode=1;
#endif
            NSMutableDictionary *merged=[NSMutableDictionary dictionaryWithDictionary:
                s->configurations ?: defaultConfigurations(sz,shot,mode)];
            for (id key in value) if ([key isKindOfClass:NSString.class]) {
                if ([merged[key] isKindOfClass:NSDictionary.class] &&
                    [value[key] isKindOfClass:NSDictionary.class]) {
                    NSMutableDictionary *sub=[NSMutableDictionary dictionaryWithDictionary:merged[key]];
                    for (id field in value[key]) if ([field isKindOfClass:NSString.class])
                        sub[field]=value[key][field];
                    merged[key]=[sub copy];
                } else if ([value[key] isKindOfClass:NSDictionary.class]) {
                    merged[key]=[value[key] mutableCopy];
                } else {
                    merged[key]=value[key];
                }
            }
            for (NSString *key in @[PRIMARY,STILL]) {
                GNSize v=[key isEqual:PRIMARY] ? sz : shot;
                NSMutableDictionary *effective=[merged[key] mutableCopy];
                effective[CONFIG(Width)]=@(v.width);
                effective[CONFIG(Height)]=@(v.height);
                effective[CONFIG(PixelFormat)]=@(v.format);
                merged[key]=[effective copy];
            }
            s->configurations=[merged copy];
            gn_trace(&s->connection,GN_CONFIG,(int)((sz.width<<16)|sz.height));
            unsigned sw=(unsigned)s->stillSize.width,sh=(unsigned)s->stillSize.height;
            unsigned pw=(unsigned)s->preview.width,ph=(unsigned)s->preview.height;
            stillDiag(67,((sw>>2)&0x3ffu)|(((sh>>2)&0x3ffu)<<10)|
                ((s->stillSize.format==kCVPixelFormatType_420YpCbCr8BiPlanarFullRange?1u:2u)<<20));
            stillDiag(68,((pw>>2)&0x3ffu)|(((ph>>2)&0x3ffu)<<10)|
                ((s->preview.format==kCVPixelFormatType_420YpCbCr8BiPlanarFullRange?1u:2u)<<20));
            // Lossless dimensions for 24/48/50 MP configurations.
            stillDiag(207,sw);
            stillDiag(208,sh);
            stillDiag(209,pw);
            stillDiag(210,ph);
#if GN_GRAPH_DIAGNOSTICS && !defined(GN_HOST_TEST)
            traceOutputKeys(34,(NSDictionary *)value);
#endif
            return 0;
        }
        if ([k isEqual:STREAM(StillImageCaptureNow)]) {
            static unsigned triggers,accepted,rejected;
            unsigned n=++triggers;
            BOOL optDict=[value isKindOfClass:NSDictionary.class];
            unsigned optCount=optDict ? (unsigned)MIN([(NSDictionary *)value count],(NSUInteger)63) : 0;
            unsigned kind=7;
            if (!value) kind=1;
            else if (value==NSNull.null) kind=2;
            else if ([value isKindOfClass:NSNumber.class]) kind=3;
            else if ([value isKindOfClass:NSString.class]) kind=4;
            else if ([value isKindOfClass:NSDictionary.class]) kind=5;
            else if ([value isKindOfClass:NSArray.class]) kind=6;
            gn_trace(&s->connection,GN_TRIGGER,!!s->timer | (s->photoEnabled<<1) |
                     (!!s->photoOutput<<2) | (s->pending<<3));
            stillDiag(71,(n&0xffu)|((!!s->timer)<<8)|((!!s->photoEnabled)<<9)|
                ((!!s->photoOutput)<<10)|((!!s->pending)<<11)|((!!optDict)<<12)|
                (optCount<<13)|((kind&7u)<<19));
            if (!s->timer || !s->photoEnabled || !s->photoOutput || s->pending) {
                unsigned r=++rejected;
                stillDiag(64,(accepted&0xffffu)|((r&0xffu)<<16)|((!!s->pending)<<23));
                if (optDict && n<=2) dumpStillOptions(value,n);
                return invalid;
            }
            s->pending=YES;
            unsigned a=++accepted;
            stillDiag(64,(a&0xffffu)|((rejected&0xffu)<<16)|((!!s->pending)<<23));
            if (optDict && n<=2) dumpStillOptions(value,n);
            gn_trace(&s->connection,GN_ACCEPT,1);
            return 0;
        }
        if ([k isEqual:STREAM(VideoOutputHandlers)]) {
            if (value && ![value isKindOfClass:NSDictionary.class]) return invalid;
            NSDictionary *input=value ?: @{};
            NSMutableDictionary *merged=[NSMutableDictionary dictionaryWithDictionary:s->handlers ?: @{}];
            for (NSString *key in @[PRIMARY,STILL]) {
                id dict=input[key];
                if (!dict) continue;
                if (dict==NSNull.null) {
                    [merged removeObjectForKey:key];
                    if ([key isEqual:PRIMARY]) s->output=nil; else s->photoOutput=nil;
                    continue;
                }
                if (![dict isKindOfClass:NSDictionary.class]) return invalid;
                id block=dict[KEY(StreamVideoOutputHandlerKey_PixelBufferHandler)];
                if (block==NSNull.null) block=nil;
                if (block && ![block isKindOfClass:NSClassFromString(@"NSBlock")]) return invalid;
                if (block) merged[key]=[dict copy]; else [merged removeObjectForKey:key];
                if ([key isEqual:PRIMARY]) s->output=[block copy]; else s->photoOutput=[block copy];
            }
            for (id key in input) {
                if (![key isKindOfClass:NSString.class]) return invalid;
                if ([key isEqual:PRIMARY] || [key isEqual:STILL]) continue;
                id dict=input[key];
                if (dict && dict!=NSNull.null && ![dict isKindOfClass:NSDictionary.class]) return invalid;
                if (dict && dict!=NSNull.null) merged[key]=dict;
                else [merged removeObjectForKey:key];
            }
            if (!s->photoOutput) s->pending=NO;
            gn_trace(&s->connection,GN_HANDLER,!!s->output | (!!s->photoOutput<<1));
#if GN_GRAPH_DIAGNOSTICS && !defined(GN_HOST_TEST)
            stillDiag(69,(!!s->output)|((!!s->photoOutput)<<1)|
                (((unsigned)MIN(merged.count,(NSUInteger)31))<<2)|
                (((unsigned)MIN(input.count,(NSUInteger)31))<<8));
            gn_graph_trace(19,!!merged[SECONDARY] | (!!merged[METADATA]<<1) | (merged.count<<8));
            traceOutputKeys(33,input);
#endif
            s->handlers=[merged copy];
            return 0;
        }
        if ([k isEqual:STREAM(VideoOutputsEnabled)]) {
            if (![value isKindOfClass:NSDictionary.class]) return invalid;
            id flag=value[PRIMARY],photo=value[STILL];
            if (flag && ![flag isKindOfClass:NSNumber.class]) return invalid;
            if (photo && ![photo isKindOfClass:NSNumber.class]) return invalid;
            for (id key in value)
                if (![key isKindOfClass:NSString.class] || ![value[key] isKindOfClass:NSNumber.class])
                    return invalid;
            if (flag) s->enabled=[flag boolValue];
            if (photo) s->photoEnabled=[photo boolValue];
            if (!s->photoEnabled) s->pending=NO;
            s->props[k]=[value copy];
            gn_trace(&s->connection,GN_ENABLE,s->enabled | (s->photoEnabled<<1));
#if GN_GRAPH_DIAGNOSTICS && !defined(GN_HOST_TEST)
            stillDiag(70,(!!s->enabled)|((!!s->photoEnabled)<<1)|
                (((unsigned)MIN([(NSDictionary *)value count],(NSUInteger)31))<<2));
            gn_graph_trace(20,[value[SECONDARY] boolValue] | ([value[METADATA] boolValue]<<1) |
                           ([(NSDictionary *)value count]<<8));
#endif
            return 0;
        }
        missing(s,k,YES);
        return unsupported;
    }];
}
static OSStatus processing(CFTypeRef o,CFAllocatorRef a,CFDictionaryRef d,CFTypeRef *out)
{ if (out) *out=NULL; return unsupported; }
static OSStatus attach(CFTypeRef o,CMSampleBufferRef sample,CFDictionaryRef options)
{
    if (!sample) return invalid;
    NXGN5Capture *s=state(o);
    if (!s) return invalid;
    unsigned n=__atomic_add_fetch(&s->attachments,1,__ATOMIC_RELAXED);
    if (n<=3 || !(n%60)) gn_trace(&s->connection,GN_ATTACH,n);
    NSString *metaKey=KEY(SampleBufferAttachmentKey_MetadataDictionary) ?: @"MetadataDictionary";
    // Apple passes the addAttachments options dictionary here, not a set of
    // sample attachments. Carry the metadata dictionary from the delivered
    // image buffer onto the sample buffer when it was not propagated yet.
    if (options) {
        id supplied=((__bridge NSDictionary *)options)[metaKey];
        if (supplied) CMSetAttachment(sample,(__bridge CFStringRef)metaKey,
                                      (__bridge CFTypeRef)supplied,
                                      kCMAttachmentMode_ShouldPropagate);
    }
    CVImageBufferRef image=CMSampleBufferGetImageBuffer(sample);
    if (image && !CMGetAttachment(sample,(__bridge CFStringRef)metaKey,NULL)) {
        CFTypeRef meta=CVBufferCopyAttachment(image,(__bridge CFStringRef)metaKey,NULL);
        if (meta) {
            CMSetAttachment(sample,(__bridge CFStringRef)metaKey,meta,
                            kCMAttachmentMode_ShouldPropagate);
            CFRelease(meta);
        }
    }
#if GN_GRAPH_DIAGNOSTICS && !defined(GN_HOST_TEST)
    extern unsigned gn_sample_metadata_mask(void *);
    if (n<=3 || !(n%60)) gn_graph_trace(130,gn_sample_metadata_mask(sample));
#endif
    return 0;
}
static const GNBase db={1,sizeof(Slot),NULL,invalidate,finalize,NULL,get,set,{0}};
static const GNBase sb={1,sizeof(Slot),NULL,NULL,finalize,NULL,get,set,{0}};
static const GNDevice dc={3,processing,request,relinquish,NULL,{0}};
static const GNStream sc={2,startStream,stopStream,attach,{0}};
static const GNTable dt={0,&db,.device=&dc}, st={0,&sb,.stream=&sc};

bool gn_is_device(CFTypeRef obj)
{
    const GNTable *(*table)(CFTypeRef)=dlsym(RTLD_DEFAULT,"CMBaseObjectGetVTable");
    return obj && table && table(obj)==&dt;
}
bool gn_is_stream(CFTypeRef obj)
{
    const GNTable *(*table)(CFTypeRef)=dlsym(RTLD_DEFAULT,"CMBaseObjectGetVTable");
    return obj && table && table(obj)==&st;
}

static OSStatus makeDevice(CFAllocatorRef allocator,CFTypeRef source,CFTypeRef *out)
{
    if (!out) return invalid;
    *out=NULL;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        createObject=dlsym(RTLD_DEFAULT,"CMDerivedObjectCreate");
        storage=dlsym(RTLD_DEFAULT,"CMBaseObjectGetDerivedStorage");
        deviceID=dlsym(RTLD_DEFAULT,"FigCaptureDeviceGetClassID");
        streamID=dlsym(RTLD_DEFAULT,"FigCaptureStreamGetClassID");
    });
    if (!createObject || !storage || !deviceID || !streamID ||
        !KEY(StreamVideoFormatKey_SensorWidth) || !KEY(StreamVideoFormatKey_SensorHeight) ||
        !KEY(StreamVideoFormatKey_FrontEndScalerOutputWidth) || !KEY(StreamVideoFormatKey_FrontEndScalerOutputHeight) ||
        !KEY(StreamVideoFormatKey_SupportedOutputs) || !KEY(StreamVideoOutputID_PrimaryScaler) ||
        !KEY(StreamVideoOutputHandlerKey_PixelBufferHandler) || !STREAM(FormatDescription) ||
        !STREAM(FormatIndex) || !STREAM(MinimumFrameRate) || !STREAM(MaximumFrameRate) ||
        !STILL || !FORMAT(FormatDescription) || !FORMAT(VideoIsBinned) || !FORMAT(VideoMinFrameRate) ||
        !FORMAT(VideoMaxFrameRate) || !CAP(NativeWidth) || !CAP(NativeHeight) || !CAP(SupportedPixelFormats) ||
        !CAP(MaxDownscaleFactor) || !CAP(MinScaleFactor) || !CAP(MaxScaleFactor) ||
        !CONFIG(Width) || !CONFIG(Height) || !CONFIG(PixelFormat)) return unsupported;
    NXGN5Capture *s=[NXGN5Capture new];
    if (!s) return invalid;
    CFTypeRef device=NULL,stream=NULL;
    OSStatus rc=createObject(allocator,&dt,deviceID(),&device);
    if (rc) return rc;
    *slot(device)=(Slot){CFBridgingRetain(s),NULL};
    rc=createObject(allocator,&st,streamID(),&stream);
    if (rc) { CFRelease(device); return rc; }
    *slot(stream)=(Slot){CFBridgingRetain(s),NULL};
    slot(device)->stream=stream;
    s->streamObject=stream;
    *out=device;
    return 0;
}

OSStatus H6ISPCaptureDeviceCreate(CFAllocatorRef allocator,CFTypeRef source,CFTypeRef *out)
{
    extern void gn_observe_selection(void);
    gn_observe_selection();
    gn_trace(NULL,GN_FACTORY,0);
    OSStatus rc=makeDevice(allocator,source,out);
    gn_trace(NULL,rc ? GN_ERROR : GN_CREATED,rc);
    return rc;
}
