// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J iOS 27 SpringBoard runtime guard, linked into UniXNUAppSync.dylib.
//
// Static evidence (iPhone17,1 iOS 27.0.1 24A446, dyld shared cache + OS root):
//   ControlCenterUI's PagingViewController checks
//   -respondsToSelector:@selector(wantsConfigurationIntent) and, when true,
//   calls -wantsConfigurationIntent.  The only class in the 24A446 OS root and
//   dyld shared cache that directly implements that method is
//   -[HUControlCenterModuleViewController wantsConfigurationIntent] in
//   /System/Library/PrivateFrameworks/HomeUI.framework/HomeUI.  At static
//   0x2146b8f7c it unconditionally returns YES (mov w0, #1; ret).  On this port
//   the Home module's configuration-intent store/provider yields nil, and the
//   force-unwrap reaches Swift's brk #1 at static 0x22464e938 in
//   ControlCenterUI.framework/ControlCenterUI
//   (PagingViewController.customImageViewController(for:), +1728), causing the
//   SpringBoard crash loop.  Returning NO from wantsConfigurationIntent makes
//   ControlCenterUI take its safe "does not want configuration intent" path.
//
// History and failure modes:
//   r16-r21 used objc_getClassList global scans on constructor/image adds.
//       Reliable (r21-r33, r37) because the scan eventually saw HomeUI's class,
//       but objc_getClassList -> realizeAllClasses -> realizeClassWithoutSwift
//       and Swift metadata realization cost ~17.3 CPU-s in r33 and was still
//       visible in r37 slots 23-37.
//   r17 used class_getInstanceMethod/class_replaceMethod during dyld replay,
//       which triggered +initialize and raised an uncaught exception.
//   r18 used objc_copyClassNamesForImage synchronously in the add-image
//       callback and missed classes whose methods became visible after the
//       callback.
//   r19/r20 tried per-image dladdr/objc_copyClassNamesForImage walks under a
//       private mutex, which deadlocked with dyld/ObjC image loading.
//   r34-r36 removed global APIs but hard-coded the five ControlCenter module
//       bundles, four core ControlCenter images, and a class-name list taken
//       from protocol conformances.  Those module classes only inherit/declare
//       the CCUIContentModuleContentViewController property; none of them
//       implements wantsConfigurationIntent.  The real implementer lives in
//       HomeUI, whose image path contains neither "ControlCenter" nor
//       "SpringBoard", so r36's add-image filter ignored HomeUI and its class
//       name was absent from the fixed list.  r36 therefore left the Home
//       module unpatched and SpringBoard crash-looped on the same brk #1.
//
// r38 design (cheap + reliable):
//   - No objc_getClassList, objc_copyClassList, objc_copyClassNamesForImage, or
//     whole-process/per-image class scans.  Only the exact statically verified
//     class name HUControlCenterModuleViewController is looked up.
//   - Direct class_copyMethodList + method_setImplementation only (never
//     class_getInstanceMethod/class_replaceMethod), so method resolution and
//     +initialize are never triggered during dyld replay.
//   - The constructor synchronously tries the exact class once (catches
//     HomeUI/class already registered before AppSync initializes).
//   - If not yet present, a single non-blocking one-shot GCD timer on a private
//     serial queue polls objc_lookUpClass for that exact name with an adaptive
//     cadence: 250 us for 0.5 s, 1 ms for 2 s, 5 ms for 5 s, 50 ms for 50 s,
//     then a 500 ms watchdog forever.  It stops immediately on success.  This
//     catches classes registered just after their image-add callback as well as
//     lazy HomeUI loads when Control Center opens much later.
//   - _dyld_register_func_for_add_image does no ObjC runtime calls and holds no
//     lock.  For any image add, while unpatched, it only sets an atomic flag and
//     dispatches one wake block to the private queue, which resets the timer to
//     immediate/fast polling.  No dladdr/strstr path guess and no private mutex
//     held across runtime/dyld calls (avoids r20 deadlock), and the add path
//     cannot block dyld while ObjC runtime is loading HomeUI.
//   - Only Home Control Center modules are affected: they no longer advertise
//     a configuration intent, matching the safe platform path when a module
//     does not want one.
#import <objc/runtime.h>
#include <dispatch/dispatch.h>
#include <mach-o/dyld.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static BOOL nxWantsConfigurationIntentNo(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return NO;
}

// Verified across the complete 24A446 OS root and dyld shared cache:
// HUControlCenterModuleViewController (HomeUI.framework/HomeUI) is the sole
// class implementing -wantsConfigurationIntent.  Add names here only after
// verifying a direct method definition in the target OS build.
static const char *const gNxTargetClasses[] = {
    "HUControlCenterModuleViewController",
};
#define NX_TARGET_COUNT (sizeof(gNxTargetClasses) / sizeof(gNxTargetClasses[0]))

static SEL gNxSelector;
static dispatch_queue_t gNxQueue;
static dispatch_source_t gNxTimer;
static atomic_bool gNxPatched;
static atomic_bool gNxTargetDone[NX_TARGET_COUNT];
static atomic_bool gNxWakePending;
static unsigned gNxAttempts; // Accessed only on the serial gNxQueue.

// Patch every direct method named selector on cls without method lookup or
// +initialize.  Returns true if cls directly defines the selector.
static bool nxPatchClass(Class cls, SEL selector) {
    if (!cls || !selector) return false;
    unsigned methodCount = 0;
    Method *methods = class_copyMethodList(cls, &methodCount);
    if (!methods) return false;
    bool found = false;
    for (unsigned i = 0; i < methodCount; ++i) {
        Method method = methods[i];
        if (!method) continue;
        if (!sel_isEqual(method_getName(method), selector)) continue;
        found = true;
        if (method_getImplementation(method) != (IMP)nxWantsConfigurationIntentNo)
            method_setImplementation(method, (IMP)nxWantsConfigurationIntentNo);
    }
    free(methods);
    return found;
}

static bool nxPatchTargets(SEL selector) {
    if (!selector) return false;
    bool allPatched = true;
    for (size_t i = 0; i < NX_TARGET_COUNT; ++i) {
        if (atomic_load_explicit(&gNxTargetDone[i], memory_order_acquire)) continue;
        Class cls = objc_lookUpClass(gNxTargetClasses[i]);
        if (!cls || !nxPatchClass(cls, selector)) {
            allPatched = false;
            continue;
        }
        atomic_store_explicit(&gNxTargetDone[i], true, memory_order_release);
    }
    return allPatched;
}

static void nxTimerFired(void) {
    if (atomic_load_explicit(&gNxPatched, memory_order_acquire)) return;
    if (nxPatchTargets(gNxSelector)) {
        atomic_store_explicit(&gNxPatched, true, memory_order_release);
        if (gNxTimer) dispatch_source_cancel(gNxTimer);
        return;
    }
    const unsigned attempt = gNxAttempts++;
    uint64_t delayNs;
    if (attempt < 2000) {
        delayNs = 250000ULL; // 250 us for the first ~0.5 s
    } else if (attempt < 4000) {
        delayNs = 1000000ULL; // 1 ms for the next ~2 s
    } else if (attempt < 5000) {
        delayNs = 5000000ULL; // 5 ms for the next ~5 s
    } else if (attempt < 6000) {
        delayNs = 50000000ULL; // 50 ms for the next ~50 s
    } else {
        delayNs = 500000000ULL; // 500 ms watchdog for lazy loads
    }
    if (gNxTimer) {
        dispatch_source_set_timer(gNxTimer,
                                  dispatch_time(DISPATCH_TIME_NOW, (int64_t)delayNs),
                                  DISPATCH_TIME_FOREVER, 0);
    }
}

// Runs on the serial gNxQueue.  An image add means a just-mapped class may be
// about to become visible to objc_lookUpClass, so restart the fast cadence.
static void nxHandleWake(void) {
    atomic_store_explicit(&gNxWakePending, false, memory_order_release);
    if (atomic_load_explicit(&gNxPatched, memory_order_acquire)) return;
    gNxAttempts = 0;
    if (gNxTimer) {
        dispatch_source_set_timer(gNxTimer, DISPATCH_TIME_NOW, DISPATCH_TIME_FOREVER, 0);
    }
}

// dyld add-image callback: no ObjC runtime calls, no dladdr, no locks.  Only
// atomic state + one async wake block.  Fires for HomeUI even though its path
// contains neither "ControlCenter" nor "SpringBoard".
static void nxImageAdded(const struct mach_header *header, intptr_t slide) {
    (void)header;
    (void)slide;
    if (atomic_load_explicit(&gNxPatched, memory_order_acquire)) return;
    if (atomic_exchange_explicit(&gNxWakePending, true, memory_order_acq_rel)) return;
    if (!gNxQueue) return;
    dispatch_async(gNxQueue, ^{
        nxHandleWake();
    });
}

__attribute__((constructor)) static void nxControlCenterGuardStart(void) {
#ifndef NX_GUARD_ALLOW_ANY_PROCESS
    const char *process = getprogname();
    if (!process || strcmp(process, "SpringBoard") != 0) return;
#endif
    gNxSelector = sel_registerName("wantsConfigurationIntent");
    if (nxPatchTargets(gNxSelector)) {
        atomic_store_explicit(&gNxPatched, true, memory_order_release);
        return;
    }
    gNxQueue = dispatch_queue_create("org.unixnu.nxcontrolcenterguard",
                                     DISPATCH_QUEUE_SERIAL);
    if (!gNxQueue) return;
    gNxTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, gNxQueue);
    if (!gNxTimer) return;
    dispatch_source_set_event_handler(gNxTimer, ^{
        nxTimerFired();
    });
    dispatch_source_set_timer(gNxTimer, DISPATCH_TIME_NOW, DISPATCH_TIME_FOREVER, 0);
    dispatch_resume(gNxTimer);
    _dyld_register_func_for_add_image(nxImageAdded);
}
