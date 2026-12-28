// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J iOS 27 display preparation reused from the AdrenoMetal iOS 27 plugin:
// keep the CPU-copy display path on plain 8-bit BGRA, and apply the
// per-dyld-cache QuartzCore EDR/FP16 option writes only to the matching cache.
#import <Foundation/Foundation.h>
#include <objc/runtime.h>
#include <ptrauth.h>
#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/vm_map.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

namespace {

bool readTask(uintptr_t address, void *out, size_t size) {
    vm_size_t got = 0;
    return vm_read_overwrite(mach_task_self(), address, size,
                             (vm_address_t)out, &got) == KERN_SUCCESS && got == size;
}

bool writeTask(uintptr_t address, const void *data, size_t size) {
    return vm_write(mach_task_self(), address, (vm_offset_t)data,
                    (mach_msg_type_number_t)size) == KERN_SUCCESS;
}

#if defined(__arm64e__)
struct QuartzCoreSites {
    uint8_t uuid[16];
    uintptr_t renderServerStart;
    uintptr_t framebufferBranch;
    uintptr_t debugValues;
    uintptr_t debugOptions;
    uintptr_t virtualized;
    uintptr_t virtualizedKey;
};

const QuartzCoreSites kQuartzCoreSites[] = {
    // iPadOS 27.0.1 24A446 (iPad17,1-4) CE33B2BA-2EBB-3B58-A04E-1953E12112AE
    {{0xce, 0x33, 0xb2, 0xba, 0x2e, 0xbb, 0x3b, 0x58, 0xa0, 0x4e, 0x19, 0x53, 0xe1, 0x21, 0x12, 0xae},
     0x1846dce88, 0x184461928, 0x1e7020fc0, 0x1e702116c, 0x1e701bdd9, 0x1e9021680},
    // iOS 27.0.1 24A446 (iPhone17,2) 1892D244-891C-3C95-A09A-2810410FDCF8
    {{0x18, 0x92, 0xd2, 0x44, 0x89, 0x1c, 0x3c, 0x95, 0xa0, 0x9a, 0x28, 0x10, 0x41, 0x0f, 0xdc, 0xf8},
     0x1846dce88, 0x184461928, 0x1e7024fc0, 0x1e702516c, 0x1e701fdd9, 0x1e9025680},
    // iOS 27.0.1 24A446 (iPhone17,1) D199BC05-7E67-35F8-A8A5-75D1A71B2480 (same QuartzCore sites as iPhone17,2)
    {{0xd1, 0x99, 0xbc, 0x05, 0x7e, 0x67, 0x35, 0xf8, 0xa8, 0xa5, 0x75, 0xd1, 0xa7, 0x1b, 0x24, 0x80},
     0x1846dce88, 0x184461928, 0x1e7024fc0, 0x1e702516c, 0x1e701fdd9, 0x1e9025680},
};

const QuartzCoreSites *quartzCoreSites(uintptr_t *slide) {
    void *start = dlsym(RTLD_DEFAULT, "CARenderServerStart");
    if (!start) return nullptr;
    const uintptr_t at = (uintptr_t)ptrauth_strip(start, ptrauth_key_function_pointer);
    for (const QuartzCoreSites &sites : kQuartzCoreSites) {
        const uintptr_t candidate = at - sites.renderServerStart;
        uint8_t header[0x68] = {};
        if (!readTask(0x180000000 + candidate, header, sizeof header)) continue;
        if (memcmp(header, "dyld_v1  arm64e", 16) ||
            memcmp(header + 0x58, sites.uuid, sizeof sites.uuid)) continue;
        *slide = candidate;
        return &sites;
    }
    return nullptr;
}
#endif

bool bootArgSet(const char *key) {
    char args[1100] = {};
    size_t size = sizeof args - 1;
    return sysctlbyname("kern.bootargs", args, &size, nullptr, 0) == 0 &&
           strstr(args, key) != nullptr;
}

// The ControlCenter wantsConfigurationIntent guard lives in UniXNUAppSync.dylib
// (package/Nx729jControlCenterGuard.m). It is intentionally not duplicated here: r16 loaded both
// copies and scanned every class in the process on every ControlCenter bundle load, pegging
// SpringBoard's main thread for ~90 s in the controls gallery.

void patchFramebufferBranch(uintptr_t site) {
    uint32_t word = 0;
    if (!readTask(site, &word, sizeof word)) return;
    if (word != 0x37000608) return;
    const vm_address_t page = site & ~(uintptr_t)(vm_page_size - 1);
    if (vm_protect(mach_task_self(), page, vm_page_size, FALSE,
                   VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) != KERN_SUCCESS) return;
    const uint32_t nop = 0xd503201f;
    const bool wrote = vm_write(mach_task_self(), site, (vm_offset_t)&nop, sizeof nop) == KERN_SUCCESS;
    (void)vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    sys_icache_invalidate((void *)site, sizeof nop);
    (void)wrote;
}

} // namespace

extern "C" void nx729j_ios27_native_metal_prepare(void) {
    // IOSurfaces this GPU reads or writes must be plain rows, as in the render server.
    CFPreferencesSetAppValue(CFSTR("CAEnableFramebufferCompression"), kCFBooleanFalse,
                             kCFPreferencesCurrentApplication);
    CFPreferencesSetAppValue(CFSTR("CAEnableIOSurfaceCompression"), kCFBooleanFalse,
                             kCFPreferencesCurrentApplication);
    const char *prog = getprogname();
    if (!prog || strcmp(prog, "backboardd") != 0) return;

    setenv("CA_DISABLE_FRAMEBUFFER_COMPRESSION", "1", 1);
#if defined(__arm64e__)
    // Keep the render server on plain 8-bit BGRA and hold the panel headroom at 1.
    setenv("CA_DISPLAY_EDR_HEADROOM", "1", 1);
    setenv("CA_FP16_MIN_HEADROOM", "1e30", 1);
    setenv("CA_ALLOW_EDR_MIRRORING", "0", 1);
    uintptr_t slide = 0;
    const QuartzCoreSites *sites = quartzCoreSites(&slide);
    if (sites) {
        const float one = 1.0f, never = 1e30f;
        (void)writeTask(sites->debugValues + 21 * sizeof(float) + slide, &one, sizeof one);
        (void)writeTask(sites->debugValues + 81 * sizeof(float) + slide, &never, sizeof never);
        const uint8_t off = 0;
        (void)writeTask(sites->debugOptions + 156 + slide, &off, sizeof off);
        // Upstream iOS/iPadOS 27 boot args use the unprefixed fb-bgra=1; accept the legacy sheng-fb-bgra name as fallback.
        if (bootArgSet("fb-bgra=1") || bootArgSet("sheng-fb-bgra=1")) {
            patchFramebufferBranch(sites->framebufferBranch + slide);
        }
    }
#endif
}
