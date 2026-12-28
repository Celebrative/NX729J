#import <Foundation/Foundation.h>
#import "Gn5Provider.h"
#import "Gn5Features.h"
#include <assert.h>
#include <dlfcn.h>
#include <math.h>

#define K(n) (*(CFStringRef *)dlsym(RTLD_DEFAULT,"kFigCapture" #n))

/* Hardware only is simulated. Use the Mac's CoreMedia and CMCapture. */
static NxCamBridge bridge;
static NxCamFrameDesc held;
static BOOL mapped, unavailable=YES, badMapping;
static unsigned releases, closes;
static uint8_t *raw;
static GN3ASettings recorded3a;
static GNFocusCommand recordedFocus;
static unsigned calls3a,callsFocus;
static void checkMetadata(CVPixelBufferRef pixel,unsigned w,unsigned h,double zoom)
{
    CFTypeRef ref=CVBufferCopyAttachment(pixel,K(SampleBufferAttachmentKey_MetadataDictionary),NULL);
    assert(ref);
    NSDictionary *meta=CFBridgingRelease(ref);
    assert([meta isKindOfClass:NSMutableDictionary.class]);
    const double modeW=4080.0, modeH=3060.0;
    double outAspect=(double)w/(double)h, modeAspect=modeW/modeH;
    double baseW=modeW, baseH=modeH;
    if (outAspect>modeAspect) baseH=modeW/outAspect;
    else if (outAspect<modeAspect) baseW=modeH*outAspect;
    double cw=baseW/zoom, ch=baseH/zoom;
    double cx=(modeW-cw)/2.0, cy=(modeH-ch)/2.0;
    NSDictionary *valid=meta[@"ValidBufferRect"];
    assert([valid isKindOfClass:NSDictionary.class]);
    assert([valid[@"X"] doubleValue]==0 && [valid[@"Y"] doubleValue]==0);
    assert([valid[@"Width"] doubleValue]==w && [valid[@"Height"] doubleValue]==h);
    NSDictionary *crop=meta[@"SensorCropRect"];
    assert([crop isKindOfClass:NSDictionary.class]);
    assert(fabs([crop[@"X"] doubleValue]-cx)<0.01 && fabs([crop[@"Y"] doubleValue]-cy)<0.01);
    assert(fabs([crop[@"Width"] doubleValue]-cw)<0.01);
    assert(fabs([crop[@"Height"] doubleValue]-ch)<0.01);
    NSDictionary *total=meta[@"TotalSensorCropRect"];
    assert([total isKindOfClass:NSDictionary.class]);
    assert([total[@"X"] doubleValue]==0 && [total[@"Y"] doubleValue]==0);
    assert([total[@"Width"] doubleValue]==modeW && [total[@"Height"] doubleValue]==modeH);
    NSDictionary *rawValid=meta[@"SensorRawValidBufferRect"];
    assert([rawValid isKindOfClass:NSDictionary.class]);
    assert([rawValid[@"X"] doubleValue]==0 && [rawValid[@"Y"] doubleValue]==0);
    assert([rawValid[@"Width"] doubleValue]==modeW && [rawValid[@"Height"] doubleValue]==modeH);
    for (NSString *name in @[@"SecondaryScalerValidBufferRect",@"IntermediateTapValidBufferRect",
                             @"ProResRawValidBufferRect",@"StillImageRawValidBufferRect"]) {
        NSDictionary *r=meta[name];
        assert([r isKindOfClass:NSDictionary.class]);
        assert([r[@"Width"] doubleValue]==w && [r[@"Height"] doubleValue]==h);
    }
    for (NSString *name in @[@"SecondaryScalerSensorRawValidBufferRect",
                             @"IntermediateTapSensorRawValidBufferRect",
                             @"ProResRawSensorRawValidBufferRect",
                             @"ProResRawTotalSensorCropRect"]) {
        NSDictionary *r=meta[name];
        assert([r isKindOfClass:NSDictionary.class]);
        assert([r[@"Width"] doubleValue]==modeW && [r[@"Height"] doubleValue]==modeH);
    }
    NSDictionary *readout=meta[@"SensorReadoutRect"];
    assert([readout isKindOfClass:NSDictionary.class]);
    assert([readout[@"X"] doubleValue]==0 && [readout[@"Y"] doubleValue]==0);
    assert([readout[@"Width"] doubleValue]==modeW && [readout[@"Height"] doubleValue]==modeH);
    /* FinalCropRect is normalized, as required by
     * FigCaptureMetadataUtilitiesGetFinalCropRect and the preview stitcher. */
    NSDictionary *final=meta[@"FinalCropRect"];
    assert([final isKindOfClass:NSDictionary.class]);
    assert(fabs([final[@"X"] doubleValue]-cx/modeW)<1e-6);
    assert(fabs([final[@"Y"] doubleValue]-cy/modeH)<1e-6);
    assert(fabs([final[@"Width"] doubleValue]-cw/modeW)<1e-6);
    assert(fabs([final[@"Height"] doubleValue]-ch/modeH)<1e-6);
    assert([meta[(__bridge id)K(StreamMetadata_RawSensorWidth)] unsignedIntValue]==4080);
    assert([meta[(__bridge id)K(StreamMetadata_RawSensorHeight)] unsignedIntValue]==3060);
    assert(fabs([meta[(__bridge id)K(StreamMetadata_ZoomFactor)] doubleValue]-zoom)<0.001);
    assert([meta[(__bridge id)K(StreamMetadata_CurrentFrameRate)] unsignedIntValue]==30);
    assert(fabs([meta[(__bridge id)K(StreamMetadata_ScalingFactor)] doubleValue]-4080.0/w)<0.01);
    assert(fabs([meta[(__bridge id)K(StreamMetadata_TotalScalingFromPhysicalSensor)] doubleValue]-8160.0/w)<0.01);
    assert(meta[@"ISPMotionData"]);
    assert([meta[@"AFStatus"] unsignedIntValue]==4);
    assert([meta[@"FocusingMethod"] unsignedIntValue]==1);
    assert([meta[@"FocusNowCommandID"] unsignedIntValue]==7);
}
CFMutableDictionaryRef IOServiceMatching(const char *name)
{ assert(!strcmp(name,"Nx729jGn5Camera")); return NULL; }
mach_port_t IOServiceGetMatchingService(mach_port_t port,CFDictionaryRef name) { return unavailable ? 0 : 1; }
int IOServiceOpen(mach_port_t p,mach_port_t task,unsigned type,mach_port_t *c)
{ *c=2; nx_cam_bridge_init(&bridge); return 0; }
int IOObjectRelease(mach_port_t p) { return 0; }
int IOServiceClose(mach_port_t p) { assert(!mapped && !held.frame_id); ++closes; return 0; }
int IOConnectCallStructMethod(mach_port_t p,unsigned sel,const void *in,size_t n,void *out,size_t *len)
{
    assert(p==2);
    switch (sel) {
    case NX_CAM_SEL_GET_INFO: nx_cam_bridge_info(out); return 0;
    case NX_CAM_SEL_OPEN_SESSION: return nx_cam_bridge_open(&bridge,in);
    case NX_CAM_SEL_CONFIGURE_STREAM: return nx_cam_bridge_configure(&bridge,in);
    case NX_CAM_SEL_START_STREAM: {
        int rc=nx_cam_bridge_start(&bridge);
        if (rc) return rc;
        size_t bytes=bridge.config.bytes_per_line*bridge.config.height;
        raw=malloc(bytes);
        memset(raw,112,bytes);
        return nx_cam_bridge_submit_frame(&bridge,0x10000000,(uint32_t)bytes,555000000,NULL);
    }
    case NX_CAM_SEL_ACQUIRE_FRAME:
        if (nx_cam_bridge_acquire_frame(&bridge,&held)) return (int)0xe00002d8u;
        memcpy(out,&held,sizeof held); return 0;
    case GN_GET_MAPPING:
        assert(!memcmp(in,&held,sizeof held));
        *(GNMapping *)out=(GNMapping){17,held.frame_id,800,32,2153,1662};
        return 0;
    case NX_CAM_SEL_RELEASE_FRAME:
        assert(!mapped && !memcmp(in,&held,sizeof held));
        assert(!nx_cam_bridge_release_frame(&bridge,held.buffer_id,held.frame_id));
        held=(NxCamFrameDesc){0}; ++releases; return 0;
    case GN_SET_3A:
        assert(n==sizeof(GN3ASettings));
        memcpy(&recorded3a,in,sizeof recorded3a);
        ++calls3a;
        return 0;
    case GN_FOCUS:
        assert(n==sizeof(GNFocusCommand));
        memcpy(&recordedFocus,in,sizeof recordedFocus);
        ++callsFocus;
        return 0;
    case NX_CAM_SEL_STOP_STREAM: assert(!held.frame_id); free(raw); return nx_cam_bridge_stop(&bridge);
    case NX_CAM_SEL_CLOSE_SESSION: return nx_cam_bridge_close(&bridge);
    default: abort();
    }
}
int IOConnectMapMemory64(mach_port_t c,unsigned type,mach_port_t task,uint64_t *a,uint64_t *n,unsigned flags)
{
    assert(type==17 && flags==0x1001 && !mapped);
    mapped=YES; *a=(uintptr_t)raw; *n=held.bytes-badMapping; return 0;
}
int IOConnectUnmapMemory64(mach_port_t c,unsigned type,mach_port_t task,uint64_t a)
{ assert(mapped && a==(uintptr_t)raw); mapped=NO; return 0; }

@interface BWFigCaptureDevice : NSObject
- (instancetype)initWithFigCaptureDevice:(CFTypeRef)device deviceID:(NSString *)identifier;
- (NSArray *)copyStreamsWithPortTypes:(NSArray *)ports error:(int *)err;
@end

static void checkRouting(CFTypeRef device)
{
    BWFigCaptureDevice *wrapper=[[NSClassFromString(@"BWFigCaptureDevice") alloc]
        initWithFigCaptureDevice:device deviceID:@"NX729J.GN5.0"];
    assert(wrapper);
    id wide=(__bridge id)K(PortType_BackFacingCamera);
    id ultra=(__bridge id)K(PortType_BackFacingSuperWideCamera);
    int err=0;
    NSArray *direct=[wrapper copyStreamsWithPortTypes:@[wide] error:&err];
    assert(!err && direct.count==1);
    NSArray *retry=[wrapper copyStreamsWithPortTypes:@[ultra] error:&err];
    assert(!err && retry.count==1 && retry.firstObject==direct.firstObject);
    setenv("GN5_FILTER_WIDE","1",1);
    NSArray *filtered=[wrapper copyStreamsWithPortTypes:@[wide] error:&err];
    unsetenv("GN5_FILTER_WIDE");
    assert(!err && filtered.count==1 && filtered.firstObject==direct.firstObject);
    NSArray *pair=[wrapper copyStreamsWithPortTypes:@[wide,ultra] error:&err];
    assert(!pair && err);
    puts("PASS CMCapture wide, ultrawide retry, missing pair rejection");
}
int main(void)
{
    @autoreleasepool {
        assert(dlopen("/System/Library/PrivateFrameworks/CMCapture.framework/CMCapture",RTLD_NOW|RTLD_GLOBAL));
        const GNTable *(*table)(CFTypeRef)=dlsym(RTLD_DEFAULT,"CMBaseObjectGetVTable");
        CFTypeRef device=NULL, array=NULL, formats=NULL;
        assert(table && H6ISPCaptureDeviceCreate(NULL,NULL,&device) && !device);
        unavailable=NO;
        int rc=H6ISPCaptureDeviceCreate(NULL,NULL,&device);
        if (rc) fprintf(stderr,"factory error %d\n",rc);
        assert(!rc && device);
        const GNTable *dt=table(device);
        CFTypeRef info=NULL;
        assert(!dt->base->get(device,K(Property_SupportedPropertiesDictionary),NULL,&info));
        NSDictionary *catalog=CFBridgingRelease(info);
        assert([catalog[(__bridge id)K(DeviceProperty_StreamArray)][(__bridge id)K(PropertyTypeKey)]
                isEqual:(__bridge id)K(PropertyType_Collection)]);
        assert(dt->device->version==3 && !dt->base->get(device,K(DeviceProperty_StreamArray),NULL,&array));
        CFTypeRef stream=CFArrayGetValueAtIndex(array,0);
        const GNTable *st=table(stream);
        assert(!st->base->get(stream,K(StreamProperty_PortType),NULL,&info));
        assert(CFEqual(info,K(PortType_BackFacingCamera)));
        CFRelease(info);
        assert(!st->base->get(stream,K(Property_SupportedPropertiesDictionary),NULL,&info));
        catalog=CFBridgingRelease(info);
        assert([catalog[(__bridge id)K(StreamProperty_VideoOutputHandlers)][(__bridge id)K(PropertyReadWriteStatusKey)]
                isEqual:(__bridge id)K(PropertyReadWriteStatus_ReadWrite)]);
        for (NSString *name in catalog) {
            if ([catalog[name][(__bridge id)K(PropertyReadWriteStatusKey)]
                isEqual:(__bridge id)K(PropertyReadWriteStatus_WriteOnly)]) continue;
            assert(!st->base->get(stream,(__bridge CFStringRef)name,NULL,&info) && info);
            CFRelease(info);
        }
        assert(st->stream->version==2 && !st->base->get(stream,K(StreamProperty_SupportedFormatsArray),NULL,&formats));
        assert(CFArrayGetCount(formats)==3);
        NSDictionary *fmt60=((__bridge NSArray *)formats)[2];
        assert([fmt60[(__bridge id)K(StreamVideoFormatKey_SensorWidth)] unsignedIntValue]==4080 &&
               [fmt60[(__bridge id)K(StreamVideoFormatKey_SensorHeight)] unsignedIntValue]==3060 &&
               [fmt60[(__bridge id)*(CFStringRef *)dlsym(RTLD_DEFAULT,"kFigSupportedFormat_VideoIsBinned")] boolValue] &&
               [fmt60[(__bridge id)K(StreamProperty_MaximumFrameRate)] unsignedIntValue]==60 &&
               [fmt60[(__bridge id)K(StreamProperty_MinimumFrameRate)] unsignedIntValue]==30);
        for (NSDictionary *fmt in (__bridge NSArray *)formats) {
            NSArray *hr=fmt[@"HighResStillImageDimensions"];
            assert([hr isKindOfClass:NSArray.class] && hr.count==3);
            assert([hr[0][@"Width"] unsignedIntValue]==4032 && [hr[0][@"Height"] unsignedIntValue]==3024);
            assert([hr[1][@"Width"] unsignedIntValue]==5712 && [hr[1][@"Height"] unsignedIntValue]==4284);
            assert([hr[1][@"Flavor"] unsignedIntValue]==1);
            assert([hr[2][@"Width"] unsignedIntValue]==8064 && [hr[2][@"Height"] unsignedIntValue]==6048);
            assert([hr[2][@"Flavor"] unsignedIntValue]==2);
            assert([hr[2][@"MaxUpscalingWidth"] unsignedIntValue]==4080 &&
                   [hr[2][@"MaxUpscalingHeight"] unsignedIntValue]==3060);
            assert([fmt[@"HighResStillImageWidth"] unsignedIntValue]==8064);
            assert([fmt[@"HighResStillImageHeight"] unsignedIntValue]==6048);
        }
        const char *path=getenv("GN5_D93_SESSION");
        if (path) {
            NSURL *url=[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
            NSDictionary *session=[NSDictionary dictionaryWithContentsOfURL:url];
            NSArray *devices=session[@"AVCaptureDevices"];
            assert(devices.count==1);
            NSDictionary *device=devices[0];
            assert([device[@"hasAutoFocus"] boolValue]);
            assert([device[@"ContinuousAutoFocusWindowWidthOverride"] doubleValue]==0.55);
            assert([device[@"ContinuousAutoFocusWindowHeightOverride"] doubleValue]==0.44);
            assert([device[@"FocusCenterWindowSize"] doubleValue]==0.36);
            assert([device[@"FocusPointOfInterestWindowSize"] doubleValue]==0.25);
            assert([device[@"ExposureCenterWindowSize"] doubleValue]==0.9);
            assert([device[@"ExposurePointOfInterestWindowSize"] doubleValue]==0.35);
            NSDictionary *profile=device[@"MultiStream"];
            for (NSDictionary *mode in [profile[@"FigCaptureStreamFormats"] allValues])
                assert([mode[@"AutoFocusSystem"] unsignedIntValue]==1);
            for (NSString *name in profile[@"AVCaptureDeviceFormats"]) {
                if ([name isEqual:@"Common"]) continue;
                NSDictionary *av=profile[@"AVCaptureDeviceFormats"][name];
                NSDictionary *mode=profile[@"FigCaptureStreamFormats"][av[@"CaptureStreamFormat"]];
                unsigned matches=0;
                for (NSDictionary *fmt in (__bridge NSArray *)formats) {
                    if ([mode[@"SensorWidth"] isEqual:fmt[(__bridge id)K(StreamVideoFormatKey_SensorWidth)]] &&
                        [mode[@"SensorHeight"] isEqual:fmt[(__bridge id)K(StreamVideoFormatKey_SensorHeight)]] &&
                        [mode[@"Binned"] isEqual:fmt[(__bridge id)*(CFStringRef *)dlsym(RTLD_DEFAULT,"kFigSupportedFormat_VideoIsBinned")]] &&
                        [mode[@"MaxFrameRate"] isEqual:fmt[(__bridge id)K(StreamProperty_MaximumFrameRate)]]) ++matches;
                }
                assert(matches==1);
            }
            NSDictionary *presets=profile[@"AVCaptureSessionPresets"];
            NSDictionary *high60=presets[@"AVCaptureSessionPresetHigh60"];
            assert([high60[@"DeviceFormat"] isEqual:@"1080p60"] &&
                   [high60[@"MinFrameRate"] unsignedIntValue]==60 &&
                   [high60[@"MaxFrameRate"] unsignedIntValue]==60);
            NSDictionary *dev60=profile[@"AVCaptureDeviceFormats"][@"1080p60"];
            assert([dev60[@"Width"] unsignedIntValue]==1920 &&
                   [dev60[@"Height"] unsignedIntValue]==1080 &&
                   [dev60[@"CaptureStreamFormat"] isEqual:@"Video60"]);
            NSDictionary *dev30=profile[@"AVCaptureDeviceFormats"][@"1080p30"];
            assert([dev30[@"Width"] unsignedIntValue]==1920 &&
                   [dev30[@"Height"] unsignedIntValue]==1080 &&
                   [dev30[@"CaptureStreamFormat"] isEqual:@"Video60"]);
            NSDictionary *stream60=profile[@"FigCaptureStreamFormats"][@"Video60"];
            assert([stream60[@"SensorWidth"] unsignedIntValue]==4080 &&
                   [stream60[@"SensorHeight"] unsignedIntValue]==3060 &&
                   [stream60[@"FESWidth"] unsignedIntValue]==1920 &&
                   [stream60[@"FESHeight"] unsignedIntValue]==1080 &&
                   [stream60[@"MaxFrameRate"] unsignedIntValue]==60 &&
                   [stream60[@"AutoFocusSystem"] unsignedIntValue]==1);
            puts("PASS D93 single-camera profile, unique GN5 mode per output, 1080p60 preset, focus/exposure ROI attributes");
        }
        NSDictionary *outputs=((__bridge NSArray *)formats)[0][(__bridge id)K(StreamVideoFormatKey_SupportedOutputs)];
        assert(outputs[(__bridge id)K(StreamVideoOutputID_StillImage)]);
#if !GN_FULL_CAPABILITIES
        assert(outputs.count==2);
        const unsigned pw=1488,ph=1116,sw=4080,sh=3060;
        const OSType requested=0,expected=kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
#else
        const unsigned pw=1280,ph=720,sw=4032,sh=3024;
        const OSType requested=kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,expected=requested;
#endif
        CFRelease(formats);
        assert(st->stream->start(stream)!=0);
        assert(!dt->device->request(device,array,NULL));
        assert(dt->device->request(device,array,NULL));
        assert(st->base->set(stream,K(StreamProperty_FormatIndex),(__bridge CFTypeRef)@3));
        assert(!st->base->set(stream,K(StreamProperty_FormatIndex),(__bridge CFTypeRef)@2));
        CFTypeRef desc=NULL;
        assert(!st->base->get(stream,K(StreamProperty_FormatDescription),NULL,&desc));
        assert(CMVideoFormatDescriptionGetDimensions(desc).width==4080 &&
               CMVideoFormatDescriptionGetDimensions(desc).height==3060);
        CFRelease(desc);
        assert(!st->base->get(stream,K(StreamProperty_MaximumFrameRate),NULL,&info));
        assert([(__bridge NSNumber *)info unsignedIntValue]==60); CFRelease(info);
        assert(!st->base->get(stream,K(StreamProperty_MinimumFrameRate),NULL,&info));
        assert([(__bridge NSNumber *)info unsignedIntValue]==30); CFRelease(info);
        NSDictionary *cfg60=@{(__bridge id)K(StreamVideoOutputID_StillImage):@{
            (__bridge id)K(StreamVideoOutputConfigurationKey_Width):@1920,
            (__bridge id)K(StreamVideoOutputConfigurationKey_Height):@1080},
            (__bridge id)K(StreamVideoOutputID_PrimaryScaler):@{
            (__bridge id)K(StreamVideoOutputConfigurationKey_Width):@1920,
            (__bridge id)K(StreamVideoOutputConfigurationKey_Height):@1080,
            (__bridge id)K(StreamVideoOutputConfigurationKey_PixelFormat):@0}};
        assert(!st->base->set(stream,K(StreamProperty_VideoOutputConfigurations),(__bridge CFTypeRef)cfg60));
        assert(!st->base->get(stream,K(StreamProperty_VideoOutputConfigurations),NULL,&info));
        NSDictionary *read60=CFBridgingRelease(info);
        assert([read60[(__bridge id)K(StreamVideoOutputID_PrimaryScaler)]
            [(__bridge id)K(StreamVideoOutputConfigurationKey_Width)] unsignedIntValue]==1920 &&
               [read60[(__bridge id)K(StreamVideoOutputID_PrimaryScaler)]
            [(__bridge id)K(StreamVideoOutputConfigurationKey_Height)] unsignedIntValue]==1080);
        assert(!st->base->set(stream,K(StreamProperty_MaximumFrameRate),(__bridge CFTypeRef)@30));
        assert(!st->base->get(stream,K(StreamProperty_MaximumFrameRate),NULL,&info));
        assert([(__bridge NSNumber *)info unsignedIntValue]==30); CFRelease(info);
        assert(!st->base->get(stream,K(StreamProperty_MinimumFrameRate),NULL,&info));
        assert([(__bridge NSNumber *)info unsignedIntValue]==30); CFRelease(info);
        assert(!st->base->set(stream,K(StreamProperty_MinimumFrameRate),(__bridge CFTypeRef)@60));
        assert(!st->base->set(stream,K(StreamProperty_MaximumFrameRate),(__bridge CFTypeRef)@60));
        assert(!st->base->set(stream,K(StreamProperty_FormatIndex),(__bridge CFTypeRef)@1));
        assert(!st->base->get(stream,K(StreamProperty_FormatDescription),NULL,&desc));
        assert(CMVideoFormatDescriptionGetDimensions(desc).width==8160);
        CFRelease(desc);
        assert(!st->base->set(stream,K(StreamProperty_FormatIndex),(__bridge CFTypeRef)@0));
        assert(st->base->set(stream,K(StreamProperty_ZoomFactor),(__bridge CFTypeRef)@3));
        assert(!st->base->set(stream,K(StreamProperty_ZoomFactor),(__bridge CFTypeRef)@2));
#if !GN_FULL_CAPABILITIES
        // CameraUI can request advertised 24/48/50 MP still dimensions while
        // previewing on the 4080x3060 format. Synthetic mode renders them
        // directly; physical mode selects the GN5 full-resolution readout.
        static const unsigned highRes[][2]={{5712,4284},{8160,6120},{8064,6048},{4032,3024}};
        for (unsigned i=0;i<sizeof highRes/sizeof highRes[0];++i) {
            NSDictionary *hc=@{(__bridge id)K(StreamVideoOutputID_StillImage):@{
                (__bridge id)K(StreamVideoOutputConfigurationKey_Width):@(highRes[i][0]),
                (__bridge id)K(StreamVideoOutputConfigurationKey_Height):@(highRes[i][1])},
                (__bridge id)K(StreamVideoOutputID_PrimaryScaler):@{
                (__bridge id)K(StreamVideoOutputConfigurationKey_Width):@(pw),
                (__bridge id)K(StreamVideoOutputConfigurationKey_Height):@(ph),
                (__bridge id)K(StreamVideoOutputConfigurationKey_PixelFormat):@(requested)}};
            assert(!st->base->set(stream,K(StreamProperty_VideoOutputConfigurations),(__bridge CFTypeRef)hc));
            CFTypeRef hinfo=NULL;
            assert(!st->base->get(stream,K(StreamProperty_VideoOutputConfigurations),NULL,&hinfo) && hinfo);
            NSDictionary *hread=CFBridgingRelease(hinfo);
            assert([hread[(__bridge id)K(StreamVideoOutputID_StillImage)]
                [(__bridge id)K(StreamVideoOutputConfigurationKey_Width)] unsignedIntValue]==highRes[i][0]);
            assert([hread[(__bridge id)K(StreamVideoOutputID_StillImage)]
                [(__bridge id)K(StreamVideoOutputConfigurationKey_Height)] unsignedIntValue]==highRes[i][1]);
        }
#endif
        dispatch_semaphore_t done=dispatch_semaphore_create(0);
        __block unsigned photos=0;
        NxGn5Output shot=^(CVPixelBufferRef pixel,CMTime time) {
#if GN_SYNTHETIC_FRAME_SOURCE
            assert(releases==0 && CMTIME_IS_NUMERIC(time));
#else
            assert(releases==2 && !mapped && !held.frame_id && time.value==600000000);
#endif
            assert(CVPixelBufferGetIOSurface(pixel) && CVPixelBufferGetWidth(pixel)==sw);
            assert(CVPixelBufferGetHeight(pixel)==sh && !photos);
            checkMetadata(pixel,sw,sh,2.0);
            photos++;
            assert(!st->base->set(stream,K(StreamProperty_VideoOutputsEnabled),
                (__bridge CFTypeRef)@{(__bridge id)K(StreamVideoOutputID_PrimaryScaler):@YES}));
        };
        NxGn5Output callback=^(CVPixelBufferRef pixel,CMTime time) {
            assert(!mapped && !held.frame_id && CVPixelBufferGetIOSurface(pixel));
            assert(CVPixelBufferGetWidth(pixel)==pw && CVPixelBufferGetHeight(pixel)==ph);
            assert(CVPixelBufferGetPixelFormatType(pixel)==expected);
            checkMetadata(pixel,pw,ph,2.0);
#if GN_SYNTHETIC_FRAME_SOURCE
            assert(CVBufferHasAttachment(pixel,kCVImageBufferYCbCrMatrixKey));
            assert(CVBufferHasAttachment(pixel,K(SampleBufferAttachmentKey_MetadataDictionary)));
            assert(!releases && CMTIME_IS_NUMERIC(time));
            if (!photos) {
                assert(!CVPixelBufferLockBaseAddress(pixel,kCVPixelBufferLock_ReadOnly));
                uint8_t *row=CVPixelBufferGetBaseAddressOfPlane(pixel,0);
                row+=100*CVPixelBufferGetBytesPerRowOfPlane(pixel,0);
                assert(row[0]==255 && row[pw-1]==0);
                CVPixelBufferUnlockBaseAddress(pixel,kCVPixelBufferLock_ReadOnly);
#else
            if (releases==1) {
                assert(time.value==555000000 && !photos);
#endif
                assert(!st->base->set(stream,K(StreamProperty_VideoOutputsEnabled),
                    (__bridge CFTypeRef)@{(__bridge id)K(StreamVideoOutputID_PrimaryScaler):@NO}));
                assert(!st->base->set(stream,K(StreamProperty_StillImageCaptureNow),(__bridge CFTypeRef)@{}));
                assert(st->base->set(stream,K(StreamProperty_StillImageCaptureNow),(__bridge CFTypeRef)@{}));
#if !GN_SYNTHETIC_FRAME_SOURCE
                assert(!nx_cam_bridge_submit_frame(&bridge,0x10000000,
                    bridge.config.bytes_per_line*bridge.config.height,600000000,NULL));
#endif
                return;
            }
            assert(photos==1);
#if !GN_SYNTHETIC_FRAME_SOURCE
            assert(releases==2 && time.value==600000000);
#endif
            assert(!st->stream->stop(stream));
            dispatch_semaphore_signal(done);
        };
        NSDictionary *handlers=@{(__bridge id)K(StreamVideoOutputID_PrimaryScaler):
            @{(__bridge id)K(StreamVideoOutputHandlerKey_PixelBufferHandler):callback},
            (__bridge id)K(StreamVideoOutputID_StillImage):
            @{(__bridge id)K(StreamVideoOutputHandlerKey_PixelBufferHandler):shot}};
        NSDictionary *config=@{(__bridge id)K(StreamVideoOutputID_StillImage):@{
            (__bridge id)K(StreamVideoOutputConfigurationKey_Width):@(sw),
            (__bridge id)K(StreamVideoOutputConfigurationKey_Height):@(sh)},
            (__bridge id)K(StreamVideoOutputID_PrimaryScaler):@{
            (__bridge id)K(StreamVideoOutputConfigurationKey_Width):@(pw),
            (__bridge id)K(StreamVideoOutputConfigurationKey_Height):@(ph),
            (__bridge id)K(StreamVideoOutputConfigurationKey_PixelFormat):@(requested)}};
        assert(!st->base->set(stream,K(StreamProperty_VideoOutputConfigurations),(__bridge CFTypeRef)config));
        assert(!st->base->get(stream,K(StreamProperty_VideoOutputConfigurations),NULL,&info));
        NSDictionary *readback=CFBridgingRelease(info);
        assert([readback[(__bridge id)K(StreamVideoOutputID_PrimaryScaler)]
            [(__bridge id)K(StreamVideoOutputConfigurationKey_PixelFormat)] unsignedIntValue]==expected);
        assert(!st->base->set(stream,K(StreamProperty_VideoOutputHandlers),(__bridge CFTypeRef)handlers));
        {
            id bias512=[NSNumber numberWithInt:512];
            assert(!st->base->set(stream,
                CFSTR("ExposureBias"),(__bridge CFTypeRef)bias512));
            assert(!st->base->set(stream,
                CFSTR("ExposureBias"),(__bridge CFTypeRef)[NSNumber numberWithInt:128]));
            NSDictionary *ae=@{@"AEWindowParams":@[
                @{@"hStart":@200,@"vStart":@100,@"width":@200,@"height":@200}]};
            assert(!st->base->set(stream,
                CFSTR("AEWindowParams"),(__bridge CFTypeRef)ae));
            assert(!st->base->set(stream,
                CFSTR("LockAENow"),(__bridge CFTypeRef)@YES));
            assert(!st->base->set(stream,
                CFSTR("UnlockAENow"),(__bridge CFTypeRef)@YES));
            assert(!st->base->set(stream,
                CFSTR("AutoFocusMode"),(__bridge CFTypeRef)@"AutoFocusModeMatrix"));
            assert(!st->base->set(stream,
                CFSTR("MatrixFocusParams"),(__bridge CFTypeRef)@{}));
            assert(!st->base->set(stream,
                CFSTR("AFSearchPositions"),(__bridge CFTypeRef)@[]));
            NSDictionary *af=@{@"AFWindowParams":@[
                @{@"hStart":@400,@"vStart":@200,@"width":@200,@"height":@200}]};
            assert(!st->base->set(stream,
                CFSTR("AFWindowParams"),(__bridge CFTypeRef)af));
            assert(!st->base->set(stream,
                CFSTR("FocusNow"),(__bridge CFTypeRef)@{@"CommandID":@7}));
            assert(!st->base->set(stream,
                CFSTR("ContinuousAutoFocusNow"),(__bridge CFTypeRef)@YES));
            assert(!st->base->set(stream,
                CFSTR("LockAFNow"),(__bridge CFTypeRef)@YES));
            CFTypeRef stored=NULL;
            assert(!st->base->get(stream,CFSTR("ExposureBias"),NULL,&stored) &&
                   CFEqual(stored,(__bridge CFTypeRef)[NSNumber numberWithInt:128]));
            CFRelease(stored);
        }
        assert(!st->stream->start(stream));
#if !GN_SYNTHETIC_FRAME_SOURCE
        assert(calls3a==1 && recorded3a.ev_thirds==-3 &&
               recorded3a.x==300 && recorded3a.y==200 && recorded3a.ae_lock==0);
        assert(callsFocus==1 && recordedFocus.op==GN_FOCUS_LOCK &&
               recordedFocus.x==500 && recordedFocus.y==300);
#endif
        assert(!dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,30*NSEC_PER_SEC)));
#if GN_SYNTHETIC_FRAME_SOURCE && !GN_FULL_CAPABILITIES
        for (unsigned i=0;i<5;i++) {
            photos=0;
            assert(!st->stream->start(stream));
            assert(!dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,5*NSEC_PER_SEC)));
            assert(photos==1);
        }
#endif
        assert(!dt->device->relinquish(device,array,NULL));
        assert(!dt->base->invalidate(device));
        CFRelease(device);
        assert(st->stream->start(stream) && closes==1);
        CFRelease(array);
#if !GN_FULL_CAPABILITIES
#if GN_SYNTHETIC_FRAME_SOURCE
        assert(!releases && !mapped);
        puts("PASS isolated 1488x1116 bars, default format readback, metadata and 4080x3060 still");
#else
        assert(releases==2 && !mapped && !held.frame_id);
        puts("PASS isolated physical-path fixture, metadata and 4080x3060 still");
#endif
#elif GN_HARDWARE_PROBE
        extern int gn_probe_frame(void);
        int probe=gn_probe_frame();
        assert((probe>>24)==9 && releases==1 && !mapped && !held.frame_id);
        puts("PASS independent color bars, still callback and simulated RAW10 descriptor probe");
#else
        GNConnection c={0};
        NxCamStreamConfig cfg=bridge.config;
        NxGn5Burst plan;
        assert(!nx_gn5_plan(NX_GN5_PREVIEW,800,32,&plan));
        cfg=plan.stream;
        assert(!gn_connect(&c) && !gn_start(&c,cfg));
        badMapping=YES;
        uint64_t last=0;
        GNSize size={1280,720,kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange};
        assert(gn_pull(&c,cfg,&last,size,(GNSize){0},^(CVPixelBufferRef p,CVPixelBufferRef s,CMTime t){ abort(); })
               && !last && releases==3 && !mapped);
        gn_disconnect(&c);
        puts("PASS simulated RAW10 short mapping rejection");
#endif
        assert(!H6ISPCaptureDeviceCreate(NULL,NULL,&device));
        checkRouting(device);
        CFRelease(device);
        printf("PASS %ux%u preview, %ux%u still, duplicate trigger rejection, reentrant stop and invalidation\n",pw,ph,sw,sh);
    }
}
