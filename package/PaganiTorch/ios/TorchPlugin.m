// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, UniXNU contributors. All rights reserved.
// NX729J adaptation of UniXNU-Pagani-Drivers/drivers/PaganiTorch/ios/TorchPlugin.m for iOS/iPadOS 27.0.1 (24A446), arm64e.
// Process: both mounted 24A446 OS images lack /usr/libexec/mediaserverd; launchd's com.apple.cameracaptured.plist runs
// /usr/libexec/cameracaptured and publishes com.apple.coremedia.flashlight. The constructor therefore accepts both cameracaptured
// (27.x) and mediaserverd (the older path and PGT_PLUGIN_PROCESS shared with TorchIos.h). TorchIos.h/PaganiTorchIos.cpp accept
// the same two names and publish NativeSandboxGrantProcess="mediaserverd,cameracaptured"; this file logs the actual process name.
//
// 24A446 FigFlashlightLocal (CMCapture, verified by disassembly of -[FigFlashlightLocal _setUpDevice], -_createDeviceAndStream,
// -_setLevelInternal, -_teardownDeviceAndNotify, -isAvailable) sends BWFigCaptureDeviceVendor these messages:
//     registerClientWithAuditToken:clientDescription:clientPriority:canStealFromClientsWithSamePriority:
//         deviceSharingWithOtherClientsAllowed:clientType:deviceAvailabilityChangedHandler:  description "FigFlashlight"
//     copyDeviceForClient:informClientWhenDeviceAvailableAgain:error:
//     copyStreamWithoutControlFromDevice:position:deviceType:error:   position 1, type 2 (replaced 21H461's
//                                                                      copyStreamForFlashlightWithPosition:deviceType:forDevice:)
//     takeBackDevice:forClient:informClientWhenDeviceAvailableAgain:prefersDeviceInvalidatedImmediately:
//     isActiveDefaultDeviceAvailableToFlashlight:                   (replaced 21H461's activeDefaultDeviceEquals:)
//     unregisterClient:
// and the stream: supportedProperties (24A446 looks up HighCurrentTorchEnabled, LowCurrentTorchEnabled and TorchBeamWidth there),
// setProperty:value: with kFigCaptureStreamProperty_TorchLevel (exported by CMCaptureCore and resolved with dlsym). The device is only kept,
// compared and released, and implements the non-invalidated state queried by FigFlashlightLocal's availability handler. The constructor
// replaces those six methods (implementations in this process's memory; no Apple file and no code page changes): each passes everything
// through to the original, except a client registered under the name FigFlashlight, which gets a token device and a stream object of this
// file. All six are found first, or none are replaced.
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <os/log.h>
#include <stdlib.h>
#include <string.h>
#include "TorchPlugin.h"

#ifndef PAGANI_TORCH_PLUGIN_HOST
// The iOS SDK has the library but not the headers.
typedef mach_port_t io_object_t;
typedef io_object_t io_service_t;
typedef io_object_t io_connect_t;
extern const mach_port_t kIOMainPortDefault;
CFMutableDictionaryRef IOServiceMatching(const char *name);
io_service_t IOServiceGetMatchingService(mach_port_t main_port, CFDictionaryRef matching);
kern_return_t IOServiceOpen(io_service_t service, task_port_t owner, uint32_t type, io_connect_t *connect);
kern_return_t IOConnectCallScalarMethod(mach_port_t connection, uint32_t selector, const uint64_t *input, uint32_t input_count,
                                        uint64_t *output, uint32_t *output_count);
kern_return_t IOObjectRelease(io_object_t object);

// The kernel's user client (TorchIos.h), opened once: the connection lives as long as mediaserverd, and its end switches the LED off.
static io_connect_t torch_connection(void)
{
    static io_connect_t connection;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(PGT_PLUGIN_SERVICE));
        if (!service) return;
        if (IOServiceOpen(service, mach_task_self(), 0, &connection) != KERN_SUCCESS) connection = 0;
        IOObjectRelease(service);
    });
    return connection;
}

int pgt_plugin_kernel_set(uint32_t level)
{
    const io_connect_t connection = torch_connection();
    if (!connection) return -1;
    const uint64_t scalar = level;
    return IOConnectCallScalarMethod(connection, PGT_PLUGIN_SELECTOR, &scalar, 1, NULL, NULL) == KERN_SUCCESS ? 0 : -1;
}
#endif

uint32_t pgt_plugin_level(float value)
{
    if (!(value > 0.0f)) return 0;      // also NaN
    if (value >= 1.0f) return 1000;
    const uint32_t level = (uint32_t)(value * 1000.0f + 0.5f);
    return level ? level : 1;
}

static CFStringRef gTorchLevelKey;      // kFigCaptureStreamProperty_TorchLevel
static NSMutableSet *gClients;          // the IDs of clients named FigFlashlight

static BOOL is_flashlight_client(int client)
{
    @synchronized (gClients) {
        return [gClients containsObject:@(client)];
    }
}

// ---- what FigFlashlight holds ----
@interface PaganiTorchDevice : NSObject
- (BOOL)invalidated;
@end
@implementation PaganiTorchDevice
- (BOOL)invalidated
{
    return NO;
}
@end

@interface PaganiTorchStream : NSObject
- (BOOL)invalidated;
- (NSDictionary *)supportedProperties;
- (int)setProperty:(CFStringRef)key value:(id)value;
@end
@implementation PaganiTorchStream
- (BOOL)invalidated
{
    return NO;
}
- (NSDictionary *)supportedProperties
{
    return [NSDictionary dictionary];
}
- (int)setProperty:(CFStringRef)key value:(id)value
{
    if (!key || !CFEqual(key, gTorchLevelKey) || ![value respondsToSelector:@selector(floatValue)]) return PGT_PLUGIN_UNSUPPORTED;
    const int rc = pgt_plugin_kernel_set(pgt_plugin_level([value floatValue]));
    if (rc) os_log_error(OS_LOG_DEFAULT, "PaganiTorch: the kernel refused the level");
    return rc ? PGT_PLUGIN_FAILED : 0;
}
@end

// ---- the vendor's six methods (24A446 BWFigCaptureDeviceVendor) ----
typedef int (*RegisterImp)(id, SEL, const void *, id, int, BOOL, BOOL, int, id);
typedef int (*UnregisterImp)(id, SEL, int);
typedef id (*CopyDeviceImp)(id, SEL, int, BOOL, int *);
typedef id (*CopyStreamImp)(id, SEL, id, int, int, int *);
typedef void (*TakeBackImp)(id, SEL, id, int, BOOL, BOOL);
typedef BOOL (*ActiveImp)(id, SEL, id);
static RegisterImp gRegister;
static UnregisterImp gUnregister;
static CopyDeviceImp gCopyDevice;
static CopyStreamImp gCopyStream;
static TakeBackImp gTakeBack;
static ActiveImp gActive;

static int new_register(id self, SEL cmd, const void *token, id description, int priority, BOOL steal, BOOL share, int clientType, id handler)
{
    const BOOL flashlight = [description isKindOfClass:[NSString class]] && [description isEqualToString:@"FigFlashlight"];
    // FigFlashlight gets a synthetic always-available device/stream below; do not hand its availability handler to the real
    // vendor, which has no capture device on NX729J and can report unavailable, triggering an immediate teardown (TorchLevel 0).
    const int client = gRegister(self, cmd, token, description, priority, steal, share, clientType, flashlight ? nil : handler);
    if (flashlight) {
        @synchronized (gClients) {
            [gClients addObject:@(client)];
        }
    }
    return client;
}

static int new_unregister(id self, SEL cmd, int client)
{
    @synchronized (gClients) {
        [gClients removeObject:@(client)];
    }
    return gUnregister(self, cmd, client);
}

static id new_copy_device(id self, SEL cmd, int client, BOOL inform, int *error)
{
    if (!is_flashlight_client(client)) return gCopyDevice(self, cmd, client, inform, error);
    if (error) *error = 0;
    return [[PaganiTorchDevice alloc] init];     // a copy: the caller releases it
}

static id new_copy_stream(id self, SEL cmd, id device, int position, int type, int *error)
{
    if (![device isKindOfClass:[PaganiTorchDevice class]]) return gCopyStream(self, cmd, device, position, type, error);
    if (error) *error = 0;
    return [[PaganiTorchStream alloc] init];     // the same
}

static void new_take_back(id self, SEL cmd, id device, int client, BOOL inform, BOOL prefers)
{
    if (![device isKindOfClass:[PaganiTorchDevice class]]) gTakeBack(self, cmd, device, client, inform, prefers);
}

static BOOL new_active(id self, SEL cmd, id device)
{
    return [device isKindOfClass:[PaganiTorchDevice class]] ? YES : gActive(self, cmd, device);
}

int pgt_plugin_install(void)
{
    if (gRegister) return 0;
    Class vendor = objc_getClass("BWFigCaptureDeviceVendor");
    const CFStringRef *key = dlsym(RTLD_DEFAULT, PGT_PLUGIN_KEY_SYMBOL);
    if (!vendor || !key || !*key) {
        os_log_error(OS_LOG_DEFAULT, "PaganiTorch: install refused, vendor %d key %d", vendor != nil, key != NULL && *key != NULL);
        return -1;
    }
    static const char *const names[6] = {
        ("registerClientWithAuditToken:clientDescription:clientPriority:canStealFromClientsWithSamePriority:"
         "deviceSharingWithOtherClientsAllowed:clientType:deviceAvailabilityChangedHandler:"),
        "unregisterClient:",
        "copyDeviceForClient:informClientWhenDeviceAvailableAgain:error:",
        "copyStreamWithoutControlFromDevice:position:deviceType:error:",
        "takeBackDevice:forClient:informClientWhenDeviceAvailableAgain:prefersDeviceInvalidatedImmediately:",
        "isActiveDefaultDeviceAvailableToFlashlight:"};
    Method methods[6];
    for (unsigned i = 0; i < 6; ++i) {
        methods[i] = class_getInstanceMethod(vendor, sel_registerName(names[i]));
        if (!methods[i]) {
            os_log_error(OS_LOG_DEFAULT, "PaganiTorch: install refused, selector %u missing", i);
            return -2;
        }
    }
    gTorchLevelKey = *key;
    gClients = [[NSMutableSet alloc] init];
    gRegister = (RegisterImp)method_setImplementation(methods[0], (IMP)new_register);
    gUnregister = (UnregisterImp)method_setImplementation(methods[1], (IMP)new_unregister);
    gCopyDevice = (CopyDeviceImp)method_setImplementation(methods[2], (IMP)new_copy_device);
    gCopyStream = (CopyStreamImp)method_setImplementation(methods[3], (IMP)new_copy_stream);
    gTakeBack = (TakeBackImp)method_setImplementation(methods[4], (IMP)new_take_back);
    gActive = (ActiveImp)method_setImplementation(methods[5], (IMP)new_active);
    return 0;
}

#ifndef PAGANI_TORCH_PLUGIN_HOST
#include <mach-o/dyld.h>

static int pgt_plugin_host_process(const char *name)
{
    return name && (!strcmp(name, PGT_PLUGIN_PROCESS) || !strcmp(name, PGT_PLUGIN_PROCESS_IOS27));
}

// iOS 27 cameracaptured prewarms Portrait pipelines at startup even on this camera-less board. CMCapture's
// _PrewarmThreadSafeSBPs calls +prewarmForCameraCaptured on PTDisparityPostProcessing, PTRenderPipeline, PTEffect and
// PTMonocularDisparityProvider. Each reaches an MPS/Metal pipeline (MPSImage/MPSCore) that NativeMetal cannot create;
// MPSDevice::GetMPSDevice returns nil, MTLReportFailure aborts cameracaptured, and the flashlight client respawns in a
// loop. r14 only patched PTRenderPipeline, so execution fell through to PTEffect and aborted in PTSpillCorrection.
// Portrait is soft-linked by CMCapture and may load after this plug-in: force-load it here, patch every entry point,
// and keep the dyld add-image callback as fallback for classes that appear later. Never touch code pages or Apple files.
static int pgt_prewarm_camera_captured_noop(id self, SEL _cmd)
{
    (void)self;
    (void)_cmd;
    return 0;
}

static void pgt_guard_portrait_prewarm(void)
{
    static const char *const names[] = {
        "PTRenderPipeline", "PTEffect", "PTDisparityPostProcessing", "PTMonocularDisparityProvider"};
    @synchronized ([NSObject class]) {
        unsigned patched = 0, failed = 0;
        for (unsigned i = 0; i < sizeof names / sizeof names[0]; ++i) {
            Class cls = objc_getClass(names[i]);
            if (!cls) continue;
            Method method = class_getClassMethod(cls, sel_registerName("prewarmForCameraCaptured"));
            if (!method) { failed++; continue; }
            if (method_getImplementation(method) == (IMP)pgt_prewarm_camera_captured_noop) continue;
            method_setImplementation(method, (IMP)pgt_prewarm_camera_captured_noop);
            patched++;
            os_log(OS_LOG_DEFAULT, "PaganiTorch: %{public}s prewarmForCameraCaptured disabled", names[i]);
        }
        if (patched || failed) {
            os_log(OS_LOG_DEFAULT, "PaganiTorch: Portrait prewarm guard patched %u, missing methods %u", patched, failed);
        }
    }
}

static void *gPortraitHandle;
static void pgt_load_portrait_framework(void)
{
    if (gPortraitHandle) return;
    gPortraitHandle = dlopen("/System/Library/PrivateFrameworks/Portrait.framework/Portrait", RTLD_LAZY | RTLD_GLOBAL);
    if (!gPortraitHandle) {
        const char *const error = dlerror();
        os_log_error(OS_LOG_DEFAULT, "PaganiTorch: Portrait dlopen failed: %{public}s", error ? error : "unknown");
    }
}

// r16: after the Portrait guards returned, CMCapture's _PrewarmThreadSafeSBPs continued its video-processor loop and
// instantiated FigIntelligentDistortionCorrectionProcessorV1 from IntelligentDistortionCorrectionV1.bundle. Its -prewarm
// calls -compilerShaders -> -[IdcContentPreservingWarping compileShaders:], which allocates MPSMatrixDecompositionCholesky;
// MPSCore's -[MPSKernel sharedInitWithDevice:] calls MTLReportFailure when MPSDevice::GetMPSDevice returns nil, aborting
// cameracaptured in a loop. No-op the instance prewarm methods (return 0) for cameracaptured only; the class is loaded
// lazily, so force-load the bundle and also re-check on every dyld add-image.
static int pgt_prewarm_instance_noop(id self, SEL _cmd)
{
    (void)self;
    (void)_cmd;
    return 0;
}

static void pgt_guard_video_processor_prewarm(void)
{
    Class cls = objc_getClass("FigIntelligentDistortionCorrectionProcessorV1");
    if (!cls) return;
    @synchronized ([NSObject class]) {
        unsigned patched = 0;
        static const char *const selectors[] = {"prewarm", "compilerShaders"};
        for (unsigned i = 0; i < sizeof selectors / sizeof selectors[0]; ++i) {
            Method method = class_getInstanceMethod(cls, sel_registerName(selectors[i]));
            if (!method || method_getImplementation(method) == (IMP)pgt_prewarm_instance_noop) continue;
            method_setImplementation(method, (IMP)pgt_prewarm_instance_noop);
            patched++;
        }
        if (patched) {
            os_log(OS_LOG_DEFAULT, "PaganiTorch: FigIntelligentDistortionCorrectionProcessorV1 prewarm disabled (%u)", patched);
        }
    }
}

static void *gVideoProcessorHandle;
static void pgt_load_video_processor_framework(void)
{
    if (gVideoProcessorHandle) return;
    gVideoProcessorHandle = dlopen("/System/Library/VideoProcessors/IntelligentDistortionCorrectionV1.bundle/IntelligentDistortionCorrectionV1",
                                   RTLD_LAZY | RTLD_GLOBAL);
    if (!gVideoProcessorHandle) {
        const char *const error = dlerror();
        os_log_error(OS_LOG_DEFAULT, "PaganiTorch: IDC dlopen failed: %{public}s", error ? error : "unknown");
    }
}

// r19 hardware log: after the Portrait and IDC guards, CMCapture's _PrewarmThreadSafeSBPs still called
// +[BWCoreImageFilterRenderer prewarmCoreImageSDOFRenderingFilter], which sent -[CIDepthBlurEffect prewarm:] through
// CoreImage classLoadUniKernels into CCPortrait's metalContext and aborted cameracaptured (15+ respawns in one boot).
// Return immediately from that CoreImage SDOF prewarm entry point (and CIDepthBlurEffect's prewarm if that class is
// already loaded) in cameracaptured only; no Apple file or code page is modified.
static void pgt_guard_coreimage_prewarm(void)
{
    @synchronized ([NSObject class]) {
        unsigned patched = 0;
        Class renderer = objc_getClass("BWCoreImageFilterRenderer");
        if (renderer) {
            Method method = class_getClassMethod(renderer, sel_registerName("prewarmCoreImageSDOFRenderingFilter"));
            if (method && method_getImplementation(method) != (IMP)pgt_prewarm_instance_noop) {
                method_setImplementation(method, (IMP)pgt_prewarm_instance_noop);
                patched++;
            }
        }
        Class depthBlur = objc_getClass("CIDepthBlurEffect");
        if (depthBlur) {
            Method method = class_getInstanceMethod(depthBlur, sel_registerName("prewarm:"));
            if (method && method_getImplementation(method) != (IMP)pgt_prewarm_instance_noop) {
                method_setImplementation(method, (IMP)pgt_prewarm_instance_noop);
                patched++;
            }
        }
        // r20 hardware log: after the CoreImage SDOF guard, CMCapture's _PrewarmThreadSafeSBPs called
        // +[CVAVideoPipelineLibrary prewarm], which built MPSImage filters in AppleCVAPhoto and aborted
        // cameracaptured through MPSKernel sharedInitWithDevice (MPSDevice nil). Disable the
        // AppleCVAPhoto prewarm entry points too (classes are loaded lazily; the add-image callback
        // re-runs this guard when AppleCVAPhoto loads).
        static const struct { const char *cls; const char *sel; } photo_prewarms[] = {
            {"CVAVideoPipelineLibrary", "prewarm"},
            {"CVAFilterHybridResampling", "prewarmScaler:device:commandBuffer:"},
            {"CVAFilterMaskedVariableBlur", "prewarmGaussianPyramid:device:commandBuffer:"},
        };
        for (unsigned i = 0; i < sizeof photo_prewarms / sizeof photo_prewarms[0]; ++i) {
            Class cls = objc_getClass(photo_prewarms[i].cls);
            if (!cls) continue;
            Method method = class_getClassMethod(cls, sel_registerName(photo_prewarms[i].sel));
            if (method && method_getImplementation(method) != (IMP)pgt_prewarm_instance_noop) {
                method_setImplementation(method, (IMP)pgt_prewarm_instance_noop);
                patched++;
            }
        }
        // r22 hardware log: after the FigMatting guard, CMCapture's +[BWRedEyeReductionController prewarm] reached
        // -[CIDualRedEyeRepairSession prewarm] -> CoreImage ProgramNode::create_program_and_arguments, whose virtual
        // program creation returned NULL and faulted at [NULL+0x28]. Disable both red-eye prewarm entry points;
        // CMCapture is loaded when cameracaptured runs and CoreImage may load later (the add-image callback re-runs).
        Class redEye = objc_getClass("BWRedEyeReductionController");
        if (redEye) {
            Method method = class_getClassMethod(redEye, sel_registerName("prewarm"));
            if (method && method_getImplementation(method) != (IMP)pgt_prewarm_instance_noop) {
                method_setImplementation(method, (IMP)pgt_prewarm_instance_noop);
                patched++;
            }
        }
        Class dualRedEye = objc_getClass("CIDualRedEyeRepairSession");
        if (dualRedEye) {
            Method method = class_getInstanceMethod(dualRedEye, sel_registerName("prewarm"));
            if (method && method_getImplementation(method) != (IMP)pgt_prewarm_instance_noop) {
                method_setImplementation(method, (IMP)pgt_prewarm_instance_noop);
                patched++;
            }
        }
        if (patched) {
            os_log(OS_LOG_DEFAULT, "PaganiTorch: CoreImage/AppleCVAPhoto prewarm disabled (%u)", patched);
        }
    }
}

// r21 hardware log: after the AppleCVAPhoto guard, CMCapture's prewarm path reached
// -[BWInferenceEngine prewarmInferencesUsingLimitedMemory:] -> -[FigMatting prewarmWithTuningParameters:]
// -> -[FigMatting _prewarmMPSKernels], which allocated MPSImage and aborted in MPSCore's
// sharedInitWithDevice (MPSDevice nil). Disable FigMatting's MPS prewarm entry points; force-load
// MattingV2 before CMCapture lazily loads it, and keep the add-image fallback.
static void pgt_guard_matting_prewarm(void)
{
    Class cls = objc_getClass("FigMatting");
    if (!cls) return;
    @synchronized ([NSObject class]) {
        unsigned patched = 0, missing = 0;
        static const char *const selectors[] = {
            "prewarmWithTuningParameters:",
            "_prewarmMPSKernels",
        };
        for (unsigned i = 0; i < sizeof selectors / sizeof selectors[0]; ++i) {
            Method method = class_getInstanceMethod(cls, sel_registerName(selectors[i]));
            if (!method) { missing++; continue; }
            if (method_getImplementation(method) == (IMP)pgt_prewarm_instance_noop) continue;
            method_setImplementation(method, (IMP)pgt_prewarm_instance_noop);
            patched++;
        }
        if (patched || missing) {
            os_log(OS_LOG_DEFAULT, "PaganiTorch: FigMatting prewarm guard patched %u, missing methods %u", patched, missing);
        }
    }
}

static void *gMattingHandle;
static void pgt_load_matting_framework(void)
{
    if (gMattingHandle) return;
    gMattingHandle = dlopen("/System/Library/VideoProcessors/MattingV2.bundle/MattingV2",
                            RTLD_LAZY | RTLD_GLOBAL);
    if (!gMattingHandle) {
        const char *const error = dlerror();
        os_log_error(OS_LOG_DEFAULT, "PaganiTorch: MattingV2 dlopen failed: %{public}s", error ? error : "unknown");
    }
}

static void pgt_image_added(const struct mach_header *mh, intptr_t slide)
{
    (void)mh;
    (void)slide;
    pgt_guard_portrait_prewarm();
    pgt_guard_video_processor_prewarm();
    pgt_guard_coreimage_prewarm();
    pgt_guard_matting_prewarm();
}

__attribute__((constructor)) static void pgt_plugin_load(void)
{
    const char *const process = getprogname();
    if (!pgt_plugin_host_process(process)) return;
    const int rc = pgt_plugin_install();
    // The Portrait guard is independent of flashlight vendor installation: even if the vendor is not ready yet,
    // cameracaptured must not abort before FigFlashlight can reach this plug-in.
    if (!strcmp(process, PGT_PLUGIN_PROCESS_IOS27)) {
        _dyld_register_func_for_add_image(pgt_image_added);
        pgt_load_portrait_framework();
        pgt_guard_portrait_prewarm();
        pgt_load_video_processor_framework();
        pgt_guard_video_processor_prewarm();
        pgt_guard_coreimage_prewarm();
        pgt_load_matting_framework();
        pgt_guard_matting_prewarm();
    }
    os_log(OS_LOG_DEFAULT, "PaganiTorch: flashlight plug-in loaded in %{public}s, install %d", process ? process : "", rc);
}
#endif
