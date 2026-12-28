// SPDX-License-Identifier: GPL-2.0-only
// 24A446 BWFigCaptureDevice. Preserve init/copy ownership under MRC and
// Retry a missing single rear port only on our GN5 device.
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <math.h>
#include <sys/sysctl.h>
#include "Gn5Mapping.h"
#include "Gn5Features.h"

#if !defined(GN_HOST_TEST)
extern CFMutableDictionaryRef IOServiceMatching(const char *);
extern unsigned IOServiceGetMatchingService(unsigned,CFMutableDictionaryRef);
extern int IOObjectRelease(unsigned);
#endif

#ifdef GN_HOST_TEST
#define gn_trace(c,s,v) ((void)0)
#else
extern void gn_trace(void *,uint32_t,int);
#endif
extern bool gn_is_device(CFTypeRef);
extern bool gn_is_stream(CFTypeRef);
extern void gn_probe_once(void);
static char gnDevice;
@protocol GNStreamPort
- (NSString *)portType;
@end
static id gnIvar(id obj,const char *name)
{
    Ivar iv=class_getInstanceVariable(object_getClass(obj),name);
    if (!iv) return nil;
    id value=nil;
    memcpy(&value,(const char *)(__bridge void *)obj+ivar_getOffset(iv),sizeof value);
    return value;
}
__attribute__((unused)) static unsigned gnByteIvar(id obj,const char *name)
{
    Ivar iv=class_getInstanceVariable(object_getClass(obj),name);
    if (!iv || !strchr("Bc",ivar_getTypeEncoding(iv)[0])) return 0;
    unsigned char value=0;
    memcpy(&value,(const char *)(__bridge void *)obj+ivar_getOffset(iv),1);
    return value;
}
__attribute__((unused)) static int gnIntIvar(id obj,const char *name)
{
    Ivar iv=class_getInstanceVariable(object_getClass(obj),name);
    if (!iv || ivar_getTypeEncoding(iv)[0]!='i') return 0;
    int value=0;
    memcpy(&value,(const char *)(__bridge void *)obj+ivar_getOffset(iv),sizeof value);
    return value;
}
static BOOL gnAddMissingStream(id device,id wrapper,NSString *port)
{
    Ivar iv=class_getInstanceVariable(object_getClass(device),"_streamsByPortType");
    Ivar ai=class_getInstanceVariable(object_getClass(device),"_streams");
    if (!iv || !port) return NO;
    id dict=gnIvar(device,"_streamsByPortType");
    NSMutableDictionary *fixed=[[NSMutableDictionary alloc] initWithDictionary:
        [dict isKindOfClass:NSDictionary.class] ? dict : @{}];
    [fixed setObject:wrapper forKey:port];
    object_setIvarWithStrongDefault(device,iv,fixed);
    [fixed release];
    if (ai) {
        id array=gnIvar(device,"_streams");
        if ([array isKindOfClass:NSArray.class] && ![array containsObject:wrapper]) {
            NSMutableArray *streams=[[NSMutableArray alloc] initWithArray:array];
            [streams addObject:wrapper];
            object_setIvarWithStrongDefault(device,ai,streams);
            [streams release];
        }
    }
    id mapper=gnIvar(device,"_streamsMapper");
    if (mapper) {
        Ivar bi=class_getInstanceVariable(object_getClass(mapper),"_bwFigCaptureStreams");
        Ivar fi=class_getInstanceVariable(object_getClass(mapper),"_figCaptureStreams");
        id bw=gnIvar(mapper,"_bwFigCaptureStreams"),figs=gnIvar(mapper,"_figCaptureStreams");
        id fig=gnIvar(wrapper,"_stream");
        if (bi && [bw isKindOfClass:NSArray.class] && ![bw containsObject:wrapper]) {
            NSMutableArray *a=[[NSMutableArray alloc] initWithArray:bw];
            [a addObject:wrapper];
            object_setIvarWithStrongDefault(mapper,bi,a);
            [a release];
        }
        if (fi && fig && [figs isKindOfClass:NSArray.class] && ![figs containsObject:fig]) {
            NSMutableArray *a=[[NSMutableArray alloc] initWithArray:figs];
            [a addObject:fig];
            object_setIvarWithStrongDefault(mapper,fi,a);
            [a release];
        }
    }
    return YES;
}

// 24A446 creates the wrapper at 1b041bf84 before filtering rear ports
// at 1b041c108. Keep that exact wrapper, never construct a second stream.
static _Thread_local id *collect;
static id (*originalStream)(id,SEL,CFTypeRef,id,int *);
static id observeStream(id self,SEL cmd,CFTypeRef raw,id identifier,int *err)
{
    bool ours=collect && gn_is_stream(raw);
    id stream=originalStream(self,cmd,raw,identifier,err);
    if (ours && stream && !*collect) *collect=[stream retain];
    return stream;
}

// 24A446 _fcsbp_plistCreateAndPreprocess reads the model dictionary before
// opening the streams. Supply only the board's physical camera and modes.
// This profile mirrors iPhone17,1/D93; select that platform before CMCapture's
// source format parser consults FigCapturePlatformIdentifier for HEVC/HEIF.
static void forcePlatform(void)
{
#ifndef GN_HOST_TEST
    static dispatch_once_t once;
    dispatch_once(&once,^{
        void (*reconfigure)(unsigned,unsigned)=
            dlsym(RTLD_DEFAULT,"FigCapturePlatformReconfigure");
        int (*identifier)(void)=dlsym(RTLD_DEFAULT,"FigCapturePlatformIdentifier");
        int (*variant)(void)=dlsym(RTLD_DEFAULT,"FigCapturePlatformGetVariant");
        int platform=-1, revision=-1;
        if (reconfigure) {
            reconfigure(11,5);
            if (identifier) platform=identifier();
            if (variant) revision=variant();
        }
        unsigned result=0x47000000u | ((unsigned)(platform&0xff)<<8) |
            (unsigned)(revision&0xff);
        if (reconfigure && platform==11 && revision==5) result|=1u<<16;
        gn_trace(NULL,GN_CREATED,(int)result);
    });
#endif
}
static id (*readDictionary)(id,SEL,NSURL *);
static id readSession(id cls,SEL cmd,NSURL *url)
{
    bool ours=url.isFileURL &&
        [url.path hasSuffix:@"/CMCapture.framework/D93/AVCaptureSession.plist"];
    if (ours) forcePlatform();
    NSDictionary *stock=readDictionary(cls,cmd,url);
    if (!stock || !ours) return stock;
    NSDictionary *rear=[stock[@"AVCaptureDevices"] firstObject];
    if (![rear[@"uniqueName"] isEqual:@"Back Camera"] || !rear[@"MultiStream"]) return stock;
    // GN5 focus is contrast based (Nx729jGn5Focus.c), matching
    // AVCaptureAutoFocusSystemContrastDetection.  Without this key the active
    // format reports autoFocusSystem=None.
    NSDictionary *streams=@{
        @"Photo":@{@"SensorWidth":@4080,@"SensorHeight":@3060,@"MaxFrameRate":@30,@"Binned":@YES,
                   @"FES":@YES,@"FESWidth":@4080,@"FESHeight":@3060,@"AutoFocusSystem":@1},
        @"Full":@{@"SensorWidth":@8160,@"SensorHeight":@6120,@"MaxFrameRate":@24,@"Binned":@NO,
                  @"FES":@YES,@"FESWidth":@8160,@"FESHeight":@6120,@"AutoFocusSystem":@1},
        @"Video60":@{@"SensorWidth":@4080,@"SensorHeight":@3060,@"MaxFrameRate":@60,@"Binned":@YES,
                     @"FES":@YES,@"FESWidth":@1920,@"FESHeight":@1080,@"AutoFocusSystem":@1}};
    NSArray *highRes=@[
        @{@"Width":@4032,@"Height":@3024,
          @"DeferredPhotoProxyWidth":@4032,@"DeferredPhotoProxyHeight":@3024},
        @{@"Width":@5712,@"Height":@4284,@"Flavor":@1,
          @"DeferredPhotoProxyWidth":@4032,@"DeferredPhotoProxyHeight":@3024},
        // CameraUI 24A446 hardcodes the highest photo-resolution button as
        // 8064x6048 (48 MP) and refuses to set maxPhotoDimensions unless that
        // exact NSValue is in supportedMaxPhotoDimensionsPrivate. Keep the
        // stock D93 Flavor 2 dimensions so the 48 MP button reaches the
        // provider; a 50 MP 8160x6120 request needs a CameraUI-side change.
        @{@"Width":@8064,@"Height":@6048,@"Flavor":@2,
          @"MaxUpscalingWidth":@4080,@"MaxUpscalingHeight":@3060,
          @"DeferredPhotoProxyWidth":@4032,@"DeferredPhotoProxyHeight":@3024}];
    NSDictionary *formats=@{
        @"Common":@{@"PixelFormatType":@"420f"},
        @"12MP":@{@"Width":@4080,@"Height":@3060,@"CaptureStreamFormat":@"Photo",
                  @"HighResStillImageDimensions":highRes,
                  @"InternalDemosaicedRawPixelFormat":@"hf20",
                  @"SupportedDemosaicedRawPixelFormat":@"l64r"},
        @"1080p30":@{@"Width":@1920,@"Height":@1080,@"CaptureStreamFormat":@"Video60"},
        @"1080p60":@{@"Width":@1920,@"Height":@1080,@"CaptureStreamFormat":@"Video60"},
        @"1440x1080":@{@"Width":@1440,@"Height":@1080,@"CaptureStreamFormat":@"Photo"},
        @"720p30":@{@"Width":@1280,@"Height":@720,@"CaptureStreamFormat":@"Photo"}};
    NSDictionary *presets=@{
        @"AVCaptureSessionPresetPhoto":@{@"DeviceFormat":@"12MP",@"MinFrameRate":@30,@"MaxFrameRate":@30},
        @"AVCaptureSessionPresetHigh":@"AVCaptureSessionPreset1920x1080",
        @"AVCaptureSessionPreset1920x1080":@{@"DeviceFormat":@"1080p30",@"MaxFrameRate":@30},
        @"AVCaptureSessionPresetHigh60":@{@"DeviceFormat":@"1080p60",@"MinFrameRate":@60,@"MaxFrameRate":@60},
        @"AVCaptureSessionPreset1280x720":@{@"DeviceFormat":@"720p30",@"MaxFrameRate":@30}};
    NSMutableDictionary *device=[NSMutableDictionary dictionaryWithDictionary:@{
        @"uniqueName":rear[@"uniqueName"],@"mediaType":@"vide",
        @"hasTorch":@YES,@"hasFlash":@NO,@"hasAutoFocus":@YES,
        @"MultiStream":@{@"FigCaptureStreamFormats":streams,@"AVCaptureDeviceFormats":formats,
                         @"AVCaptureSessionPresets":presets}}];
    // 24A446 maps these D93 device keys into FigCaptureSourceAttributes'
    // default focus/exposure ROI window sizes.  AVFCapture converts tap points
    // into focusRectOfInterest/exposureRectOfInterest using those sizes; when
    // they are absent the generated rect is zero-sized, so the focus/exposure
    // tap ROI never reaches the stream with a valid window.
    for (NSString *key in @[@"ContinuousAutoFocusWindowWidthOverride",
                            @"ContinuousAutoFocusWindowHeightOverride",
                            @"FocusCenterWindowSize",@"FocusPointOfInterestWindowSize",
                            @"ExposureCenterWindowSize",@"ExposurePointOfInterestWindowSize"]) {
        if (rear[key]) device[key]=rear[key];
    }
    NSMutableDictionary *profile=[[stock mutableCopy] autorelease];
    profile[@"AVCaptureDevices"]=@[device];
    profile[@"AVCaptureDeviceCommonSettings"]=@{};
    gn_trace(NULL,GN_CREATED,9);
    return profile;
}

__attribute__((constructor)) static void installSession(void)
{
#ifndef GN_HOST_TEST
    if (strcmp(getprogname(),"cameracaptured")) return;
#endif
    Method m=class_getClassMethod(objc_getClass("NSDictionary"),sel_registerName("dictionaryWithContentsOfURL:"));
    if (!m) return;
    readDictionary=(__typeof__(readDictionary))method_getImplementation(m);
    method_setImplementation(m,(IMP)readSession);
}
static id (*originalInit)(id,SEL,CFTypeRef,id);
static id (*originalCopy)(id,SEL,NSArray *,int *);

static id observeInit(id self,SEL cmd,CFTypeRef device,id identifier)
{
    gn_trace(NULL,GN_DEVICE_INIT,1);
    bool ours=gn_is_device(device);
    id wrapper=nil;
    id *previous=collect;
    collect=ours ? &wrapper : NULL;
    id result=nil;
    @try {
        result=originalInit(self,cmd,device,identifier);
        if (result && ours)
            objc_setAssociatedObject(result,&gnDevice,wrapper ?: @YES,OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    } @finally {
        collect=previous;
        [wrapper release];
    }
    gn_trace(NULL,GN_DEVICE_INIT,result ? 2 : 3);
    return result;
}

static id observeCopy(id self,SEL cmd,NSArray *ports,int *error)
{
    id wrapper=objc_getAssociatedObject(self,&gnDevice);
    if (!wrapper) return originalCopy(self,cmd,ports,error);
    static const char *const keys[]={
        "kFigCapturePortType_BackFacingCamera","kFigCapturePortType_BackFacingSuperWideCamera",
        "kFigCapturePortType_BackFacingTelephotoCamera","kFigCapturePortType_BackFacingSparseTimeOfFlightCamera",
        "kFigCapturePortType_FrontFacingCamera","kFigCapturePortType_BackCamera"
    };
    unsigned mask=0;
    for (NSString *port in ports) {
        unsigned bit=0x40;
        for (unsigned i=0;i<sizeof(keys)/sizeof(*keys);i++) {
            NSString **key=dlsym(RTLD_DEFAULT,keys[i]);
            if (key && [port isEqual:*key]) { bit=1u<<i; break; }
        }
        mask|=bit;
    }
    if (ports.count==1 && mask==1) gn_probe_once();
    unsigned route=mask;
    if ([wrapper isKindOfClass:objc_getClass("BWFigCaptureStream")]) route|=0x200;
    int status=0;
    id result=originalCopy(self,cmd,ports,&status);
#ifdef GN_HOST_TEST
    // Reproduce the iOS-only filtered lookup after Mac CMCapture built its wrapper.
    if (getenv("GN5_FILTER_WIDE") && mask==1 && ports.count==1) {
        [result release]; result=nil; status=-12780;
    }
#endif
    if (!result && status==-12780 && ports.count==1 && (mask==2 || mask==4 || mask==32)) {
        NSString **wide=dlsym(RTLD_DEFAULT,keys[0]);
        if (wide && *wide) {
            status=0;
            result=originalCopy(self,cmd,@[*wide],&status);
            route|=0x100;
        }
    }
    if (!result && status==-12780 && ports.count==1 && (mask==1 || (route&0x100)) && (route&0x200)) {
        NSString *port=[(id<GNStreamPort>)wrapper portType];
        if (gnAddMissingStream(self,wrapper,port)) {
            status=0;
            result=originalCopy(self,cmd,ports,&status);
            route|=0x800;
        }
        if (!result) {
            result=[[NSArray alloc] initWithObjects:wrapper,nil];
            status=0;
            route|=0x400;
        }
    }
    gn_trace(NULL,GN_PORTS,route);
    if (error) *error=status;
    gn_trace(NULL,GN_PORT_RESULT,result ? (int)[result count] : status ?: -1);
    return result;
}

#if (GN_GRAPH_DIAGNOSTICS || GN_NATIVE_METAL_RECOVERY || GN_METADATA_PROPAGATION) && !defined(GN_HOST_TEST)
extern void gn_graph_trace(unsigned,unsigned);
extern void gn_mark_hook_armed(unsigned);
static unsigned graphCounts[256];
static void observeAssistiveOverlay(void);
@protocol GNGraphView <NSObject>
- (id)node;
- (id)consumer;
- (id)input;
- (BOOL)suspended;
- (BOOL)bypassed;
- (BOOL)discardsSampleData;
@end

static unsigned nodeCode(id obj)
{
    if (!obj) return 0;
    unsigned hash=2166136261u;
    for (const char *s=object_getClassName(obj); *s; ++s) hash=(hash^(unsigned char)*s)*16777619u;
    return hash&0xffffff;
}

static unsigned sinkFlags(id sink)
{
    static const char *const fields[]={
        "_receivingBlackenedFrames","_didCallFirstFrameCallback",
        "_didCallFirstFrameForCurrentConfiguration","_triggerDisplayTimeout","_fenceSupportEnabled"
    };
    unsigned flags=0;
    for (unsigned i=0;i<sizeof(fields)/sizeof(*fields);++i) {
        Ivar iv=class_getInstanceVariable(object_getClass(sink),fields[i]);
        if (iv && strchr("Bc",ivar_getTypeEncoding(iv)[0])) {
            unsigned char value;
            memcpy(&value,(const char *)(void *)sink+ivar_getOffset(iv),sizeof value);
            if (value) flags|=1u<<i;
        }
    }
    return flags;
}

static void observeRoute(id<GNGraphView> output)
{
    if (![output respondsToSelector:@selector(node)] ||
        ![output respondsToSelector:@selector(consumer)]) {
        gn_graph_trace(15,128);
        return;
    }
    id node=[output node], consumer=[output consumer];
    id preview=gnIvar(node,"_previewOutput");
    unsigned flags=(!!consumer) | (!!preview<<1) | (preview==output ? 4u : 0u) |
        (gnIvar(node,"_videoCaptureOutput")==output ? 8u : 0u) |
        ([output respondsToSelector:@selector(discardsSampleData)] && [output discardsSampleData] ? 16u : 0u);
    id target=nil;
    if ([consumer isKindOfClass:objc_getClass("BWNodeConnection")]) {
        id<GNGraphView> link=consumer;
        if ([link respondsToSelector:@selector(suspended)] && [link suspended]) flags|=32;
        if ([link respondsToSelector:@selector(bypassed)] && [link bypassed]) flags|=64;
        id<GNGraphView> input=[link respondsToSelector:@selector(input)] ? [link input] : nil;
        if ([input respondsToSelector:@selector(node)]) target=[input node];
    }
    gn_graph_trace(15,flags);
    gn_graph_trace(16,nodeCode(node));
    gn_graph_trace(17,nodeCode(consumer));
    gn_graph_trace(18,nodeCode(target));
}

static BOOL graphHit(unsigned point,id obj)
{
    unsigned n=__atomic_add_fetch(&graphCounts[point],1,__ATOMIC_RELAXED);
    if (point==12 || point>=95) {
        gn_graph_trace(point,n);
        if (point==6) observeRoute(obj);
        return YES;
    }
    if (n<=3 || !(n%120)) {
        gn_graph_trace(point,n);
        if (point==6) observeRoute(obj);
        return YES;
    }
    return NO;
}

// Resolve sample inspection functions at runtime so this diagnostic keeps
// the provider's r115 import table. No new dyld bindings can fail to load.
struct SampleProbe {
    void *(*image)(void *);
    unsigned (*format)(void *);
    size_t (*width)(void *);
    size_t (*height)(void *);
    int (*lock)(void *,uint64_t);
    int (*unlock)(void *,uint64_t);
    void *(*plane)(void *,size_t);
    size_t (*row)(void *,size_t);
    void *(*base)(void *);
    size_t (*baseRow)(void *);
};
static struct SampleProbe *sampleProbe(void)
{
    static dispatch_once_t once;
    static struct SampleProbe p;
    dispatch_once(&once,^{
        p.image=(__typeof__(p.image))dlsym(RTLD_DEFAULT,"CMSampleBufferGetImageBuffer");
        p.format=(__typeof__(p.format))dlsym(RTLD_DEFAULT,"CVPixelBufferGetPixelFormatType");
        p.width=(__typeof__(p.width))dlsym(RTLD_DEFAULT,"CVPixelBufferGetWidth");
        p.height=(__typeof__(p.height))dlsym(RTLD_DEFAULT,"CVPixelBufferGetHeight");
        p.lock=(__typeof__(p.lock))dlsym(RTLD_DEFAULT,"CVPixelBufferLockBaseAddress");
        p.unlock=(__typeof__(p.unlock))dlsym(RTLD_DEFAULT,"CVPixelBufferUnlockBaseAddress");
        p.plane=(__typeof__(p.plane))dlsym(RTLD_DEFAULT,"CVPixelBufferGetBaseAddressOfPlane");
        p.row=(__typeof__(p.row))dlsym(RTLD_DEFAULT,"CVPixelBufferGetBytesPerRowOfPlane");
        p.base=(__typeof__(p.base))dlsym(RTLD_DEFAULT,"CVPixelBufferGetBaseAddress");
        p.baseRow=(__typeof__(p.baseRow))dlsym(RTLD_DEFAULT,"CVPixelBufferGetBytesPerRow");
    });
    if (!p.image || !p.format || !p.width || !p.height || !p.lock || !p.unlock ||
        !p.plane || !p.row || !p.base || !p.baseRow) return NULL;
    return &p;
}
static unsigned sampleTone(void *sample)
{
    struct SampleProbe *p=sampleProbe();
    if (!p || !sample) return 0xfffffd;
    void *pixel=p->image(sample);
    if (!pixel) return 0xfffffc;
    unsigned fmt=p->format(pixel);
    size_t w=p->width(pixel),h=p->height(pixel);
    if (!w || !h) return 0xfffffb;
    if (p->lock(pixel,1)) return 0xfffffa;
    unsigned sig=0; size_t row=h/3;
    if (fmt==0x34323066u || fmt==0x34323076u) {
        uint8_t *base=(uint8_t *)p->plane(pixel,0);
        size_t stride=p->row(pixel,0);
        if (!base || !stride) sig=0xfffff9;
        else for (unsigned i=0;i<6;++i) {
            size_t x=(2*i+1)*w/16;
            sig=(sig<<4)|((base[row*stride+x]>>4)&15);
        }
    } else if (fmt==0x42475241u || fmt==0x52474241u ||
               fmt==0x41524742u || fmt==0x41424752u) {
        uint8_t *base=(uint8_t *)p->base(pixel);
        size_t stride=p->baseRow(pixel);
        if (!base || !stride) sig=0xfffff9;
        else for (unsigned i=0;i<6;++i) {
            size_t x=(2*i+1)*w/16;
            sig=(sig<<4)|((base[row*stride+x*4+1]>>4)&15);
        }
    } else sig=0xfffff8;
    p->unlock(pixel,1);
    return sig;
}
static unsigned sampleFormat(void *sample)
{
    struct SampleProbe *p=sampleProbe();
    if (!p || !sample) return 0;
    void *pixel=p->image(sample);
    return pixel ? p->format(pixel) : 0;
}
__attribute__((unused)) static unsigned pixelTone(void *pixel)
{
    struct SampleProbe *p=sampleProbe();
    if (!p) return 0xfffffd;
    if (!pixel) return 0xfffffc;
    unsigned fmt=p->format(pixel);
    size_t w=p->width(pixel),h=p->height(pixel);
    if (!w || !h) return 0xfffffb;
    if (p->lock(pixel,1)) return 0xfffffa;
    unsigned sig=0; size_t row=h/3;
    if (fmt==0x34323066u || fmt==0x34323076u) {
        uint8_t *base=(uint8_t *)p->plane(pixel,0);
        size_t stride=p->row(pixel,0);
        if (!base || !stride) sig=0xfffff9;
        else for (unsigned i=0;i<6;++i) {
            size_t x=(2*i+1)*w/16;
            sig=(sig<<4)|((base[row*stride+x]>>4)&15);
        }
    } else if (fmt==0x42475241u || fmt==0x52474241u ||
               fmt==0x41524742u || fmt==0x41424752u) {
        uint8_t *base=(uint8_t *)p->base(pixel);
        size_t stride=p->baseRow(pixel);
        if (!base || !stride) sig=0xfffff9;
        else for (unsigned i=0;i<6;++i) {
            size_t x=(2*i+1)*w/16;
            sig=(sig<<4)|((base[row*stride+x*4+1]>>4)&15);
        }
    } else sig=0xfffff8;
    p->unlock(pixel,1);
    return sig;
}
static CFStringRef graphKey(const char *symbol,CFStringRef fallback)
{
    CFStringRef *key=(CFStringRef *)dlsym(RTLD_DEFAULT,symbol);
    return key && *key ? *key : fallback;
}

__attribute__((unused)) static unsigned sampleMetadataMask(void *sample)
{
    static dispatch_once_t once;
    static void *(*getAttach)(void *,CFStringRef,void *);
    static CFIndex (*dictCount)(CFDictionaryRef);
    static Boolean (*dictContains)(CFDictionaryRef,const void *);
    static CFStringRef attachmentKey,keys[18];
    dispatch_once(&once,^{
        getAttach=dlsym(RTLD_DEFAULT,"CMGetAttachment");
        dictCount=dlsym(RTLD_DEFAULT,"CFDictionaryGetCount");
        dictContains=dlsym(RTLD_DEFAULT,"CFDictionaryContainsKey");
        attachmentKey=graphKey("kFigCaptureSampleBufferAttachmentKey_MetadataDictionary",
                               CFSTR("MetadataDictionary"));
        CFStringRef *key;
#define GN_META_KEY(i,symbol,fallback) do { \
            key=(CFStringRef *)dlsym(RTLD_DEFAULT,symbol); \
            keys[i]=key && *key ? *key : CFSTR(fallback); \
        } while (0)
        GN_META_KEY(0,"kFigCaptureStreamMetadata_PortType","PortType");
        GN_META_KEY(1,"kFigCaptureStreamMetadata_ZoomFactor","ZoomFactor");
        GN_META_KEY(2,"kFigCaptureStreamMetadata_ValidBufferRect","ValidBufferRect");
        GN_META_KEY(3,"kFigCaptureStreamMetadata_SensorCropRect","SensorCropRect");
        GN_META_KEY(4,"kFigCaptureStreamMetadata_TotalSensorCropRect","TotalSensorCropRect");
        GN_META_KEY(5,"kFigCaptureStreamMetadata_ExposureTime","ExposureTime");
        GN_META_KEY(6,"kFigCaptureStreamMetadata_CurrentFrameRate","CurrentFrameRate");
        GN_META_KEY(7,"kFigCaptureStreamMetadata_TotalScalingFromPhysicalSensor","TotalScalingFromPhysicalSensor");
        GN_META_KEY(8,"kFigCaptureStreamMetadata_ScalingFactor","ScalingFactor");
        GN_META_KEY(9,"kFigCaptureStreamMetadata_RawSensorWidth","RawSensorWidth");
        GN_META_KEY(10,"kFigCaptureStreamMetadata_RawSensorHeight","RawSensorHeight");
        GN_META_KEY(11,"kFigCaptureStreamMetadata_SensorID","SensorID");
        GN_META_KEY(12,"kFigCaptureStreamMetadata_DigitalZoomRatio","DigitalZoomRatio");
        GN_META_KEY(13,"kFigCaptureStreamMetadata_SensorReadoutRect","SensorReadoutRect");
        GN_META_KEY(14,"kFigCaptureSampleBufferMetadata_FinalCropRect","FinalCropRect");
        GN_META_KEY(15,"kFigCaptureStreamMetadata_QuadraBinningFactor","QuadraBinningFactor");
        GN_META_KEY(16,"kFigCaptureStreamMetadata_ISPMotionData","ISPMotionData");
        GN_META_KEY(17,"kFigCaptureStreamMetadata_SensorRawValidBufferRect","SensorRawValidBufferRect");
#undef GN_META_KEY
    });
    if (!getAttach || !attachmentKey) return 1;
    if (!sample) return 2;
    CFDictionaryRef d=getAttach(sample,attachmentKey,NULL);
    if (!d) return 4;
    if (!dictCount || !dictContains) return 8;
    unsigned flags=16;
    if (dictCount(d)>0) flags|=32;
    for (unsigned i=0;i<sizeof(keys)/sizeof(*keys);++i)
        if (keys[i] && dictContains(d,keys[i])) flags|=1u<<(6+i);
    return flags;
}
#if !defined(GN_HOST_TEST)
unsigned gn_sample_metadata_mask(void *sample)
{
    return sampleMetadataMask(sample);
}
#endif
static unsigned q8(double value)
{
    /* 0x800000 is outside the finite metadata coordinate range. Do not use
     * 0xffffff: it is the valid signed Q8 value -1/256. */
    if (!isfinite(value)) return 0x800000u;
    double scaled=nearbyint(value*256.0);
    if (scaled>8388607.0) scaled=8388607.0;
    if (scaled<-8388607.0) scaled=-8388607.0;
    return (unsigned)((int)scaled)&0xffffffu;
}
static void traceMetaNumber(NSDictionary *meta,const char *symbol,CFStringRef fallback,unsigned point)
{
    id value=meta[(__bridge NSString *)graphKey(symbol,fallback)];
    if ([value isKindOfClass:NSNumber.class]) gn_graph_trace(point,q8([value doubleValue]));
}
static void traceMetaRect(NSDictionary *meta,const char *symbol,CFStringRef fallback,
                          unsigned xp,unsigned yp,unsigned wp,unsigned hp)
{
    id rect=meta[(__bridge NSString *)graphKey(symbol,fallback)];
    if (![rect isKindOfClass:NSDictionary.class]) return;
    static NSString *const names[]={@"X",@"Y",@"Width",@"Height"};
    unsigned points[]={xp,yp,wp,hp};
    for (unsigned i=0;i<4;++i) {
        id value=rect[names[i]];
        if ([value isKindOfClass:NSNumber.class])
            gn_graph_trace(points[i],q8([value doubleValue]));
    }
}
static void traceMetaFlag(NSDictionary *meta,const char *symbol,CFStringRef fallback,
                          unsigned *flags,unsigned bit)
{
    id value=meta[(__bridge NSString *)graphKey(symbol,fallback)];
    if ([value isKindOfClass:NSNumber.class] && [value boolValue]) *flags|=1u<<bit;
}
static void ensureSampleMetadata(void *sample)
{
#if GN_METADATA_PROPAGATION
    static dispatch_once_t once;
    static void *(*getAttach)(void *,CFStringRef,void *);
    static void *(*getImage)(void *);
    static void (*setAttach)(void *,CFStringRef,CFTypeRef,uint32_t);
    static CFTypeRef (*copyAttach)(void *,CFStringRef,void *);
    static void (*release)(CFTypeRef);
    static CFStringRef *metaKey;
    dispatch_once(&once,^{
        getAttach=dlsym(RTLD_DEFAULT,"CMGetAttachment");
        getImage=dlsym(RTLD_DEFAULT,"CMSampleBufferGetImageBuffer");
        setAttach=dlsym(RTLD_DEFAULT,"CMSetAttachment");
        copyAttach=dlsym(RTLD_DEFAULT,"CVBufferCopyAttachment");
        release=dlsym(RTLD_DEFAULT,"CFRelease");
        metaKey=dlsym(RTLD_DEFAULT,"kFigCaptureSampleBufferAttachmentKey_MetadataDictionary");
    });
    if (!sample || !getAttach || !metaKey || !*metaKey) return;
    if (getAttach(sample,*metaKey,NULL)) return;
    if (!getImage || !setAttach || !copyAttach || !release) return;
    void *image=getImage(sample);
    if (!image) return;
    CFTypeRef meta=copyAttach(image,*metaKey,NULL);
    if (!meta) return;
    setAttach(sample,*metaKey,meta,1u);
    release(meta);
#else
    (void)sample;
#endif
}

__attribute__((unused)) static void traceSampleMetadata(void *sample)
{
    static dispatch_once_t once;
    static void *(*getAttach)(void *,CFStringRef,void *);
    static CFStringRef metaKey;
    dispatch_once(&once,^{
        getAttach=dlsym(RTLD_DEFAULT,"CMGetAttachment");
        metaKey=graphKey("kFigCaptureSampleBufferAttachmentKey_MetadataDictionary",
                         CFSTR("MetadataDictionary"));
    });
    if (!getAttach || !metaKey || !sample) return;
    CFDictionaryRef dict=getAttach(sample,metaKey,NULL);
    if (!dict) return;
    NSDictionary *meta=(__bridge NSDictionary *)dict;
    traceMetaRect(meta,"kFigCaptureStreamMetadata_ValidBufferRect",CFSTR("ValidBufferRect"),
                  95,96,97,98);
    traceMetaRect(meta,"kFigCaptureStreamMetadata_SensorCropRect",CFSTR("SensorCropRect"),
                  99,100,101,102);
    traceMetaRect(meta,"kFigCaptureStreamMetadata_TotalSensorCropRect",CFSTR("TotalSensorCropRect"),
                  103,104,105,106);
    traceMetaRect(meta,"kFigCaptureSampleBufferMetadata_FinalCropRect",CFSTR("FinalCropRect"),
                  107,108,109,110);
    traceMetaNumber(meta,"kFigCaptureStreamMetadata_RawSensorWidth",CFSTR("RawSensorWidth"),111);
    traceMetaNumber(meta,"kFigCaptureStreamMetadata_RawSensorHeight",CFSTR("RawSensorHeight"),112);
    traceMetaNumber(meta,"kFigCaptureStreamMetadata_ZoomFactor",CFSTR("ZoomFactor"),113);
    traceMetaNumber(meta,"kFigCaptureStreamMetadata_ScalingFactor",CFSTR("ScalingFactor"),114);
    traceMetaNumber(meta,"kFigCaptureStreamMetadata_TotalScalingFromPhysicalSensor",
                    CFSTR("TotalScalingFromPhysicalSensor"),115);
    traceMetaNumber(meta,"kFigCaptureStreamMetadata_CurrentFrameRate",CFSTR("CurrentFrameRate"),116);
    traceMetaNumber(meta,"kFigCaptureStreamMetadata_ExposureTime",CFSTR("ExposureTime"),117);
    traceMetaRect(meta,"kFigCaptureStreamMetadata_SensorReadoutRect",CFSTR("SensorReadoutRect"),
                  124,125,126,127);
    unsigned flags=0;
    traceMetaFlag(meta,"kFigCaptureStreamMetadata_AEStable",CFSTR("AEStable"),&flags,0);
    traceMetaFlag(meta,"kFigCaptureStreamMetadata_AFStable",CFSTR("AFStable"),&flags,1);
    traceMetaFlag(meta,"kFigCaptureStreamMetadata_AWBStable",CFSTR("AWBStable"),&flags,2);
    traceMetaFlag(meta,"kFigCaptureStreamMetadata_QuadraBinningFactor",
                  CFSTR("QuadraBinningFactor"),&flags,3);
    if (meta[(__bridge NSString *)graphKey("kFigCaptureStreamMetadata_SensorID",
                                            CFSTR("SensorID"))]) flags|=1u<<4;
    if (meta[(__bridge NSString *)graphKey("kFigCaptureStreamMetadata_PortType",
                                            CFSTR("PortType"))]) flags|=1u<<5;
    if (meta[(__bridge NSString *)graphKey("kFigCaptureStreamMetadata_ISPMotionData",
                                            CFSTR("ISPMotionData"))]) flags|=1u<<6;
    if (meta[(__bridge NSString *)graphKey("kFigCaptureStreamMetadata_SensorRawValidBufferRect",
                                            CFSTR("SensorRawValidBufferRect"))]) flags|=1u<<7;
    gn_graph_trace(118,flags);
}
static unsigned graphNodeIndex(id obj);

// Only instrument void methods with pointer-sized object/buffer arguments.
// Add an override for inherited methods rather than modifying the superclass.
@interface GNBWNodeError : NSObject
- (int)errorCode;
- (NSString *)sourceNodeDescription;
- (id)stillImageSettings;
@end
struct AttachmentProbe {
    void *(*get)(void *, void *, void *);
    void *keys[5];
};
static struct AttachmentProbe *attachmentProbe(void)
{
    static dispatch_once_t once;
    static struct AttachmentProbe p;
    dispatch_once(&once,^{
        p.get=(__typeof__(p.get))dlsym(RTLD_DEFAULT,"CMGetAttachment");
        static const char *const names[]={
            "kBWNodeSampleBufferAttachmentKey_StillSettings",
            "kBWNodeSampleBufferAttachmentKey_StillImageSettings",
            "kBWNodeSampleBufferAttachmentKey_BWStillImageCaptureSettings",
            "kBWNodeSampleBufferAttachmentKey_StillImageCaptureType",
            "kBWNodeSampleBufferAttachmentKey_StillImageProcessingFlags"
        };
        for (unsigned i=0;i<sizeof(names)/sizeof(*names);++i) {
            void *sym=dlsym(RTLD_DEFAULT,names[i]);
            if (sym) p.keys[i]=*(void *volatile *)sym;
        }
    });
    return p.get ? &p : NULL;
}
static unsigned attachmentMask(void *sample)
{
    if (!sample) return 0;
    unsigned mask=1;
    struct AttachmentProbe *p=attachmentProbe();
    if (p) for (unsigned i=0;i<sizeof(p->keys)/sizeof(*p->keys);++i)
        if (p->keys[i] && p->get(sample,p->keys[i],NULL)) mask|=1u<<(i+1);
    return mask;
}
static void traceSinkError(id err)
{
    int code=0; NSString *desc=nil; BOOL hasSettings=NO;
    if (err && [err isKindOfClass:NSClassFromString(@"BWNodeError")]) {
        GNBWNodeError *e=(GNBWNodeError *)err;
        code=[e errorCode];
        desc=[e sourceNodeDescription];
        hasSettings=[e stillImageSettings]!=nil;
    }
    gn_graph_trace(124,((unsigned)code)&0xffffffu);
    const char *utf8=desc ? [desc UTF8String] : NULL;
    unsigned n=utf8 ? (unsigned)strlen(utf8) : 0;
    unsigned a=0,b=0;
    for (unsigned i=0;i<3;++i) {
        a=(a<<8)|(i<n ? (unsigned char)utf8[i] : 0);
        b=(b<<8)|(3+i<n ? (unsigned char)utf8[3+i] : 0);
    }
    gn_graph_trace(125,a);
    gn_graph_trace(126,b);
    gn_graph_trace(127,(n&0xffu)|((hasSettings?1u:0u)<<8));
}
static void observeSinkError(void)
{
    Class cls=objc_getClass("BWStillImageSampleBufferSinkNode");
    SEL cmd=sel_registerName("handleNodeError:forInput:");
    Method m=class_getInstanceMethod(cls,cmd);
    if (!m || method_getNumberOfArguments(m)!=4) return;
    char ret[16],a2[16],a3[16];
    method_getReturnType(m,ret,sizeof ret);
    method_getArgumentType(m,2,a2,sizeof a2);
    method_getArgumentType(m,3,a3,sizeof a3);
    if (*ret!='v' || (*a2!='@'&&*a2!='^') || (*a3!='@'&&*a3!='^')) return;
    IMP original=method_getImplementation(m);
    IMP hook=imp_implementationWithBlock(^(id obj,id err,id input){
        graphHit(109,obj);
        traceSinkError(err);
        ((void (*)(id,SEL,id,id))original)(obj,cmd,err,input);
    });
    if (!hook) return;
    class_replaceMethod(cls,cmd,hook,method_getTypeEncoding(m));
#ifndef GN_HOST_TEST
    gn_mark_hook_armed(109);
#endif
}
static void observeCurrentSettings(void)
{
    Class cls=objc_getClass("BWStillImageCoordinatorNode");
    SEL cmd=sel_registerName("_currentStillImageSettings");
    Method m=class_getInstanceMethod(cls,cmd);
    if (!m || method_getNumberOfArguments(m)!=2) return;
    char ret[16];
    method_getReturnType(m,ret,sizeof ret);
    if (strcmp(ret,"@") && strcmp(ret,"^")) return;
    IMP original=method_getImplementation(m);
    IMP hook=imp_implementationWithBlock(^id(id obj){
        id r=((id (*)(id,SEL))original)(obj,cmd);
        unsigned n=__atomic_add_fetch(&graphCounts[118],1,__ATOMIC_RELAXED);
        gn_graph_trace(118,(n&0xffffu)|((r!=nil)<<16));
        return r;
    });
    if (!hook) return;
    class_replaceMethod(cls,cmd,hook,method_getTypeEncoding(m));
#ifndef GN_HOST_TEST
    gn_mark_hook_armed(118);
#endif
}
static void traceEncoderCall(unsigned id,int rc)
{
    gn_graph_trace(121,((id&0xfu)<<20)|((unsigned)rc&0xfffffu));
}

// r140: the stock Camera app asks CMCapture for HEIC on this D93 profile, whose
// photo compression path needs a VideoToolbox encoder. This port's QcomIris
// VideoToolbox host is decoder-only, so force the still file type to JFIF
// (encoding scheme 1), while recording the codec requested by the client and
// the CMPhoto encoder-manager return codes for verification.
static unsigned forceStillJpegFileType(void)
{
    return 0x6a666966u; // 'jfif'
}

static unsigned forceStillJpegCodec(void)
{
    return 0x6a706567u; // 'jpeg'
}

static void observePhotoCodec(void)
{
    static int done;
    if (__atomic_exchange_n(&done,1,__ATOMIC_RELAXED)) return;
    unsigned installed=0;
    Class cls=objc_getClass("FigCaptureStillImageSettings");
    if (cls) {
        // outputFileType is the container ('jfif' vs 'heic'); outputFormat is
        // the codec ('jpeg' vs 'hvc1'). _processSbuf asserts that both agree
        // with the encoding scheme, so replace both pairs together.
        SEL getFile=sel_registerName("outputFileType");
        SEL setFile=sel_registerName("setOutputFileType:");
        SEL getCodec=sel_registerName("outputFormat");
        SEL setCodec=sel_registerName("setOutputFormat:");
        Method mgf=class_getInstanceMethod(cls,getFile);
        Method msf=class_getInstanceMethod(cls,setFile);
        Method mgc=class_getInstanceMethod(cls,getCodec);
        Method msc=class_getInstanceMethod(cls,setCodec);
        char r1[16],r2[16],a1[16],a2[16];
        if (mgf && msf) {
            method_getReturnType(mgf,r1,sizeof r1);
            method_getReturnType(msf,r2,sizeof r2);
            method_getArgumentType(msf,2,a1,sizeof a1);
            if ((r1[0]=='I'||r1[0]=='i') && r2[0]=='v' && (a1[0]=='I'||a1[0]=='i')) {
                IMP og=method_getImplementation(mgf), os=method_getImplementation(msf);
                IMP hg=imp_implementationWithBlock(^unsigned(id obj){(void)og;(void)obj;return forceStillJpegFileType();});
                IMP hs=imp_implementationWithBlock(^(id obj,unsigned v){
                    static unsigned logged;
                    unsigned n=__atomic_add_fetch(&logged,1,__ATOMIC_RELAXED);
                    if (n<=4) { gn_graph_trace(119,v&0xffffu); gn_graph_trace(120,(v>>16)&0xffffu); }
                    ((void(*)(id,SEL,unsigned))os)(obj,setFile,forceStillJpegFileType());
                });
                if (hg) { class_replaceMethod(cls,getFile,hg,method_getTypeEncoding(mgf)); installed|=1; }
                if (hs) { class_replaceMethod(cls,setFile,hs,method_getTypeEncoding(msf)); installed|=2; }
            }
        }
        if (mgc && msc) {
            method_getReturnType(mgc,r1,sizeof r1);
            method_getReturnType(msc,r2,sizeof r2);
            method_getArgumentType(msc,2,a2,sizeof a2);
            if ((r1[0]=='I'||r1[0]=='i') && r2[0]=='v' && (a2[0]=='I'||a2[0]=='i')) {
                IMP og=method_getImplementation(mgc), os=method_getImplementation(msc);
                IMP hg=imp_implementationWithBlock(^unsigned(id obj){(void)og;(void)obj;return forceStillJpegCodec();});
                IMP hs=imp_implementationWithBlock(^(id obj,unsigned v){(void)v;((void(*)(id,SEL,unsigned))os)(obj,setCodec,forceStillJpegCodec());});
                if (hg) { class_replaceMethod(cls,getCodec,hg,method_getTypeEncoding(mgc)); installed|=4; }
                if (hs) { class_replaceMethod(cls,setCodec,hs,method_getTypeEncoding(msc)); installed|=8; }
            }
        }
    }
    gn_graph_trace(122,installed);
}

static void observePhotoEncoderManager(void)
{
    static int done;
    if (__atomic_exchange_n(&done,1,__ATOMIC_RELAXED)) return;
    unsigned installed=0;
    Class cls=objc_getClass("BWCMPhotoEncoderManager");
    if (!cls) { gn_graph_trace(123,0); return; }
#define GN_HOOK_METHOD(bit,selname,argc,blk,call) do {         SEL cmd=sel_registerName(selname);         Method m=class_getInstanceMethod(cls,cmd);         if (m && method_getNumberOfArguments(m)==(argc)) {             char ret[16]; method_getReturnType(m,ret,sizeof ret);             if (ret[0]=='i'||ret[0]=='I') {                 IMP orig=method_getImplementation(m);                 IMP hook=imp_implementationWithBlock(blk);                 if (hook) { class_replaceMethod(cls,cmd,hook,method_getTypeEncoding(m)); installed|=(1u<<(bit)); }             }         }     } while (0)
    GN_HOOK_METHOD(0,"openContainerWithOptions:settingsID:",4,
        ^int(id obj,void *options,long long settingsID){
            int rc=((int(*)(id,SEL,void*,long long))orig)(obj,cmd,options,settingsID);
            traceEncoderCall(1,rc); return rc;
        },0);
    GN_HOOK_METHOD(1,"addMainImage:metadata:options:imageHandleOut:",6,
        ^int(id obj,void *image,void *metadata,void *options,void *out){
            int rc=((int(*)(id,SEL,void*,void*,void*,void*))orig)(obj,cmd,image,metadata,options,out);
            traceEncoderCall(2,rc); return rc;
        },0);
    GN_HOOK_METHOD(2,"addThumbnailImage:options:parentImageHandle:",5,
        ^int(id obj,void *image,void *options,void *parent){
            int rc=((int(*)(id,SEL,void*,void*,void*))orig)(obj,cmd,image,options,parent);
            traceEncoderCall(3,rc); return rc;
        },0);
    GN_HOOK_METHOD(3,"addMetadata:parentImageHandle:",4,
        ^int(id obj,void *metadata,long long parent){
            int rc=((int(*)(id,SEL,void*,long long))orig)(obj,cmd,metadata,parent);
            traceEncoderCall(4,rc); return rc;
        },0);
    GN_HOOK_METHOD(4,"addAuxImage:type:auxImageMetadata:options:parentImageHandle:auxImageHandleOut:",8,
        ^int(id obj,void *image,unsigned type,void *metadata,void *options,long long parent,void *out){
            int rc=((int(*)(id,SEL,void*,unsigned,void*,void*,long long,void*))orig)
                (obj,cmd,image,type,metadata,options,parent,out);
            traceEncoderCall(5,rc); return rc;
        },0);
    GN_HOOK_METHOD(5,"closeContainerAndCopySurfaceOut:",3,
        ^int(id obj,void *out){
            int rc=((int(*)(id,SEL,void*))orig)(obj,cmd,out);
            traceEncoderCall(6,rc); return rc;
        },0);
    GN_HOOK_METHOD(6,"closeContainer",2,
        ^int(id obj){
            int rc=((int(*)(id,SEL))orig)(obj,cmd);
            traceEncoderCall(7,rc); return rc;
        },0);
#undef GN_HOOK_METHOD
    gn_graph_trace(123,installed);
}

static unsigned graphNodeIndex(id obj);
static unsigned observeNode(unsigned point,const char *name,const char *selector)
{
    Class cls=objc_getClass(name);
    SEL cmd=sel_registerName(selector);
    Method m=class_getInstanceMethod(cls,cmd);
    if (!m) return 0;
    char type[128];
    method_getReturnType(m,type,sizeof type);
    unsigned count=method_getNumberOfArguments(m);
    if (type[0]!='v' || count<2 || count>5) return 0;
    for (unsigned i=2;i<count;i++) {
        method_getArgumentType(m,i,type,sizeof type);
        if (type[0]!='@' && type[0]!='^') return 0;
    }
    IMP original=method_getImplementation(m),hook;
    if (count==2)
        hook=imp_implementationWithBlock(^(id obj){
            graphHit(point,obj);
            ((void (*)(id,SEL))original)(obj,cmd);
        });
    else if (count==3)
        hook=imp_implementationWithBlock(^(id obj,void *arg){
            BOOL sample=graphHit(point,obj);
            if (point==6) ensureSampleMetadata(arg);
            if (sample && point==5) {
                gn_graph_trace(44,sampleTone(arg));
                unsigned fmt=sampleFormat(arg);
                gn_graph_trace(49,fmt&0xffffff);
                gn_graph_trace(129,(fmt>>24)&0xff);
            }
            if (sample && point==6) {
                gn_graph_trace(52,sampleTone(arg));
                gn_graph_trace(53,[obj respondsToSelector:@selector(node)] ?
                               graphNodeIndex([obj node]) : 0);
            }
            static unsigned droppedTrace;
            if (point==7) {
                unsigned d=__atomic_add_fetch(&droppedTrace,1,__ATOMIC_RELAXED);
                if (d<=16 || !(d%120)) {
                    id node=[obj respondsToSelector:@selector(node)] ? [obj node] : nil;
                    gn_graph_trace(131,graphNodeIndex(node));
                }
            }
            ((void (*)(id,SEL,void *))original)(obj,cmd,arg);
        });
    else if (count==4)
        hook=imp_implementationWithBlock(^(id obj,void *arg,void *input){
            if (point==110 || point==111) {
                unsigned n=__atomic_add_fetch(&graphCounts[point],1,__ATOMIC_RELAXED);
                gn_graph_trace(point,(n&0xffffu)|(attachmentMask(arg)<<16));
            } else {
                BOOL sample=graphHit(point,obj);
                if (sample && point==9) {
                    gn_graph_trace(41,sampleTone(arg));
                    unsigned fmt=sampleFormat(arg);
                    gn_graph_trace(42,fmt&0xffffff);
                    gn_graph_trace(130,(fmt>>24)&0xff);
                }
                ((void (*)(id,SEL,void *,void *))original)(obj,cmd,arg,input);
                if (sample && point==9) gn_graph_trace(23,sinkFlags(obj));
                return;
            }
            ((void (*)(id,SEL,void *,void *))original)(obj,cmd,arg,input);
        });
    else
        hook=imp_implementationWithBlock(^(id obj,void *arg,void *input,void *third){
            graphHit(point,obj);
            ((void (*)(id,SEL,void *,void *,void *))original)(obj,cmd,arg,input,third);
        });
    if (!hook) return 0;
    class_replaceMethod(cls,cmd,hook,method_getTypeEncoding(m));
    if (point>=95 && point<=127) {
#ifndef GN_HOST_TEST
        gn_mark_hook_armed(point);
#endif
    }
    return point<32 ? (1u<<point) : 1u;
}

static unsigned graphNodeIndex(id obj)
{
    static const char *const names[]={
        "BWMultiStreamCameraSourceNode","BWFanOutNode","BWImageQueueSinkNode","BWRemoteQueueSinkNode",
        "BWPreviewStitcherNode","BWAssistiveOverlayNode","BWMRCNode","BWMetadataDetectorGatingNode",
        "BWPixelTransferNode","BWFunnelNode","BWStillImageCoordinatorNode","BWFaceDetectionNode",
        "BWPreviewStabilizationNode","BWVideoCompressorNode","BWStillImageSampleBufferSinkNode"
    };
    if (!obj) return 0;
    const char *name=object_getClassName(obj);
    for (unsigned i=0;i<sizeof(names)/sizeof(*names);++i)
        if (!strcmp(name,names[i])) return i+1;
    return 16; // other; 15 is the still-image sink
}

static void observeConnections(void)
{
    Class cls=objc_getClass("BWNodeOutput");
    SEL cmd=sel_registerName("setConsumer:");
    Method m=class_getInstanceMethod(cls,cmd);
    if (!m || method_getNumberOfArguments(m)!=3) return;
    char arg[16],ret[16];
    method_getArgumentType(m,2,arg,sizeof arg);
    method_getReturnType(m,ret,sizeof ret);
    if (*arg!='@' || *ret!='v') return;
    IMP original=method_getImplementation(m);
    Class link=objc_getClass("BWNodeConnection");
    IMP hook=imp_implementationWithBlock(^(id<GNGraphView> output,id<GNGraphView> consumer){
        id node=[output node];
        id target=nil;
        if ([consumer isKindOfClass:link]) target=[(id<GNGraphView>)[consumer input] node];
        unsigned flags=(!!consumer) | ((gnIvar(node,"_previewOutput")==output)<<1) |
            ((gnIvar(node,"_videoCaptureOutput")==output)<<2);
        if (consumer && [consumer respondsToSelector:@selector(suspended)] && [consumer suspended]) flags|=8;
        if (consumer && [consumer respondsToSelector:@selector(bypassed)] && [consumer bypassed]) flags|=16;
        if ([output respondsToSelector:@selector(discardsSampleData)] && [output discardsSampleData]) flags|=32;
        unsigned src=graphNodeIndex(node),dst=graphNodeIndex(target);
        gn_graph_trace(28,(src<<16)|(dst<<8)|flags);
        ((void (*)(id,SEL,id))original)(output,cmd,consumer);
    });
    if (hook) {
        class_replaceMethod(cls,cmd,hook,method_getTypeEncoding(m));
        gn_graph_trace(29,1);
    }
}

// 24A446: the preview sink initializer is called directly by the parser.
// Compare the incoming connections with the result at the parser boundary.
@protocol GNSessionView <NSObject>
- (id)connectionConfigurations;
- (id)connectionConfigurationsToBuild;
- (id)parsedPreviewSinkConfigurations;
- (id)parsedStillImageSinkConfigurations;
- (id)parsedMovieFileSinkConfigurations;
- (id)videoPreviewSinkConfiguration;
- (id)stillImageSinkConfiguration;
- (id)movieFileSinkConfiguration;
- (id<GNSessionView>)irisSinkConfiguration;
- (BOOL)enabled;
- (BOOL)momentCaptureMovieRecordingEnabled;
- (BOOL)irisMovieCaptureEnabled;
@end

static unsigned connectionFlags(id list)
{
    if ([list isKindOfClass:NSDictionary.class]) list=[list allValues];
    if (![list isKindOfClass:NSArray.class] && ![list isKindOfClass:NSSet.class]) return 1u<<15;
    unsigned flags=(unsigned)MIN([list count],(NSUInteger)255)<<16;
    for (id<GNSessionView> c in list) {
        if (![c isKindOfClass:objc_getClass("FigCaptureConnectionConfiguration")]) {
            flags|=1u<<14;
            continue;
        }
        id<GNSessionView> iris=[c irisSinkConfiguration];
        unsigned kind=!![c videoPreviewSinkConfiguration] | (!![c stillImageSinkConfiguration]<<1) |
            (!![c movieFileSinkConfiguration]<<2) | (!!iris<<3);
        flags|=kind;
        if ([c enabled]) flags|=kind<<4;
        if (iris && [iris momentCaptureMovieRecordingEnabled]) flags|=1u<<8;
        if (iris && [iris irisMovieCaptureEnabled]) flags|=1u<<9;
    }
    return flags;
}

static id<GNSessionView> (*parseSession)(id,SEL,id<GNSessionView>,BOOL,id);
static id<GNSessionView> observeSession(id self,SEL cmd,id<GNSessionView> config,BOOL initiated,id restrictions)
{
    unsigned incoming=connectionFlags([config connectionConfigurations]);
    id<GNSessionView> parsed=parseSession(self,cmd,config,initiated,restrictions);
    gn_graph_trace(35,incoming);
    if (!parsed) {
        gn_graph_trace(36,1u<<15);
        return nil;
    }
    gn_graph_trace(36,connectionFlags([parsed connectionConfigurationsToBuild]));
    unsigned preview=(unsigned)MIN([[parsed parsedPreviewSinkConfigurations] count],(NSUInteger)255);
    unsigned still=(unsigned)MIN([[parsed parsedStillImageSinkConfigurations] count],(NSUInteger)255);
    unsigned movie=(unsigned)MIN([[parsed parsedMovieFileSinkConfigurations] count],(NSUInteger)255);
    gn_graph_trace(37,preview|(still<<8)|(movie<<16));
    return parsed;
}

static void observeSessionParser(void)
{
    Class cls=objc_getClass("FigCaptureSessionParsedConfiguration");
    SEL cmd=sel_registerName("initWithSessionConfiguration:clientSetsUserInitiatedCaptureRequestTime:restrictions:");
    Method m=class_getInstanceMethod(cls,cmd);
    if (!m || method_getNumberOfArguments(m)!=5) return;
    char type[16];
    method_getReturnType(m,type,sizeof type);
    if (*type!='@') return;
    for (unsigned i=2;i<5;++i) {
        method_getArgumentType(m,i,type,sizeof type);
        if (i==3 ? (*type!='B' && *type!='c') : *type!='@') return;
    }
    parseSession=(__typeof__(parseSession))method_getImplementation(m);
    method_setImplementation(m,(IMP)observeSession);
    gn_graph_trace(38,1);
}

// 24A446 builds the preview at 1b042a99c. A nil FigMetalContext device
// exits at 1b0a0119c before setUpstreamOutput:. Its dispatch_once block
// (1d43333cc) caches even a failed CMMTLDevice initWithLevel:1.
static _Thread_local unsigned *previewFlags;
static id (*originalMetal)(id,SEL);
static id (*originalQueue)(id,SEL);
static id (*originalPreview)(id,SEL,id,id,id,id,id,id,id,id,id,id,id,id,id);
@protocol GNMetalWrapper
- (id)initWithLevel:(int)level;
@end

// FigMetalContext caches a nil result permanently through its original
// dispatch_once block. Resolve one real MTLDevice on the first failure and
// return that same device to every later FigMetalContext caller in this
// process (including BWPixelBufferTransferRenderer and CI-backed nodes).
static id nativeMetalDevice(unsigned *flags)
{
    static id device;
    @synchronized(NSObject.class) {
        if (!device) {
            static id (*createDevice)(void);
            if (!createDevice)
                createDevice=(__typeof__(createDevice))dlsym(RTLD_DEFAULT,"MTLCreateSystemDefaultDevice");
            if (flags) *flags|=1u<<8;
            if (!createDevice) {
                if (flags) *flags|=1u<<11;
            } else {
                id direct=createDevice();
                if (direct) {
                    device=[direct retain];
                    if (flags) *flags|=1u<<9;
                }
            }
            if (!device) {
                // Apple's global Metal registry caches its first device list.
                // If that list predates the GPU addon, use its original plugin
                // initializer. NativeAdrenoMetalDevice retains the port.
                unsigned service=IOServiceGetMatchingService(0,IOServiceMatching("IOAcceleratorES"));
                if (service) {
                    if (flags) *flags|=1u<<12;
                    Class plugin=objc_getClass("NativeAdrenoMetalDevice");
                    if (plugin) {
                        if (flags) *flags|=1u<<13;
                    } else {
                        void *handle=dlopen("/System/Library/Extensions/NativeAdrenoMetal.bundle/NativeAdrenoMetal",RTLD_NOW|RTLD_LOCAL);
                        if (handle && flags) *flags|=1u<<14;
                        plugin=objc_getClass("NativeAdrenoMetalDevice");
                        if (plugin && flags) *flags|=1u<<15;
                    }
                    if (plugin) {
                        SEL init=sel_registerName("initWithAcceleratorPort:");
                        Method method=class_getInstanceMethod(plugin,init);
                        if (method && method_getNumberOfArguments(method)==3) {
                            id<GNMetalWrapper> shell=[plugin alloc];
                            id created=((id (*)(id,SEL,unsigned))method_getImplementation(method))(
                                shell,init,(unsigned)service);
                            if (created) {
                                device=[created retain];
                                if (flags) *flags|=1u<<16;
                            } else {
                                [(id)shell release];
                                if (flags) *flags|=1u<<17;
                            }
                        }
                    }
                    IOObjectRelease(service);
                }
            }
            if (!device) {
                id<GNMetalWrapper> wrapper=[objc_getClass("CMMTLDevice") alloc];
                id recovered=[wrapper initWithLevel:1];
                if (recovered) {
                    device=[recovered retain];
                    if (flags) *flags|=1u<<4;
                }
            }
        } else if (flags) {
            *flags|=1u<<16;
        }
    }
    return device;
}

static id previewMetal(id cls,SEL cmd)
{
    id device=originalMetal(cls,cmd);
    if (device) {
        if (previewFlags) *previewFlags|=1u<<3;
        return device;
    }
    if (previewFlags) *previewFlags|=1u<<2;
    return nativeMetalDevice(previewFlags);
}

static id previewQueue(id device,SEL cmd)
{
    id queue=originalQueue(device,cmd);
    if (previewFlags) *previewFlags|=(1u<<5)|(!!queue<<6);
    return queue; // newCommandQueue returns retained
}

static id previewInit(id self,SEL cmd,id cfg,id source,id raw,id hue,id sink,id graph,
                      id name,id scheduler,id device,id tap,id zoom,id personal,id stills)
{
    unsigned flags=!!source|(!!sink<<1);
    unsigned *previous=previewFlags;
    previewFlags=&flags;
    id result;
    @try {
        result=originalPreview(self,cmd,cfg,source,raw,hue,sink,graph,name,scheduler,
                               device,tap,zoom,personal,stills);
    } @finally {
        previewFlags=previous;
    }
    gn_graph_trace(39,flags|(!!result<<7));
    return result;
}

static BOOL objectMethod(Method method,unsigned count)
{
    if (!method || method_getNumberOfArguments(method)!=count) return NO;
    char type[16];
    method_getReturnType(method,type,sizeof type);
    if (*type!='@') return NO;
    for (unsigned i=2;i<count;++i) {
        method_getArgumentType(method,i,type,sizeof type);
        if (*type!='@') return NO;
    }
    return YES;
}

static void traceRotationSession(void *session)
{
    static dispatch_once_t once;
    static OSStatus (*copyProperty)(void *,CFStringRef,CFAllocatorRef,void *);
    static void (*releaseValue)(CFTypeRef);
    static CFTypeID (*getType)(CFTypeRef);
    static CFTypeID (*rotationType)(void);
    static CFStringRef rotKey,fhKey,fvKey,rotValue[4];
    dispatch_once(&once,^{
        copyProperty=(__typeof__(copyProperty))dlsym(RTLD_DEFAULT,"VTSessionCopyProperty");
        releaseValue=(__typeof__(releaseValue))dlsym(RTLD_DEFAULT,"CFRelease");
        getType=(__typeof__(getType))dlsym(RTLD_DEFAULT,"CFGetTypeID");
        rotationType=(__typeof__(rotationType))dlsym(RTLD_DEFAULT,"VTPixelRotationSessionGetTypeID");
        rotKey=graphKey("kVTPixelRotationPropertyKey_Rotation",CFSTR("Rotation"));
        fhKey=graphKey("kVTPixelRotationPropertyKey_FlipHorizontalOrientation",
                       CFSTR("FlipHorizontalOrientation"));
        fvKey=graphKey("kVTPixelRotationPropertyKey_FlipVerticalOrientation",
                       CFSTR("FlipVerticalOrientation"));
        rotValue[0]=graphKey("kVTRotation_0",CFSTR("Rotation0"));
        rotValue[1]=graphKey("kVTRotation_CW90",CFSTR("RotationCW90"));
        rotValue[2]=graphKey("kVTRotation_180",CFSTR("Rotation180"));
        rotValue[3]=graphKey("kVTRotation_CCW90",CFSTR("RotationCCW90"));
    });
    static const unsigned degrees[4]={0,90,180,270};
    unsigned rot=0,flags=0;
    if (session && copyProperty && releaseValue && rotKey && getType && rotationType &&
        getType(session)==rotationType()) {
        flags|=4u;
        CFTypeRef value=NULL;
        if (!copyProperty(session,rotKey,NULL,&value) && value) {
            if (CFGetTypeID(value)==CFStringGetTypeID()) {
                for (unsigned i=0;i<4;++i)
                    if (rotValue[i] && CFEqual(value,rotValue[i])) {
                        rot=degrees[i];
                        flags|=8u;
                        break;
                    }
                if (!(flags&8u)) flags|=16u;
            } else if (CFGetTypeID(value)==CFNumberGetTypeID()) {
                double d=[(__bridge NSNumber *)value doubleValue];
                if (isfinite(d) && d>=0 && d<=360) {
                    rot=(unsigned)llround(d);
                    flags|=8u;
                } else flags|=16u;
            } else flags|=16u;
            releaseValue(value);
        } else flags|=16u;
        value=NULL;
        if (!copyProperty(session,fhKey,NULL,&value) && value) {
            if (CFGetTypeID(value)==CFBooleanGetTypeID()) {
                if (CFBooleanGetValue((CFBooleanRef)value)) flags|=1u;
            } else if (CFGetTypeID(value)==CFNumberGetTypeID()) {
                if ([(__bridge NSNumber *)value boolValue]) flags|=1u;
            }
            releaseValue(value);
        }
        value=NULL;
        if (!copyProperty(session,fvKey,NULL,&value) && value) {
            if (CFGetTypeID(value)==CFBooleanGetTypeID()) {
                if (CFBooleanGetValue((CFBooleanRef)value)) flags|=2u;
            } else if (CFGetTypeID(value)==CFNumberGetTypeID()) {
                if ([(__bridge NSNumber *)value boolValue]) flags|=2u;
            }
            releaseValue(value);
        }
    } else if (session) {
        flags|=16u;
    }
    gn_graph_trace(92,rot);
    gn_graph_trace(93,flags);
}

static unsigned pixelTransferBypass(id obj,void *sample,BOOL trace)
{
#if GN_PIXEL_TRANSFER_BYPASS
    static dispatch_once_t once;
    static SEL cmdWidth,cmdHeight,cmdFormat,cmdOutput;
    dispatch_once(&once,^{
        cmdWidth=sel_registerName("outputWidth");
        cmdHeight=sel_registerName("outputHeight");
        cmdFormat=sel_registerName("outputPixelFormat");
        cmdOutput=sel_registerName("output");
    });
    Class cls=object_getClass(obj);
    Method mw=class_getInstanceMethod(cls,cmdWidth);
    Method mh=class_getInstanceMethod(cls,cmdHeight);
    Method mf=class_getInstanceMethod(cls,cmdFormat);
    BOOL wok=mw && method_getNumberOfArguments(mw)==2;
    BOOL hok=mh && method_getNumberOfArguments(mh)==2;
    BOOL fok=mf && method_getNumberOfArguments(mf)==2;
    char rw[8]={0},rh[8]={0},rf[8]={0};
    if (mw) method_getReturnType(mw,rw,sizeof rw);
    if (mh) method_getReturnType(mh,rh,sizeof rh);
    if (mf) method_getReturnType(mf,rf,sizeof rf);
    BOOL wi=wok && strchr("iIlLqQ",rw[0]);
    BOOL hi=hok && strchr("iIlLqQ",rh[0]);
    BOOL fi=fok && strchr("iIlLqQ",rf[0]);
    if (trace) {
        unsigned probe=(mw?1u:0u)|(mh?2u:0u)|(mf?4u:0u)|
            (wok?8u:0u)|(hok?16u:0u)|(fok?32u:0u)|
            (wi?64u:0u)|(hi?128u:0u)|(fi?256u:0u);
        gn_graph_trace(138,probe);
        gn_graph_trace(139,((unsigned)(unsigned char)rw[0]<<16)|
                           ((unsigned)(unsigned char)rh[0]<<8)|
                           (unsigned)(unsigned char)rf[0]);
    }
    uint64_t ow=wi ? ((uint64_t (*)(id,SEL))method_getImplementation(mw))(obj,cmdWidth) : 0;
    uint64_t oh=hi ? ((uint64_t (*)(id,SEL))method_getImplementation(mh))(obj,cmdHeight) : 0;
    uint32_t of=fi ? (uint32_t)((uint64_t (*)(id,SEL))method_getImplementation(mf))(obj,cmdFormat) : 0;
    unsigned rotation=(unsigned)(gnIntIvar(obj,"_liveRotationDegrees")&0xff);
    unsigned flipH=gnByteIvar(obj,"_liveFlipHorizontal")?1u:0u;
    unsigned flipV=gnByteIvar(obj,"_liveFlipVertical")?1u:0u;
    unsigned crop=gnByteIvar(obj,"_haveLiveInputCropRect")?1u:0u;
    if (trace) {
        gn_graph_trace(140,(unsigned)(ow&0xffffff));
        gn_graph_trace(141,(unsigned)(oh&0xffffff));
        gn_graph_trace(142,of&0xffffff);
        gn_graph_trace(143,(of>>24)&0xff);
        gn_graph_trace(144,rotation|(flipH<<8)|(flipV<<9)|(crop<<10));
    }
    unsigned present=(ow?1u:0u)|(oh?2u:0u)|(of?4u:0u);
    unsigned flags=present==7u ? 1u : 0u;
    struct SampleProbe *sp=sampleProbe();
    void *pixel=sp && sample ? sp->image(sample) : NULL;
    uint64_t iw=0,ih=0;
    uint32_t ifmt=0;
    if (pixel) {
        iw=(uint64_t)sp->width(pixel);
        ih=(uint64_t)sp->height(pixel);
        ifmt=(uint32_t)sp->format(pixel);
        if (iw && (!ow || iw==ow)) flags|=2u;
        if (ih && (!oh || ih==oh)) flags|=4u;
        if (!of || ifmt==of) flags|=8u;
        if (present!=7u) flags|=32u;
    }
    unsigned transform=rotation|(flipH<<8)|(flipV<<9)|(crop<<10);
    if (transform || (flags&14u)!=14u) {
        if (trace) gn_graph_trace(137,flags);
        return flags;
    }
    Method mo=class_getInstanceMethod(cls,cmdOutput);
    id output=nil;
    if (mo && method_getNumberOfArguments(mo)==2) {
        char outRet[8]={0};
        method_getReturnType(mo,outRet,sizeof outRet);
        if (outRet[0]=='@')
            output=((id (*)(id,SEL))method_getImplementation(mo))(obj,cmdOutput);
    }
    SEL emit=sel_registerName("emitSampleBuffer:");
    Method method=output ? class_getInstanceMethod(objc_getClass("BWNodeOutput"),emit) : NULL;
    if (!method) {
        if (trace) gn_graph_trace(137,flags);
        return flags;
    }
    if (trace) gn_graph_trace(137,flags|16u);
    ((void (*)(id,SEL,void *))method_getImplementation(method))(output,emit,sample);
    return flags|16u;
#else
    (void)obj;
    (void)sample;
    (void)trace;
    return 0;
#endif
}

static void observeTransfer(void)
{
    Class cls=objc_getClass("BWPixelTransferNode");
    SEL cmd=sel_registerName("renderSampleBuffer:forInput:");
    Method method=class_getInstanceMethod(cls,cmd);
    char type[16];
    if (!method || method_getNumberOfArguments(method)!=4) {
        gn_graph_trace(60,2);
        return;
    }
    method_getReturnType(method,type,sizeof type);
    if (type[0]!='v') {
        gn_graph_trace(60,2);
        return;
    }
    IMP original=method_getImplementation(method);
    IMP hook=imp_implementationWithBlock(^(id obj,void *sample,void *input){
        static unsigned count;
        unsigned n=__atomic_add_fetch(&count,1,__ATOMIC_RELAXED);
        BOOL hit=n<=3 || !(n%120);
        if (hit) {
            gn_graph_trace(45,sampleTone(sample));
            unsigned fmt=sampleFormat(sample);
            gn_graph_trace(47,fmt&0xffffff);
            gn_graph_trace(131,(fmt>>24)&0xff);
        }
        unsigned bypass=pixelTransferBypass(obj,sample,hit);
        if (!(bypass&16u))
            ((void (*)(id,SEL,void *,void *))original)(obj,cmd,sample,input);
        if (hit) {
            unsigned flags=(gnIvar(obj,"_transferSession")?1u:0u) |
                (gnIvar(obj,"_rotationSession")?2u:0u) |
                (gnByteIvar(obj,"_liveZeroFillBuffers")?4u:0u) |
                (gnByteIvar(obj,"_livePassesBuffersThroughWhenPossible")?8u:0u) |
                (gnByteIvar(obj,"_haveLiveInputCropRect")?16u:0u) |
                (gnByteIvar(obj,"_firstFrameProcessed")?32u:0u);
            unsigned rotation=(unsigned)(gnIntIvar(obj,"_liveRotationDegrees")&0xff);
            gn_graph_trace(55,flags|(rotation<<8));
        }
    });
    if (!hook) {
        gn_graph_trace(60,2);
        return;
    }
    class_replaceMethod(cls,cmd,hook,method_getTypeEncoding(method));
    Class stitcher=objc_getClass("BWPreviewStitcherNode");
    SEL stitchCmd=sel_registerName("renderSampleBuffer:forInput:");
    Method stitchMethod=class_getInstanceMethod(stitcher,stitchCmd);
    unsigned installed=1;
    if (stitchMethod) {
        method_getReturnType(stitchMethod,type,sizeof type);
        if (type[0]=='v' && method_getNumberOfArguments(stitchMethod)==4) {
            IMP stitchOriginal=method_getImplementation(stitchMethod);
            IMP stitchHook=imp_implementationWithBlock(^(id obj,void *sample,void *input){
                static unsigned count;
                unsigned n=__atomic_add_fetch(&count,1,__ATOMIC_RELAXED);
                observeAssistiveOverlay();
                BOOL hit=n<=3 || !(n%120);
                if (hit) gn_graph_trace(57,sampleTone(sample));
                ((void (*)(id,SEL,void *,void *))stitchOriginal)(obj,stitchCmd,sample,input);
                if (hit) {
                    unsigned state=0;
                    id live=gnIvar(obj,"_liveRenderer");
                    if (live) state|=1;
                    id ptr=live ? gnIvar(live,"_pixelBufferTransferRenderer") : nil;
                    if (ptr) {
                        state|=2;
                        if (gnIvar(ptr,"_metalContext")) state|=4;
                        if (gnIvar(ptr,"_metalRenderPipelineState_pixelTransfer")) state|=8;
                        if (gnIvar(ptr,"_metalRenderPipelineState_blackFill")) state|=16;
                        if (gnIvar(ptr,"_metalSamplerState")) state|=32;
                        if (gnIvar(ptr,"_metalTextureCache")) state|=64;
                        if (gnIvar(ptr,"_metalCompletionQueue")) state|=128;
                        if (gnIvar(ptr,"_metalSubmissionQueue")) state|=256;
                    }
                    if (live) {
                        if (gnIvar(live,"_outputRotationSession")) state|=512;
                        if (gnIvar(live,"_intermediateRotationSession")) state|=1024;
                        if (gnIvar(live,"_cameraTransitionCIContext")) state|=2048;
                        if (gnByteIvar(live,"_havePreheatedCI")) state|=4096;
                        if (gnByteIvar(live,"_forceBlackFillBorderEnabled")) state|=8192;
                    }
                    gn_graph_trace(56,state);
                }
            });
            if (stitchHook) {
                class_replaceMethod(stitcher,stitchCmd,stitchHook,method_getTypeEncoding(stitchMethod));
                installed|=2;
            }
        }
    }
    Class ptr=objc_getClass("BWPixelBufferTransferRenderer");
    SEL doCmd=sel_registerName("doPixelRotationTransferWithSession:sourceBuffer:sourceRect:"
        "destinationBuffer:destinationRect:blackFillUnalignedEdges:");
    Method doMethod=class_getInstanceMethod(ptr,doCmd);
    if (doMethod && method_getNumberOfArguments(doMethod)==8) {
        char ret[8];
        method_getReturnType(doMethod,ret,sizeof ret);
        if (ret[0]=='i' || ret[0]=='I') {
            IMP doOriginal=method_getImplementation(doMethod);
            IMP doHook=imp_implementationWithBlock(^(id obj,void *session,void *src,CGRect srcRect,
                void *dst,CGRect dstRect,BOOL blackFill){
                static unsigned count;
                unsigned n=__atomic_add_fetch(&count,1,__ATOMIC_RELAXED);
                BOOL hit=n<=3 || !(n%120);
                CGRect originalSrcRect=srcRect;
                unsigned repair=0;
                struct SampleProbe *sp0=sampleProbe();
                if (src && sp0 && (!isfinite(srcRect.origin.x) ||
                    !isfinite(srcRect.origin.y) || !isfinite(srcRect.size.width) ||
                    !isfinite(srcRect.size.height) || srcRect.size.width<=0 ||
                    srcRect.size.height<=0)) {
                    size_t sw=sp0->width(src),sh=sp0->height(src);
                    if (sw && sh) {
                        srcRect.origin.x=0;
                        srcRect.origin.y=0;
                        srcRect.size.width=(CGFloat)sw;
                        srcRect.size.height=(CGFloat)sh;
                        repair|=4u;
                    }
                }
                if (hit) {
                    void *caller=__builtin_return_address(0);
                    Dl_info info;
                    uintptr_t offset=(uintptr_t)caller;
                    if (dladdr(caller,&info) && info.dli_fbase)
                        offset=(uintptr_t)caller-(uintptr_t)info.dli_fbase;
                    gn_graph_trace(132,(unsigned)(offset & 0xffffffu));
                    gn_graph_trace(133,repair);
                    gn_graph_trace(58,(!!session)|((!!src)<<1)|((!!dst)<<2)|
                                        ((originalSrcRect.size.width>0 &&
                                          originalSrcRect.size.height>0)<<3)|
                                        ((dstRect.size.width>0 && dstRect.size.height>0)<<4)|
                                        ((blackFill!=0)<<5)|((src==dst)<<6));
                    gn_graph_trace(84,q8(originalSrcRect.origin.x));
                    gn_graph_trace(85,q8(originalSrcRect.origin.y));
                    gn_graph_trace(86,q8(originalSrcRect.size.width));
                    gn_graph_trace(87,q8(originalSrcRect.size.height));
                    gn_graph_trace(88,q8(dstRect.origin.x));
                    gn_graph_trace(89,q8(dstRect.origin.y));
                    gn_graph_trace(90,q8(dstRect.size.width));
                    gn_graph_trace(91,q8(dstRect.size.height));
                    if (src && sp0) {
                        gn_graph_trace(77,(unsigned)sp0->width(src)&0xffffff);
                        gn_graph_trace(78,(unsigned)sp0->height(src)&0xffffff);
                        unsigned sf=(unsigned)sp0->format(src);
                        gn_graph_trace(73,sf&0xffffff);
                        gn_graph_trace(79,(sf>>24)&0xff);
                        gn_graph_trace(74,pixelTone(src));
                    }
                    traceRotationSession(session);
                }
                int rc=((int (*)(id,SEL,void *,void *,CGRect,void *,CGRect,BOOL))doOriginal)
                    (obj,doCmd,session,src,srcRect,dst,dstRect,blackFill);
                if (hit) {
                    gn_graph_trace(59,(unsigned)rc & 0xffffffu);
                    if (dst) {
                        gn_graph_trace(62,pixelTone(dst));
                        struct SampleProbe *sp=sampleProbe();
                        if (sp) {
                            unsigned df=(unsigned)sp->format(dst);
                            gn_graph_trace(80,(unsigned)sp->width(dst)&0xffffff);
                            gn_graph_trace(81,(unsigned)sp->height(dst)&0xffffff);
                            gn_graph_trace(83,df&0xffffff);
                            gn_graph_trace(82,(df>>24)&0xff);
                        }
                    }
                }
                return rc;
            });
            if (doHook) {
                class_replaceMethod(ptr,doCmd,doHook,method_getTypeEncoding(doMethod));
                installed|=4;
            }
        }
    }
    gn_graph_trace(60,installed);
}

static void observePreview(void)
{
    Class pipeline=objc_getClass("FigCapturePreviewSinkPipeline");
    SEL init=sel_registerName("initWithConfiguration:sourcePreviewOutput:sourceSensorRawPreviewOutput:"
        "sourceHueMapPreviewOutput:imageQueueSinkNode:graph:name:inferenceScheduler:captureDevice:"
        "previewTapDelegate:zoomPIPOverlayDelegate:personalPhotographerCaptureDelegate:sourceStillImageOutputsByPortType:");
    Method m=class_getInstanceMethod(pipeline,init);
    if (!objectMethod(m,15)) return;
    Class wrapper=objc_getClass("CMMTLDevice");
    Method metal=class_getClassMethod(objc_getClass("FigMetalContext"),sel_registerName("metalDevice"));
    Method queue=class_getInstanceMethod(wrapper,sel_registerName("newCommandQueue"));
    if (objectMethod(metal,2) && class_getInstanceMethod(wrapper,@selector(initWithLevel:))) {
        originalMetal=(__typeof__(originalMetal))method_getImplementation(metal);
        method_setImplementation(metal,(IMP)previewMetal);
    }
    if (objectMethod(queue,2)) {
        originalQueue=(__typeof__(originalQueue))method_getImplementation(queue);
        method_setImplementation(queue,(IMP)previewQueue);
    }
    originalPreview=(__typeof__(originalPreview))method_getImplementation(m);
    method_setImplementation(m,(IMP)previewInit);
    gn_graph_trace(40,!!originalMetal|(!!originalQueue<<1));
}

static int assistiveHookState;
static unsigned assistiveHookAttempts;
static void observeAssistiveOverlay(void)
{
    if (__atomic_load_n(&assistiveHookState,__ATOMIC_ACQUIRE)==2) return;
    if (__atomic_load_n(&assistiveHookAttempts,__ATOMIC_RELAXED)>=2) return;
    __atomic_add_fetch(&assistiveHookAttempts,1,__ATOMIC_RELAXED);
    unsigned flags=0;
    Class cls=objc_getClass("BWAssistiveOverlayNode");
    if (cls) flags|=1u;
    SEL cmd=cls ? sel_registerName("renderSampleBuffer:forInput:") : NULL;
    Method method=cls && cmd ? class_getInstanceMethod(cls,cmd) : NULL;
    if (method) flags|=2u;
    if (method && method_getNumberOfArguments(method)==4) flags|=4u;
    if (method) {
        char type[16];
        method_getReturnType(method,type,sizeof type);
        if (type[0]=='v') flags|=8u;
    }
    Ivar renderer=cls ? class_getInstanceVariable(cls,"_overlayRenderer") : NULL;
    if (renderer) flags|=16u;
    IMP original=flags&8u ? method_getImplementation(method) : NULL;
    IMP hook=original ? imp_implementationWithBlock(^(id obj,void *sample,void *input){
        static unsigned count;
        unsigned n=__atomic_add_fetch(&count,1,__ATOMIC_RELAXED);
        BOOL hit=n<=3 || !(n%120);
        if (hit) {
            gn_graph_trace(132,sampleTone(sample));
            gn_graph_trace(134,sampleMetadataMask(sample));
        }
#if GN_ASSISTIVE_OVERLAY_BYPASS
        id saved=nil;
        ptrdiff_t offset=renderer ? ivar_getOffset(renderer) : 0;
        char *base=(char *)(__bridge void *)obj;
        if (renderer) memcpy(&saved,base+offset,sizeof saved);
        if (renderer && saved) {
            id nilValue=nil;
            memcpy(base+offset,&nilValue,sizeof nilValue);
        }
        ((void (*)(id,SEL,void *,void *))original)(obj,cmd,sample,input);
        if (renderer && saved) memcpy(base+offset,&saved,sizeof saved);
        if (hit) gn_graph_trace(133,saved ? 1u : 0u);
#else
        ((void (*)(id,SEL,void *,void *))original)(obj,cmd,sample,input);
        if (hit) gn_graph_trace(133,0);
#endif
    }) : NULL;
    if (hook && cls && cmd && flags&8u) {
        class_replaceMethod(cls,cmd,hook,method_getTypeEncoding(method));
        flags|=32u;
        __atomic_store_n(&assistiveHookState,2,__ATOMIC_RELEASE);
    }
    gn_graph_trace(136,flags);
}

static void observeGraph(void)
{
    observePhotoCodec();
    observePhotoEncoderManager();
    int virtualized=0;
    size_t size=sizeof virtualized;
    int status=sysctlbyname("kern.hv_vmm_present",&virtualized,&size,NULL,0);
    gn_graph_trace(24,status || size!=sizeof virtualized ? 2 : !!virtualized);
    observeSessionParser();
    observeTransfer();
    observeConnections();
    observeAssistiveOverlay();
    unsigned mask=0;
    mask|=observeNode(3,"BWFigVideoCaptureStream","captureStreamDidStart");
    mask|=observeNode(4,"BWFigVideoCaptureStream","sourceNodeDidStartStreaming");
    mask|=observeNode(5,"BWMultiStreamCameraSourceNode","_addCaptureStreamAttachmentsToSampleBuffer:");
    mask|=observeNode(6,"BWNodeOutput","emitSampleBuffer:");
    mask|=observeNode(7,"BWNodeOutput","emitDroppedSample:");
    mask|=observeNode(8,"BWPreviewStabilizationNode","renderSampleBuffer:forInput:");
    mask|=observeNode(9,"BWImageQueueSinkNode","renderSampleBuffer:forInput:");
    mask|=observeNode(10,"BWRemoteQueueSinkNode","renderSampleBuffer:forInput:");
    mask|=observeNode(11,"BWFigCaptureSession","remoteQueueSinkNodeDidDeliverFirstVideoFrame:");
    mask|=observeNode(12,"BWStillImageSampleBufferSinkNode","renderSampleBuffer:forInput:");
    mask|=observeNode(13,"BWPreviewTimeMachineSinkNode","renderSampleBuffer:forInput:");
    mask|=observeNode(14,"BWPreviewStitcherNode","renderSampleBuffer:forInput:");
    gn_graph_trace(0,mask);
    unsigned still=0;
    if (observeNode(145,"BWStillImageCoordinatorNode","captureStillImageNowWithSettings:")) still|=1;
    if (observeNode(146,"BWStillImageCoordinatorNode","prepareStillImageCaptureNowWithSettings:")) still|=2;
    if (observeNode(147,"BWStillImageCoordinatorNode","initiateStillImageCaptureNowWithSettings:")) still|=4;
    if (observeNode(148,"BWFigVideoCaptureDevice","captureStillImageNowWithSettings:captureSettings:")) still|=8;
    if (observeNode(150,"BWStillImageCoordinatorNode","renderSampleBuffer:forInput:")) still|=16;
    gn_graph_trace(151,still);
    observeNode(95,"BWStillImageCoordinatorNode","captureStillImageNowWithSettings:");
    observeNode(96,"BWStillImageCoordinatorNode","prepareStillImageCaptureNowWithSettings:");
    observeNode(97,"BWStillImageCoordinatorNode","initiateStillImageCaptureNowWithSettings:");
    observeNode(98,"BWFigCaptureSession","stillImageCoordinator:didCapturePhotoForSettings:");
    observeNode(99,"BWFigVideoCaptureDevice","_servicePendingStillImageCapture");
    observeNode(100,"BWFigVideoCaptureDevice","_handlePendingStillImageCaptureRequest");
    observeNode(101,"BWFigVideoCaptureDevice","captureStream:willEmitStillImageSampleBuffer:cachedStreamingBuffer:");
    observeNode(102,"BWFigVideoCaptureStream","_resetStillImageCaptureState");
    observeNode(103,"BWStillImageCoordinatorNode","_attemptToCompleteRequest");
    observeNode(104,"BWFigVideoCaptureDevice","_captureStillImageNowWithSettings:assetBundle:");
    observeNode(105,"BWFigVideoCaptureDevice","_captureStillImageNowOnStreamWithOptions:captureStreamProperties:");
    observeNode(106,"BWStillImageCoordinatorNode","_beginMomentCapture");
    observeNode(107,"BWFigVideoCaptureStream","prepareForStillImageCaptureFromFirmwareWithStillImageSettings:");
    observeNode(108,"BWStillImageSampleBufferSinkNode","setSampleBufferAvailableHandler:");
    observeSinkError();
    observeNode(110,"BWPhotoEncoderNode","renderSampleBuffer:forInput:");
    observeNode(111,"BWStillImageCoordinatorNode","renderSampleBuffer:forInput:");
    observeNode(112,"BWStillImageFilterNode","renderSampleBuffer:forInput:");
    observeNode(113,"BWStillImageScalerNode","renderSampleBuffer:forInput:");
    observeNode(114,"BWStillImageBufferRouterNode","renderSampleBuffer:forInput:");
    observeNode(115,"BWStillImageFrameCoordinatorNode","renderSampleBuffer:forInput:");
    observeNode(116,"BWFigCaptureSession","stillImageCoordinator:willBeginCaptureForSettings:");
    observeNode(117,"BWPhotoEncoderNode","handleNodeError:forInput:");
    observeCurrentSettings();
    {
        Class stream=objc_getClass("BWFigVideoCaptureStream");
        SEL sel=sel_registerName("_handleStillImageSampleBuffer:withError:cachedStreamingBuffer:");
        Method m=class_getInstanceMethod(stream,sel);
        if (m && method_getNumberOfArguments(m)==5) {
            char a2[16],a3[16],a4[16],ret[16];
            method_getArgumentType(m,2,a2,sizeof a2);
            method_getArgumentType(m,3,a3,sizeof a3);
            method_getArgumentType(m,4,a4,sizeof a4);
            method_getReturnType(m,ret,sizeof ret);
            if ((*a2=='^'||*a2=='@') && *a3=='i' && (*a4=='^'||*a4=='@') &&
                (*ret=='v' || *ret=='i' || *ret=='I')) {
                IMP orig=method_getImplementation(m);
                IMP hook;
                if (*ret=='v')
                    hook=imp_implementationWithBlock(^(id obj,void *sample,int error,void *cached){
                        static unsigned n;
                        unsigned c=__atomic_add_fetch(&n,1,__ATOMIC_RELAXED);
                        gn_graph_trace(118,((c&0xffu)<<16)|((error&0xff)<<8));
                        ((void(*)(id,SEL,void*,int,void*))orig)(obj,sel,sample,error,cached);
                    });
                else
                    hook=imp_implementationWithBlock(^(id obj,void *sample,int error,void *cached){
                        static unsigned n;
                        unsigned c=__atomic_add_fetch(&n,1,__ATOMIC_RELAXED);
                        int rc=((int(*)(id,SEL,void*,int,void*))orig)(obj,sel,sample,error,cached);
                        gn_graph_trace(118,((c&0xffu)<<16)|((rc&0xff)<<8)|(error&0xffu));
                        return rc;
                    });
                if (hook) {
                    class_replaceMethod(stream,sel,hook,method_getTypeEncoding(m));
#ifndef GN_HOST_TEST
                    gn_mark_hook_armed(118);
#endif
                }
            }
        }
    }
    Class session=objc_getClass("BWFigCaptureSession");
    SEL enqueue=sel_registerName("imageQueueSinkNode:didAttemptToEnqueuePreviewSampleBuffer:withSuccess:");
    Method attempt=class_getInstanceMethod(session,enqueue);
    if (attempt && method_getNumberOfArguments(attempt)==5) {
        char arg[16],sample[128],node[16],ret[16];
        method_getArgumentType(attempt,4,arg,sizeof arg);
        method_getArgumentType(attempt,3,sample,sizeof sample);
        method_getArgumentType(attempt,2,node,sizeof node);
        method_getReturnType(attempt,ret,sizeof ret);
        if ((*arg=='B' || *arg=='c') && (*sample=='^' || *sample=='@') && *node=='@' && *ret=='v') {
            IMP original=method_getImplementation(attempt);
            IMP hook=imp_implementationWithBlock(^(id obj,id sink,void *buffer,BOOL success){
                static unsigned attempts[2];
                unsigned n=__atomic_add_fetch(&attempts[!!success],1,__ATOMIC_RELAXED);
                if (n<=3 || !(n%120)) gn_graph_trace(success ? 21 : 22,n);
                ((void (*)(id,SEL,id,void *,BOOL))original)(obj,enqueue,sink,buffer,success);
            });
            if (hook) class_replaceMethod(session,enqueue,hook,method_getTypeEncoding(attempt));
        }
    }
    // Sample startup errors without changing the graph's error handling.
    Class graph=objc_getClass("BWGraph");
    SEL cmd=sel_registerName("setErrorStatus:");
    Method m=class_getInstanceMethod(graph,cmd);
    if (m && method_getNumberOfArguments(m)==3) {
        char arg[16],ret[16];
        method_getArgumentType(m,2,arg,sizeof arg);
        method_getReturnType(m,ret,sizeof ret);
        if (*arg=='i' && *ret=='v') {
            IMP original=method_getImplementation(m);
            IMP hook=imp_implementationWithBlock(^(id obj,int status){
                if (status) gn_trace(NULL,GN_GRAPH_ERROR,status);
                ((void (*)(id,SEL,int))original)(obj,cmd,status);
            });
            if (hook) class_replaceMethod(graph,cmd,hook,method_getTypeEncoding(m));
        }
    }
}
#if GN_METADATA_PROPAGATION && !GN_GRAPH_DIAGNOSTICS
static void observeSampleMetadataHook(void)
{
    observeNode(6,"BWNodeOutput","emitSampleBuffer:");
}
#endif
#endif

void gn_observe_selection(void)
{
    static dispatch_once_t once;
    dispatch_once(&once,^{
#if !defined(GN_HOST_TEST)
        if (!strcmp(getprogname(),"cameracaptured")) {
#if GN_NATIVE_METAL_RECOVERY
            observePreview();
#endif
#if GN_GRAPH_DIAGNOSTICS
            observeGraph();
#elif GN_METADATA_PROPAGATION
            observeSampleMetadataHook();
#endif
        }
#endif
        Class cls=objc_getClass("BWFigCaptureDevice");
        Method init=class_getInstanceMethod(cls,sel_registerName("initWithFigCaptureDevice:deviceID:"));
        Method copy=class_getInstanceMethod(cls,sel_registerName("copyStreamsWithPortTypes:error:"));
        Method stream=class_getInstanceMethod(objc_getClass("BWFigCaptureStream"),
            sel_registerName("initWithFigCaptureStream:deviceID:errOut:"));
        if (stream && method_getNumberOfArguments(stream)==5) {
            originalStream=(__typeof__(originalStream))method_getImplementation(stream);
            method_setImplementation(stream,(IMP)observeStream);
        }
        if (!init || !copy || method_getNumberOfArguments(init)!=4 || method_getNumberOfArguments(copy)!=4) return;
        originalInit=(__typeof__(originalInit))method_getImplementation(init);
        originalCopy=(__typeof__(originalCopy))method_getImplementation(copy);
        method_setImplementation(init,(IMP)observeInit);
        method_setImplementation(copy,(IMP)observeCopy);
    });
}
