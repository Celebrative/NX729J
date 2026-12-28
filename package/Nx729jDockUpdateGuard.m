// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J iOS 27 SpringBoard runtime guard (optional second-stage artifact).
//
// r33 log evidence (out/nx729j-ios27-r33-log-capture, slots 218-232, kernel t~487-515 s):
//   AFDictationConnection _tellSpeechDelegateAvailabilityChanged
//     -> UIDictationController dictationConnnectionDidChangeAvailability:
//     -> NSNotificationCenter postNotificationName:
//     -> -[UISystemKeyboardDockController updateDockItemsVisibility]
//     -> -[UISystemKeyboardDockController updateDockItemsVisibilityWithCustomDictationAction:]
//     -> -[UISystemKeyboardDockController configuredGlyphWithName:]
//     -> +[UIImage imageNamed:inBundle:variableValue:withConfiguration:]
//     -> +[_UIAssetManager newAssetNamed:fromBundle:] -> __UIImageCollectImagePathsForPath
//     -> NSDirectoryEnumerator/faccessat loop.
// SpringBoard main thread tid149 stayed at ~890/1000 per mille CPU for 15 consecutive 2 s slots
// (~26.7 CPU-seconds), with frame offers of 925-1013 ms (~10 fps) for ~28 s. The dock is not
// user-visible during normal iPhone use; skipping the update on this port removes that stall.
//
// Safety: class_copyMethodList + method_setImplementation only (no method lookup/resolution and no
// +initialize), no private lock held across runtime/dyld calls, same pattern as the proven
// Nx729jControlCenterGuard. Host test: test-dock-guard-host.py.
#import <objc/runtime.h>
#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef NX_DOCK_CLASS_NAME
#define NX_DOCK_CLASS_NAME "UISystemKeyboardDockController"
#endif

static void nxNoopDockUpdate(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
}

static bool nxPatchSelector(Class cls, const char *name) {
    if (!cls) return false;
    SEL selector = sel_registerName(name);
    unsigned count = 0;
    Method *methods = class_copyMethodList(cls, &count);
    if (!methods) return false;
    bool patched = false;
    for (unsigned i = 0; i < count; ++i) {
        if (!methods[i] || !sel_isEqual(method_getName(methods[i]), selector)) continue;
        if (method_getImplementation(methods[i]) != (IMP)nxNoopDockUpdate)
            method_setImplementation(methods[i], (IMP)nxNoopDockUpdate);
        patched = true;
    }
    free(methods);
    return patched;
}

static void nxPatchDockClass(void) {
    Class cls = objc_lookUpClass(NX_DOCK_CLASS_NAME);
    if (!cls) return;
    nxPatchSelector(cls, "updateDockItemsVisibility");
    nxPatchSelector(cls, "updateDockItemsVisibilityWithCustomDictationAction:");
}

__attribute__((constructor)) static void nxDockUpdateGuardStart(void) {
#ifndef NX_GUARD_ALLOW_ANY_PROCESS
    const char *process = getprogname();
    if (!process || strcmp(process, "SpringBoard") != 0) return;
#endif
    // UIKitCore is linked and mapped before SpringBoard initializers; if the class is not visible
    // yet, retry once on the main queue after image initialization completes.
    nxPatchDockClass();
    dispatch_async(dispatch_get_main_queue(), ^{
        nxPatchDockClass();
    });
}
