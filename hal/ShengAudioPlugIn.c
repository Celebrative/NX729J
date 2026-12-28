// SPDX-License-Identifier: BSD-2-Clause-Patent
// The sheng built-in audio device for the iOS audio server: one device with a stereo output stream (speakers/headphones) and a mono input
// stream (microphones). Samples move through rings shared with the kernel service ShengAudio (package/ShengAudioAbi.h); the service
// feeds the audio DSP. Objects: the plug-in (1), the device (2), the output stream (3), the input stream (4), the output volume (5);
// with the kernel's actuator option (ShengAudioOptionActuator, ABI revision 2) also the haptic actuator device (6, UID "Actuator") and
// its output stream (7), fed through memory type 3 to the vibrator bridge (ShengAudioHaptics.c).
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <errno.h>
#if __has_feature(ptrauth_calls)
#include <ptrauth.h>
#endif
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <mach/mach.h>
#include <mach/vm_map.h>
#include <mach/vm_region.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/thread_policy.h>
#include <math.h>
#include <stddef.h>
#include <pthread.h>
#include <time.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>
#include <os/log.h>
#include "ShengAudioAbi.h"
#include "ShengAudioMic.h"

enum {kPlugIn = kAudioObjectPlugInObject, kDevice = 2, kOutStream = 3, kInStream = 4, kVolume = 5, kActuator = 6, kActStream = 7};
#define kPlugInBundleID "org.unixnu.sheng.audio"
#define kDeviceUID "ShengAudioDevice"
#define kModelUID "ShengAudioModel"
#define kActuatorUID "Actuator"
#define kActuatorModelUID "ShengActuatorModel"
static const Float64 kRate = SHENG_AUDIO_RATE;
// The time stamp period must exceed the safety offset plus an IO cycle, or the audio server never runs IO (i543: 8192, no writes).
// Latched once in connectService() from gControl->zero_period_frames so GetZeroTimeStamp() never jumps period mid-stream.
static UInt32 gZeroPeriod = SHENG_AUDIO_RING_FRAMES;
// The time stamps start at the frame IO started on, as in Apple's sample driver, not on a grid from boot: the audio server took the first
// stamp, up to a period old, for the start, and wrote that much late (least write-ahead -734 frames with a 16384 period, i539; about
// -9700 with 65536, i540 to i542). Sample times stay those of the shared timeline. Playback is smooth this way (i544); i545 went back to
// the grid with a 32768 period and SimpleIIR, and both directions stuttered.
static uint64_t gZeroOrigin, gZeroSeed;

static AudioServerPlugInHostRef gHost;
static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint gRefs = 1;
static io_connect_t gConnect;
static ShengAudioControl *gControl;
static int16_t *gOut, *gIn;
static UInt32 gIoUsers;
static Float32 gVolume = 1.0f;   // the volume control's scalar (slider position)
static Float64 gHostTicksPerFrame;
// The haptic actuator (ABI revision 2): whether the device is listed; its header and ring once the service offers them and both checked
// out (gAct stays NULL otherwise: the device is listed and its IO refused); its IO clients and time stamps.
static atomic_int gActListed;
static ShengAudioActuatorControl *gAct;
static int16_t *gActRing;
// Sample time last written into each actuator ring slot (valid for the current Actuator StartIO session).
// A mix at a new sample time replaces the slot; only another IO context writing the same sample time adds to it.
// Without this, a silence mix left an old waveform slot unchanged, so a later take replayed it as a fresh event.
static uint64_t gActSlotTime[SHENG_AUDIO_ACT_RING_FRAMES];
static UInt32 gActIoUsers;
static uint64_t gActZeroOrigin, gActZeroSeed;
static int gActLoudActive;          /* the previous actuator write carried a nonzero sample */
static int haveActuator(void) {return atomic_load(&gActListed);}

/* Persistent HAL timing record in the shared actuator page. Only this process
 * writes it; sequence is published last and validated by the kernel reader. */
static void actEvent(ShengAudioActuatorControl *act, UInt32 kind, uint64_t host, uint64_t arg, uint64_t aux) {
    if (!act) return;
    const UInt32 seq = __atomic_add_fetch(&act->event_count, 1u, __ATOMIC_RELAXED);
    ShengAudioEvent *e = &act->events[(seq - 1u) % SHENG_AUDIO_ACT_EVENTS];
    __atomic_store_n(&e->seq, 0u, __ATOMIC_RELAXED);
    e->kind = kind;
    e->host = host;
    e->arg = arg;
    e->aux = aux;
    __atomic_store_n(&e->seq, seq, __ATOMIC_RELEASE);
}

/* r300 haptics-delay diagnostic. Only the first Actuator StartIO arms a bounded sampler: it records
 * stacks of the thread that entered StartIO and up to three other audiomxd threads whose stacks touch
 * CoreAudio/AudioToolbox, at 0..2 s after req-act-on. BootLog reads the shared actuator header once. */
static atomic_int gProbeStarted, gActZtsRecorded, gActWriteRecorded;
static mach_port_t gProbeTriggerPort;
static uint64_t gProbeBaseCa, gProbeSpanCa, gProbeBaseAt, gProbeSpanAt;
static uint64_t gProbeBaseMain, gProbeSpanMain, gProbeBasePlug, gProbeSpanPlug;
#define PROBE_MAX_RANGES 1024
static uint64_t gProbeRanges[PROBE_MAX_RANGES][2];
static uint32_t gProbeRangeCount;
static mach_port_t gProbeWorkerPort;
static uint64_t gProbeBaseKernel, gProbeSpanKernel;
static uint64_t probe_strip(uint64_t a) {return a & 0x00007fffffffffffULL;}
static void probe_add_range(uint64_t base, uint64_t span) {
    if (!base || !span || gProbeRangeCount >= PROBE_MAX_RANGES) return;
    for (uint32_t i = 0; i < gProbeRangeCount; ++i)
        if (gProbeRanges[i][0] == base && gProbeRanges[i][1] == span) return;
    gProbeRanges[gProbeRangeCount][0] = base;
    gProbeRanges[gProbeRangeCount][1] = span;
    gProbeRangeCount++;
}
static const char *probe_basename(const char *s) {
    const char *b = s;
    for (; *s; ++s) if (*s == '/') b = s + 1;
    return b;
}
static int probe_skip_image(const char *name) {
    const char *b = probe_basename(name);
    static const char *const skip[] = {
        "libsystem_kernel.dylib", "libsystem_pthread.dylib", "libsystem_c.dylib", "libsystem_platform.dylib",
        "libsystem_malloc.dylib", "libsystem_blocks.dylib", "libsystem_trace.dylib", "libsystem_info.dylib",
        "libdispatch.dylib", "libxpc.dylib", "libobjc.A.dylib", "libc++abi.dylib", "libc++.1.dylib",
        "caulk", "CoreFoundation", "dyld", "libdyld.dylib"};
    for (uint32_t i = 0; i < sizeof skip / sizeof skip[0]; ++i) if (!strcmp(b, skip[i])) return 1;
    return 0;
}
static uint64_t probe_text_size(const struct mach_header_64 *h) {
    if (!h) return 0;
    uint64_t text_size = 0;
    const struct load_command *lc = (const void *)(h + 1);
    for (uint32_t c = 0; c < h->ncmds; ++c, lc = (const void *)((const uint8_t *)lc + lc->cmdsize)) {
        if (lc->cmd != LC_SEGMENT_64 || text_size) continue;
        const struct segment_command_64 *s = (const void *)lc;
        if (!strncmp(s->segname, "__TEXT", 16)) text_size = s->vmsize;
    }
    return text_size;
}
static void probe_image(const char *needle, uint64_t *base_out, uint64_t *span_out) {
    *base_out = 0; *span_out = 0;
    for (uint32_t i = 0; i < _dyld_image_count(); ++i) {
        const char *name = _dyld_get_image_name(i);
        if (!name) continue;
        const int match = strchr(needle, '/') ? strstr(name, needle) != NULL : strcmp(probe_basename(name), needle) == 0;
        if (!match) continue;
        const struct mach_header_64 *h = (const struct mach_header_64 *)_dyld_get_image_header(i);
        const uint64_t text_size = probe_text_size(h);
        if (text_size) {
            *base_out = (uint64_t)(uintptr_t)h;
            *span_out = text_size;
        }
        return;
    }
}
static void probe_add_image_code(const struct mach_header_64 *h) {
    if (!h || h->magic != MH_MAGIC_64) return;
    uint64_t text_vmaddr = 0;
    int have_text = 0;
    const struct load_command *lc = (const void *)(h + 1);
    for (uint32_t c = 0; c < h->ncmds; ++c, lc = (const void *)((const uint8_t *)lc + lc->cmdsize)) {
        if (lc->cmd != LC_SEGMENT_64) continue;
        const struct segment_command_64 *seg = (const void *)lc;
        if (!have_text && !strncmp(seg->segname, "__TEXT", 16)) {text_vmaddr = seg->vmaddr; have_text = 1; break;}
    }
    if (!have_text) return;
    const uint64_t slide = (uint64_t)(uintptr_t)h - text_vmaddr;
    lc = (const void *)(h + 1);
    for (uint32_t c = 0; c < h->ncmds; ++c, lc = (const void *)((const uint8_t *)lc + lc->cmdsize)) {
        if (lc->cmd != LC_SEGMENT_64) continue;
        const struct segment_command_64 *seg = (const void *)lc;
        const struct section_64 *sect = (const void *)(seg + 1);
        for (uint32_t s = 0; s < seg->nsects; ++s, ++sect) {
            if (!sect->size) continue;
            const uint32_t type = sect->flags & SECTION_TYPE;
            const int code = (sect->flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) ||
                !strncmp(sect->sectname, "__text", 16) || !strncmp(sect->sectname, "__stubs", 16) ||
                !strncmp(sect->sectname, "__stub_helper", 16) || !strncmp(sect->sectname, "__auth_stubs", 16) ||
                !strncmp(sect->sectname, "__objc_stubs", 16) || !strncmp(sect->sectname, "__realtime", 16);
            if (code && type == S_REGULAR) probe_add_range(slide + sect->addr, sect->size);
            if (gProbeRangeCount >= PROBE_MAX_RANGES) return;
        }
    }
}
static int probe_any_code(uint64_t a) {
    uint32_t lo = 0, hi = gProbeRangeCount;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) >> 1;
        const uint64_t base = gProbeRanges[mid][0], end = base + gProbeRanges[mid][1];
        if (a < base) hi = mid;
        else if (a >= end) lo = mid + 1;
        else return 1;
    }
    return 0;
}
static int probe_frame_unique(const uint64_t *frames, uint32_t n, uint64_t v) {
    for (uint32_t i = 0; i < n; ++i) if (frames[i] == v) return 0;
    return 1;
}
/* Upper bound of the mapped VM region containing sp. Reading past a thread's stack
 * top (r305: 8 KiB scan) killed audiomxd with SIGBUS; the scanner must stop at the
 * actual mapping. */
static uint64_t probe_region_end(uint64_t sp) {
    vm_address_t addr = (vm_address_t)sp;
    vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    if (vm_region_64(mach_task_self(), &addr, &size, VM_REGION_BASIC_INFO_64,
                     (vm_region_info_t)&info, &count, &object) != KERN_SUCCESS) return 0;
    if (object != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), object);
    if (!size || (uint64_t)addr > sp) return 0;
    return (uint64_t)addr + (uint64_t)size;
}
/* r308: bounded stack scan of any selected thread for return addresses in every loaded
 * image (not only audio), so a thread blocked in a non-audio framework is still named. */
static uint32_t probe_capture(mach_port_t th, uint64_t *frames) {
    uint32_t n = 0;
#if defined(__arm64__)
    arm_thread_state64_t st;
    mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(th, ARM_THREAD_STATE64, (thread_state_t)&st, &count) != KERN_SUCCESS) return 0;
    const uint64_t pc = probe_strip(__darwin_arm_thread_state64_get_pc(st));
    const uint64_t lr = probe_strip(__darwin_arm_thread_state64_get_lr(st));
    const uint64_t sp = probe_strip(__darwin_arm_thread_state64_get_sp(st));
    if (pc) frames[n++] = pc;
    if (lr) frames[n++] = lr;
    if (sp && !(sp & 7u)) {
        const uint64_t end = probe_region_end(sp);
        uint32_t max_words = (end > sp) ? (uint32_t)((end - sp) / 8u) : 0;
        if (max_words > 131072u) max_words = 131072u;
        const volatile uint64_t *words = (const volatile uint64_t *)(uintptr_t)sp;
        for (uint32_t i = 0; i < max_words && n < SHENG_AUDIO_ACT_PROBE_FRAMES; ++i) {
            const uint64_t v = probe_strip(words[i]);
            if ((v & 3u) || !probe_any_code(v) || !probe_frame_unique(frames, n, v)) continue;
            frames[n++] = v;
        }
    }
#else
    (void)th; (void)frames;
#endif
    return n;
}
static void probe_row(ShengAudioActProbe *p, uint32_t sample, uint32_t slot, uint32_t tid, uint64_t host,
                      const uint64_t *frames, uint32_t n) {
    ShengAudioActProbeThread *row = &p->samples[sample][slot];
    row->host = host;
    row->tid = tid;
    for (uint32_t i = 0; i < n && i < SHENG_AUDIO_ACT_PROBE_FRAMES; ++i) row->frames[i] = frames[i];
    row->nframes = n;
}
/* r308: four threads per sample in round-robin order (worker excluded), each with
 * PC/LR and up to six stack return addresses from any loaded image. */
static uint32_t probe_sample(ShengAudioActProbe *p, uint32_t sample, uint64_t host) {
    thread_act_array_t ths = NULL;
    mach_msg_type_number_t nth = 0;
    if (task_threads(mach_task_self(), &ths, &nth) != KERN_SUCCESS || !nth) return 0;
    const uint32_t start = (sample * SHENG_AUDIO_ACT_PROBE_THREADS) % nth;
    uint32_t slot = 0;
    for (uint32_t off = 0; off < nth && slot < SHENG_AUDIO_ACT_PROBE_THREADS; ++off) {
        const uint32_t i = (start + off) % nth;
        if (ths[i] == gProbeWorkerPort) continue;
        uint64_t frames[SHENG_AUDIO_ACT_PROBE_FRAMES];
        const uint32_t n = probe_capture(ths[i], frames);
        if (!n) continue;
        probe_row(p, sample, slot++, (uint32_t)ths[i], host, frames, n);
    }
    for (uint32_t i = 0; i < nth; ++i) mach_port_deallocate(mach_task_self(), ths[i]);
    vm_deallocate(mach_task_self(), (vm_address_t)ths, nth * sizeof(thread_t));
    return slot;
}
static void *probeThread(void *arg) {
    gProbeWorkerPort = mach_thread_self();
    ShengAudioActProbe *p = (ShengAudioActProbe *)arg;
    ShengAudioActuatorControl *act = (ShengAudioActuatorControl *)((uint8_t *)p - SHENG_AUDIO_ACT_PROBE_OFFSET);
    uint32_t rows = 0, done = 0;
    for (uint32_t i = 0; i < SHENG_AUDIO_ACT_PROBE_SAMPLES; ++i) {
        // r310: 32 high-level-stack samples over ~6 s, rotating four threads per sample.
        uint32_t left = i ? 180u : 0u;
        while (left) {
            const uint32_t step = left > 20u ? 20u : left;
            struct timespec req = {.tv_sec = 0, .tv_nsec = (long)step * 1000000L};
            nanosleep(&req, NULL);
            left -= step;
        }
        const uint64_t host = mach_absolute_time();
        const uint32_t n = probe_sample(p, i, host);
        rows += n;
        done++;
        p->count = done;
        p->rows = rows;
    }
    if (gProbeTriggerPort) {mach_port_deallocate(mach_task_self(), gProbeTriggerPort); gProbeTriggerPort = 0;}
    if (gProbeWorkerPort) {mach_port_deallocate(mach_task_self(), gProbeWorkerPort); gProbeWorkerPort = 0;}
    __atomic_store_n(&p->done, 1u, __ATOMIC_RELEASE);
    actEvent(act, SHENG_AUDIO_EV_ACT_PROBE_DONE, mach_absolute_time(), done, rows);
    atomic_store(&gProbeStarted, 2);
    return NULL;
}
static void probe_arm(ShengAudioActuatorControl *act, uint64_t host) {
    if (!act) return;
    int expected = 0;
    if (!atomic_compare_exchange_strong(&gProbeStarted, &expected, 1)) return;
    gProbeTriggerPort = mach_thread_self();
    ShengAudioActProbe *p = (ShengAudioActProbe *)((uint8_t *)act + SHENG_AUDIO_ACT_PROBE_OFFSET);
    memset((void *)p, 0, sizeof *p);
    gProbeBaseCa = gProbeSpanCa = gProbeBaseAt = gProbeSpanAt = 0;
    gProbeBaseMain = gProbeSpanMain = gProbeBasePlug = gProbeSpanPlug = 0;
    gProbeRangeCount = 0;
    probe_image("CoreAudio.framework/CoreAudio", &gProbeBaseCa, &gProbeSpanCa);
    if (!gProbeBaseCa) probe_image("CoreAudio", &gProbeBaseCa, &gProbeSpanCa);
    probe_image("AudioToolbox.framework/AudioToolbox", &gProbeBaseAt, &gProbeSpanAt);
    if (!gProbeBaseAt) probe_image("AudioToolbox", &gProbeBaseAt, &gProbeSpanAt);
    probe_image("ShengAudio.driver/ShengAudio", &gProbeBasePlug, &gProbeSpanPlug);
    if (!gProbeBasePlug) probe_image("ShengAudio", &gProbeBasePlug, &gProbeSpanPlug);
    const struct mach_header_64 *main_h = (const struct mach_header_64 *)_dyld_get_image_header(0);
    gProbeBaseMain = (uint64_t)(uintptr_t)main_h;
    gProbeSpanMain = probe_text_size(main_h);
    probe_image("libsystem_kernel.dylib", &gProbeBaseKernel, &gProbeSpanKernel);
    for (uint32_t i = 0; i < _dyld_image_count() && gProbeRangeCount < PROBE_MAX_RANGES; ++i) {
        const char *name = _dyld_get_image_name(i);
        if (name && probe_skip_image(name)) continue;
        const struct mach_header_64 *h = (const struct mach_header_64 *)_dyld_get_image_header(i);
        probe_add_image_code(h);
    }
    /* Sort and merge ranges for probe_any_code's binary search. */
    for (uint32_t i = 0; i < gProbeRangeCount; ++i) {
        uint64_t base = gProbeRanges[i][0], span = gProbeRanges[i][1];
        uint32_t j = i;
        while (j > 0 && gProbeRanges[j - 1][0] > base) {
            gProbeRanges[j][0] = gProbeRanges[j - 1][0];
            gProbeRanges[j][1] = gProbeRanges[j - 1][1];
            --j;
        }
        gProbeRanges[j][0] = base; gProbeRanges[j][1] = span;
    }
    uint32_t merged = 0;
    for (uint32_t i = 0; i < gProbeRangeCount; ++i) {
        if (merged && gProbeRanges[i][0] <= gProbeRanges[merged - 1][0] + gProbeRanges[merged - 1][1]) {
            const uint64_t end = gProbeRanges[i][0] + gProbeRanges[i][1];
            const uint64_t old_end = gProbeRanges[merged - 1][0] + gProbeRanges[merged - 1][1];
            if (end > old_end) gProbeRanges[merged - 1][1] = end - gProbeRanges[merged - 1][0];
        } else {
            gProbeRanges[merged][0] = gProbeRanges[i][0];
            gProbeRanges[merged][1] = gProbeRanges[i][1];
            merged++;
        }
    }
    gProbeRangeCount = merged;
    __atomic_store_n(&p->magic, SHENG_AUDIO_ACT_PROBE_MAGIC, __ATOMIC_RELEASE);
    p->pid = (int32_t)getpid();
    p->trigger_tid = (uint32_t)(uintptr_t)gProbeTriggerPort;
    p->start_host = host;
    p->base_main = gProbeBaseMain;
    p->base_coreaudio = gProbeBaseCa; p->span_coreaudio = gProbeSpanCa;
    p->base_audiotoolbox = gProbeBaseAt; p->span_audiotoolbox = gProbeSpanAt;
    pthread_t th;
    if (pthread_create(&th, NULL, probeThread, p) != 0) {
        __atomic_store_n(&p->done, 1u, __ATOMIC_RELEASE);
        actEvent(act, SHENG_AUDIO_EV_ACT_PROBE_DONE, mach_absolute_time(), 0, 0);
        if (gProbeTriggerPort) {mach_port_deallocate(mach_task_self(), gProbeTriggerPort); gProbeTriggerPort = 0;}
        atomic_store(&gProbeStarted, 2);
        return;
    }
    pthread_detach(th);
}
// NativeIOA2 transition profile: with ShengAudioOptionActuatorOnly the kernel's NativeIOA2Audio endpoints own
// playback/capture through stock audiomxd, while this plug-in keeps only the working Actuator haptics device.
// A migration-profile build sets SHENG_AUDIO_ACTUATOR_ONLY_DEFAULT=1 so no Speaker is advertised during the
// short window before the kernel service connects; once gControl is mapped, the kernel's option is authoritative
// (and a NativeIOA2 publish failure clears it, restoring the legacy ShengAudio device via announceDevices()).
#ifndef SHENG_AUDIO_ACTUATOR_ONLY_DEFAULT
#define SHENG_AUDIO_ACTUATOR_ONLY_DEFAULT 0
#endif
static int actuatorOnly(void) {
    return gControl ? (gControl->options & ShengAudioOptionActuatorOnly) != 0 : SHENG_AUDIO_ACTUATOR_ONLY_DEFAULT != 0;
}
static int haveDevice(void) {return !actuatorOnly();}
static void mapActuator(ShengAudioControl *c);
static void announceDevices(void);
static int objectExists(AudioObjectID o);
static void expectActuator(void);
static void setHostClock(void);
static void vaSettingsAsk(void);
static void vaSettingsGive(const struct mach_header_64 *h);
static void vaSetDiag(int32_t value);
static atomic_int gVaSettingsResult = 6;   // kVaSettingsNone until vaSettingsGive() records its outcome

// ---- Kernel service ------------------------------------------------------------------------------------------------------------
static int mapType(uint32_t type, void **out) {
    mach_vm_address_t address = 0;
    mach_vm_size_t size = 0;
    if (IOConnectMapMemory64(gConnect, type, mach_task_self(), &address, &size, kIOMapAnywhere) != kIOReturnSuccess) return -1;
    *out = (void *)(uintptr_t)address;
    return 0;
}
static int connectService(void) {
    if (gControl) return 0;
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(SHENG_AUDIO_CLASS));
    if (!service) return -1;
    kern_return_t kr = IOServiceOpen(service, mach_task_self(), 0, &gConnect);
    IOObjectRelease(service);
    if (kr != KERN_SUCCESS) return -1;
    void *control = NULL, *out = NULL, *in = NULL;
    if (mapType(ShengAudioMemoryControl, &control) || mapType(ShengAudioMemoryOutput, &out) || mapType(ShengAudioMemoryInput, &in)) {
        IOServiceClose(gConnect); gConnect = 0; return -1;
    }
    ShengAudioControl *c = control;
    if (c->magic != SHENG_AUDIO_MAGIC || c->version != SHENG_AUDIO_VERSION) {IOServiceClose(gConnect); gConnect = 0; return -1;}
    const int deviceBefore = haveDevice(), actuatorBefore = haveActuator();
    gOut = out; gIn = in; gControl = c;
    gZeroPeriod = c->zero_period_frames ? c->zero_period_frames : SHENG_AUDIO_RING_FRAMES;
    __atomic_store_n(&c->effects_mode, 0, __ATOMIC_RELEASE);
    gHostTicksPerFrame = (Float64)c->ticks_per_frame_q32 / 4294967296.0;
    setHostClock();
    mapActuator(c);
    if (haveActuator()) vaSettingsAsk();
    // If vaSettingsAsk() already ran before the service was available (expectActuator path), publish its result now.
    if (haveActuator()) vaSetDiag(atomic_load(&gVaSettingsResult));
    if (haveDevice() != deviceBefore || haveActuator() != actuatorBefore) announceDevices();
    return 0;
}

// The actuator: with the service's option the device is listed from here on, whatever becomes of its ring. The "haptics" ADT node
// makes iOS wait up to 8 s for the port of a device with UID "Actuator"; no device means lost vibrations or worse. The ring (memory
// type 3) needs a revision 2 block with its geometry and a header of this file's geometry on the same timeline; anything else leaves
// the device listed with its IO refused.
static void mapActuator(ShengAudioControl *c)
{
    if (!(c->options & ShengAudioOptionActuator)) return;
    atomic_store(&gActListed, 1);
    const ShengAudioRevision *r = (const ShengAudioRevision *)((const uint8_t *)c + SHENG_AUDIO_REVISION_OFFSET);
    if (r->magic != SHENG_AUDIO_REVISION_MAGIC || r->revision < 2 || r->actuator_frames != SHENG_AUDIO_ACT_RING_FRAMES ||
        r->actuator_rate != SHENG_AUDIO_ACT_RATE) {
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: actuator offered by a service of another geometry: listed, IO refused");
        return;
    }
    void *memory = NULL;
    if (mapType(ShengAudioMemoryActuator, &memory)) {
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: actuator offered but memory type 3 did not map: listed, IO refused");
        return;
    }
    ShengAudioActuatorControl *a = memory;
    if (a->magic != SHENG_AUDIO_ACT_MAGIC || a->version != SHENG_AUDIO_ACT_VERSION || a->rate != SHENG_AUDIO_ACT_RATE ||
        a->ring_frames != SHENG_AUDIO_ACT_RING_FRAMES || a->ticks_per_frame_q32 != c->ticks_per_frame_q32 ||
        a->anchor_host != c->out_anchor_host) {
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: actuator header of another geometry: listed, IO refused");
        return;
    }
    a->loads += 1;
    gActRing = (int16_t *)((uint8_t *)memory + SHENG_AUDIO_ACT_HEADER_BYTES);
    __atomic_store_n(&gAct, a, __ATOMIC_RELEASE);
    os_log_error(OS_LOG_DEFAULT, "ShengAudio: actuator device offered (UID " kActuatorUID ")");
}
// ---- VirtualAudio's actuator settings table on 27.x (24A446, UUID 6776A3C8-2BFF-3918-8FAA-0A284018EB88) ----------------------
// The iOS 27.0.1 iPhone17,1 OS image (043-70165-666.dmg) and the iPadOS 27.0.1 image (043-68950-668.dmg) carry the byte-identical
// /Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin/VirtualAudio (arm64e, 7,857,184 bytes, SHA-256
// e7a108fdd51d1e3f393ac2a7f7afe8a12dd6b55c058ae529e55a4b524ab53adb, same LC_UUID). With a "haptics" node in the device tree,
// VirtualAudio's routing database adds the Actuator virtual device and reads ActuatorSettingsFactory_Aspen's product table.
// On the iPad (J120 product 0x80ac7ae0) the table has no row: the factory's lazy initialiser (0x37f0a0: guard 0x755eb8, product enum
// from 0x31b728, table at 0x755dc0) throws std::logic_error("Invalid Product Type") inside the RoutingManager constructor, the
// ExceptionBarrier swallows it, and the routing layer stays uninitialised for the whole boot (no route, no volume HUD, no actuator
// port). The row for products without I/V sense is kind 1 at 0x755dc0 and format "dflt" at 0x755e10, the rest of the BSS static zero.
// Writing those two words and setting the guard before any caller runs the factory gives the actuator virtual device its ports
// {pact, pnul}. On iPhone17,1 (D93AP) MGGetProductType is 0xa6a1c12b from the 20-byte IODeviceTree:/product/product-id
// a351ffa1...6948: PlatformUtilities maps it to ProductID 0x2a, which the factory's switch accepts (bit 42) and initialises itself
// to the same kind 1 / "dflt" row; that build must not be patched. Both images share one UUID, so the UUID/segment check and the
// product value are checked separately; any other product or image is refused and never written. Beyond this static evidence the
// on-device VirtualAudio/actuator diagnostic (va_settings 7 / 2 / 4) is still required.
enum {
    kVaImageDoesNotMatch = 3, kVaProductOther = 4, kVaSettingsLate = 5, kVaSettingsGiven = 1, kVaSettingsPresent = 2, kVaSettingsNone = 6,
    kVaSettingsIosNative = 7
};
static const uint64_t kVaProductIpadJ120 = 0x80ac7ae0ull;
static const uint64_t kVaProductIphoneD93 = 0xa6a1c12bull;
static const uint64_t kVaFactoryLazy27 = 0x37f0a0ull;
static const uint64_t kVaGuard27 = 0x755eb8ull;
static const uint64_t kVaTable27 = 0x755dc0ull;
static const uint64_t kVaFormat27 = 0x755e10ull;
static const uint8_t kVaUuid27[16] = {0x67,0x76,0xa3,0xc8,0x2b,0xff,0x39,0x18,0x8f,0xaa,0x0a,0x28,0x40,0x18,0xeb,0x88};
static atomic_int gVaSettingsAsked, gVaSettingsDone;
static atomic_int gThrowHookState;   // 0 not tried, 1 installed, negative failed/not found
static uint64_t gVaProduct;
static const struct mach_header_64 *volatile gVaHeader27;
static uintptr_t gVaBase;
static void vaHookThrowAuth(const struct mach_header_64 *h, intptr_t slide);
static uint32_t vaImageMatches(const struct mach_header_64 *h) {
    const struct load_command *lc = (const void *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; ++i, lc = (const void *)((const uint8_t *)lc + lc->cmdsize))
        if (lc->cmd == LC_UUID) return !memcmp(((const struct uuid_command *)lc)->uuid, kVaUuid27, sizeof kVaUuid27);
    return 0;
}
static uint32_t vaImageCovers(const struct mach_header_64 *h, uint64_t address, uint64_t size) {
    if (!size || address + size < address) return 0;
    const struct load_command *lc = (const void *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; ++i, lc = (const void *)((const uint8_t *)lc + lc->cmdsize)) {
        if (lc->cmd != LC_SEGMENT_64) continue;
        const struct segment_command_64 *seg = (const void *)lc;
        if (seg->vmaddr <= address && address + size <= seg->vmaddr + seg->vmsize && address + size >= seg->vmaddr) return 1;
    }
    return 0;
}
static uint32_t vaSettingsLayoutOk(const struct mach_header_64 *h) {
    return h && vaImageMatches(h) && vaImageCovers(h, kVaFactoryLazy27, 4) &&
           vaImageCovers(h, kVaTable27, kVaGuard27 + 1 - kVaTable27);
}
static void vaSettingsSample(const struct mach_header_64 *h) {
    if (!gControl) return;
    ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
    diag->va_throw_hook = atomic_load(&gThrowHookState);
    if (!h) {diag->va_settings_image = 0; return;}
    if (!vaSettingsLayoutOk(h)) {diag->va_settings_image = -1; return;}
    diag->va_settings_image = 1;
    diag->va_settings_guard = __atomic_load_n((const volatile uint8_t *)((uintptr_t)h + (uintptr_t)kVaGuard27), __ATOMIC_ACQUIRE) & 1u;
    diag->va_settings_kind = *(const volatile uint32_t *)((uintptr_t)h + (uintptr_t)kVaTable27);
    diag->va_settings_format = *(const volatile uint32_t *)((uintptr_t)h + (uintptr_t)kVaFormat27);
}
static void vaSetDiag(int32_t value) {
    atomic_store(&gVaSettingsResult, value);
    if (gControl) ((ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET))->va_settings = value;
}
static void vaSettingsGive(const struct mach_header_64 *h) {
    if (!h || atomic_exchange(&gVaSettingsDone, 1)) return;
    // UUID 6776A3C8... identifies the 24A446 binary (identical bytes on iPhone17,1 iOS and iPadOS 27); also require the __TEXT
    // factory lazy initialiser and the __DATA BSS table/guard bytes to be mapped before reading or writing them.
    if (!vaSettingsLayoutOk(h)) {
        vaSetDiag(kVaImageDoesNotMatch);
        vaSettingsSample(h);
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: VirtualAudio is another build or layout (%d)", kVaImageDoesNotMatch);
        return;
    }
    vaSettingsSample(h);
    volatile uint8_t *guard = (volatile uint8_t *)((uintptr_t)h + (uintptr_t)kVaGuard27);
    if (gVaProduct == kVaProductIphoneD93) {
        // iPhone17,1 (D93AP, product-id a351ffa1...6948 in DeviceTree.d93ap): PlatformUtilities maps 0xa6a1c12b to ProductID 0x2a,
        // which ActuatorSettingsFactory_Aspen's switch accepts at 0x37f120 (bit 42) and initialises itself to kind 1 / "dflt".
        // Leave the BSS table to the factory; only record whether its guard is already set.
        const int present = (__atomic_load_n(guard, __ATOMIC_ACQUIRE) & 1u) != 0;
        if (present) {
            vaSetDiag(kVaSettingsPresent);
            os_log_error(OS_LOG_DEFAULT, "ShengAudio: VirtualAudio iPhone17,1 actuator settings already present");
        } else {
            vaSetDiag(kVaSettingsIosNative);
            os_log_error(OS_LOG_DEFAULT, "ShengAudio: VirtualAudio iPhone17,1 (0xa6a1c12b) handles actuator settings natively; table left alone");
        }
        return;
    }
    if (gVaProduct != kVaProductIpadJ120) {
        vaSetDiag(kVaProductOther);
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: VirtualAudio actuator table left alone: product 0x%llx", (unsigned long long)gVaProduct);
        return;
    }
    if (__atomic_load_n(guard, __ATOMIC_ACQUIRE) & 1u) {vaSetDiag(kVaSettingsPresent); os_log_error(OS_LOG_DEFAULT, "ShengAudio: VirtualAudio actuator settings already present"); return;}
    // The static is in BSS and is zero before its lazy initialiser. VirtualAudio's DeviceManager pointer is not at a known offset for
    // this build, so timing is recorded only through the guard and the os_log; the write is safe before any caller of 0x37f0a0.
    *(volatile uint32_t *)((uintptr_t)h + (uintptr_t)kVaTable27) = 1u;                 /* kind: no I/V sense */
    *(volatile uint32_t *)((uintptr_t)h + (uintptr_t)kVaFormat27) = (uint32_t)'dflt';     /* format word */
    __atomic_store_n(guard, (uint8_t)1, __ATOMIC_RELEASE);
    vaSetDiag(kVaSettingsGiven);
    vaSettingsSample(h);
    os_log_error(OS_LOG_DEFAULT, "ShengAudio: VirtualAudio actuator settings given (kind 1, dflt)");
}
static void vaSettingsAsk(void) {
    // dlsym returns a pointer signed for an arm64e indirect call.  Keep it for the call and use the stripped copy only as a
    // non-null check: calling the stripped integer would compile to xpaci followed by an authenticated blraaz and trap in audiomxd.
    void *const signed_symbol = dlsym(RTLD_DEFAULT, "MGGetProductType");
#if __has_feature(ptrauth_calls)
    const uintptr_t symbol = (uintptr_t)ptrauth_strip(signed_symbol, ptrauth_key_function_pointer);
#else
    const uintptr_t symbol = (uintptr_t)signed_symbol & (((uintptr_t)1 << 47) - 1);
#endif
    gVaProduct = symbol ? ((uint64_t (*)(void))signed_symbol)() : 0;
    if (atomic_exchange(&gVaSettingsAsked, 1)) return;
    const struct mach_header_64 *h = __atomic_load_n(&gVaHeader27, __ATOMIC_SEQ_CST);
    if (h) vaSettingsGive(h);
    else {vaSetDiag(0); vaSettingsSample(NULL);}   /* waiting for the image */
}
static void imageAddedSettings(const struct mach_header *h, intptr_t slide) {
    Dl_info info;
    if (h->magic != MH_MAGIC_64 || !dladdr(h, &info) || !info.dli_fname || !strstr(info.dli_fname, "VirtualAudio.plugin/")) return;
    __atomic_store_n(&gVaHeader27, (const struct mach_header_64 *)h, __ATOMIC_SEQ_CST);
    gVaBase = (uintptr_t)h;
    /* r26: the arm64e ___cxa_throw rebind fails PAC auth in audiomxd (braa x16,x17 at VirtualAudio 0x560188); leave the original slot. */
    (void)slide;
    if (atomic_load(&gVaSettingsAsked)) vaSettingsGive((const struct mach_header_64 *)h);
    else vaSettingsSample((const struct mach_header_64 *)h);
}
__attribute__((constructor)) static void watchAudioServerSettings(void) {_dyld_register_func_for_add_image(imageAddedSettings);}

// ---- r17 VirtualAudio routing serialization repair (iOS 27.0.1 24A446 MediaExperience) -------------------------------
// VirtualAudio refuses every route change until MediaExperience installs its serialization listener on VirtualAudio's plug-in
// object ('srzl'), and before that takes only six special UIDs (not ShengAudioDevice). MediaExperience sets 'srzl' and 'rwbu'
// exactly once at the end of FigVAEndpointManagerCreate and ignores the result; if the write lands before VirtualAudio's deferred
// initialisation finishes it is lost for the whole boot. r16 proved the 75 HAL property reads completed while neither device
// started IO ([audio-service] requests=0, [audio-haptics plug] io=0/0). MediaExperience 24A446 (arm64e) exports MXInitialize
// and has local symbols _vaemVADSerializationListener (0x1ae88e884) and _vaemReceiverWillBeUsedListener (0x1ae8f5d78).
// We verify MXInitialize and both listener function prologues byte-for-byte before synthesizing their signed pointers; the
// MediaExperience progress fields live in its gCMSM object (0x1e514e718): +0x64 is written after the one-shot set calls and
// +0x74 is the cached VirtualAudio plug-in id. Only when MediaExperience has returned from those calls, VirtualAudio's 'rctx'
// is present and 'srzl' is still zero do we set the two listeners through AudioObjectSetPropertyData. Never touches code pages.
enum {
    kVaSrzlStWaiting = 0, kVaSrzlStPresent = 1, kVaSrzlStTried = 2, kVaSrzlStDone = 3, kVaSrzlStNotReady = 4,
    kVaSrzlStNoSymbol = -2, kVaSrzlStCodeMismatch = -3, kVaSrzlStSetFailed = -4, kVaSrzlStNoThread = -5,
    kVaSrzlStNoProperty = -6
};
static const uint64_t kMx24Initialize = 0x1ae97aa5cULL;
static const uint8_t kMx24InitializeCode[16] = {
    0x88, 0x3e, 0x1b, 0xf0, 0x08, 0x45, 0x46, 0xf9, 0x1f, 0x05, 0x00, 0xb1, 0x41, 0x00, 0x00, 0x54};
static const uint64_t kMx24SerialListener = 0x1ae88e884ULL;
static const uint8_t kMx24SerialCode[16] = {
    0x7f, 0x23, 0x03, 0xd5, 0xff, 0x43, 0x01, 0xd1, 0xf4, 0x4f, 0x03, 0xa9, 0xfd, 0x7b, 0x04, 0xa9};
static const uint64_t kMx24ReceiverListener = 0x1ae8f5d78ULL;
static const uint8_t kMx24ReceiverCode[12] = {
    0xa0, 0x0b, 0x00, 0x90, 0x00, 0x40, 0x39, 0x91, 0x5c, 0xdb, 0x60, 0x14};
static const uint64_t kMx24CMSM = 0x1e514e718ULL;   /* MediaExperience gCMSM object; progress fields relative to it */
typedef OSStatus (*HalGetPropertyFn)(AudioObjectID, const AudioObjectPropertyAddress *, UInt32, const void *, UInt32 *, void *);
typedef OSStatus (*HalSetPropertyFn)(AudioObjectID, const AudioObjectPropertyAddress *, UInt32, const void *, UInt32, const void *);

static ShengAudioDiag *audioDiag(void) {
    return gControl ? (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET) : NULL;
}
static ShengAudioProbe *audioProbe(void) {
    return gControl ? (ShengAudioProbe *)((uint8_t *)gControl + SHENG_AUDIO_PROBE_OFFSET) : NULL;
}
static OSStatus halGetProperty(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope, UInt32 qs, const void *q,
                               UInt32 *size, void *data) {
    void *const signed_symbol = dlsym(RTLD_DEFAULT, "AudioObjectGetPropertyData");
#if __has_feature(ptrauth_calls)
    const uintptr_t symbol = signed_symbol ? (uintptr_t)ptrauth_strip(signed_symbol, ptrauth_key_function_pointer) : 0;
    HalGetPropertyFn fn = (HalGetPropertyFn)signed_symbol;
#else
    const uintptr_t symbol = (uintptr_t)signed_symbol & (((uintptr_t)1 << 47) - 1);
    HalGetPropertyFn fn = (HalGetPropertyFn)symbol;
#endif
    if (!symbol) return kAudioHardwareBadObjectError;
    const AudioObjectPropertyAddress a = {s, scope, kAudioObjectPropertyElementMain};
    return fn(o, &a, qs, q, size, data);
}
static OSStatus halSetProperty(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope, UInt32 size, const void *data) {
    void *const signed_symbol = dlsym(RTLD_DEFAULT, "AudioObjectSetPropertyData");
#if __has_feature(ptrauth_calls)
    const uintptr_t symbol = signed_symbol ? (uintptr_t)ptrauth_strip(signed_symbol, ptrauth_key_function_pointer) : 0;
    HalSetPropertyFn fn = (HalSetPropertyFn)signed_symbol;
#else
    const uintptr_t symbol = (uintptr_t)signed_symbol & (((uintptr_t)1 << 47) - 1);
    HalSetPropertyFn fn = (HalSetPropertyFn)symbol;
#endif
    if (!symbol) return kAudioHardwareBadObjectError;
    const AudioObjectPropertyAddress a = {s, scope, kAudioObjectPropertyElementMain};
    return fn(o, &a, 0, NULL, size, data);
}
static OSStatus halGetU32(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope, uint32_t *value) {
    UInt32 size = sizeof *value;
    const OSStatus r = halGetProperty(o, s, scope, 0, NULL, &size, value);
    return r ? r : size == sizeof *value ? 0 : kAudioHardwareBadPropertySizeError;
}
// Read-only probes for a VirtualAudio deferred initialisation stuck at state 1: does CoreAudio know the virtual devices
// (their ids resolved by UID), and did the routing layer take (hog) our HAL devices? Safe properties of the system object
// and our own devices only; never a custom property of the VirtualAudio plug-in object before 'vain' opens.
static AudioObjectID vaVadByUID(CFStringRef uid) {
    if (!uid) return kAudioObjectUnknown;
    AudioObjectID id = kAudioObjectUnknown;
    AudioValueTranslation t = {&uid, sizeof uid, &id, sizeof id};
    UInt32 size = sizeof t;
    const OSStatus status = halGetProperty(1, 'duid', kAudioObjectPropertyScopeGlobal, 0, NULL, &size, &t);
    if (status || size != sizeof t) return kAudioObjectUnknown;
    return id;
}
static int32_t vaHogState(AudioObjectID o) {
    if (o == kAudioObjectUnknown) return -2;
    uint32_t owner = 0;
    UInt32 size = sizeof owner;
    const OSStatus status = halGetProperty(o, 'oink', kAudioObjectPropertyScopeGlobal, 0, NULL, &size, &owner);
    if (status || size != sizeof owner) return -2;
    const int32_t pid = (int32_t)owner;
    return pid == (int32_t)getpid() ? 1 : pid == -1 ? 0 : -1;
}
static void vaCoreProbe(ShengAudioDiag *diag) {
    if (!diag) return;
    AudioObjectID list[64];
    UInt32 size = sizeof list;
    if (!halGetProperty(1, 'dev#', kAudioObjectPropertyScopeGlobal, 0, NULL, &size, list) && size <= sizeof list)
        diag->va_devices = size / (UInt32)sizeof(AudioObjectID);
    else diag->va_devices = 0xffffffffu;
    diag->va_vad_default = vaVadByUID(CFSTR("VirtualAudioDevice_Default"));
    diag->va_vad_actuator = vaVadByUID(CFSTR("VirtualAudioDevice_Actuator"));
    diag->va_hog_device = vaHogState(vaVadByUID(CFSTR(kDeviceUID)));
    diag->va_hog_actuator = vaHogState(vaVadByUID(CFSTR(kActuatorUID)));
}
typedef Boolean (*HalHasPropertyFn)(AudioObjectID, const AudioObjectPropertyAddress *);
typedef OSStatus (*HalIsSettableFn)(AudioObjectID, const AudioObjectPropertyAddress *, Boolean *);
typedef OSStatus (*HalGetPropertySizeFn)(AudioObjectID, const AudioObjectPropertyAddress *, UInt32, const void *, UInt32 *);
static int halHasProperty(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope) {
    void *const signed_symbol = dlsym(RTLD_DEFAULT, "AudioObjectHasProperty");
#if __has_feature(ptrauth_calls)
    const uintptr_t symbol = signed_symbol ? (uintptr_t)ptrauth_strip(signed_symbol, ptrauth_key_function_pointer) : 0;
#else
    const uintptr_t symbol = (uintptr_t)signed_symbol & (((uintptr_t)1 << 47) - 1);
#endif
    if (!symbol) return -1;
    const AudioObjectPropertyAddress a = {s, scope, kAudioObjectPropertyElementMain};
    return ((HalHasPropertyFn)signed_symbol)(o, &a) ? 1 : 0;
}
static OSStatus halIsSettable(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope, int *settable) {
    if (settable) *settable = 0;
    void *const signed_symbol = dlsym(RTLD_DEFAULT, "AudioObjectIsPropertySettable");
#if __has_feature(ptrauth_calls)
    const uintptr_t symbol = signed_symbol ? (uintptr_t)ptrauth_strip(signed_symbol, ptrauth_key_function_pointer) : 0;
#else
    const uintptr_t symbol = (uintptr_t)signed_symbol & (((uintptr_t)1 << 47) - 1);
#endif
    if (!symbol) return kAudioHardwareBadObjectError;
    const AudioObjectPropertyAddress a = {s, scope, kAudioObjectPropertyElementMain};
    Boolean value = 0;
    const OSStatus status = ((HalIsSettableFn)signed_symbol)(o, &a, &value);
    if (settable) *settable = value ? 1 : 0;
    return status;
}
static OSStatus halGetPropertySize(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope, UInt32 *size) {
    if (size) *size = 0;
    void *const signed_symbol = dlsym(RTLD_DEFAULT, "AudioObjectGetPropertyDataSize");
#if __has_feature(ptrauth_calls)
    const uintptr_t symbol = signed_symbol ? (uintptr_t)ptrauth_strip(signed_symbol, ptrauth_key_function_pointer) : 0;
#else
    const uintptr_t symbol = (uintptr_t)signed_symbol & (((uintptr_t)1 << 47) - 1);
#endif
    if (!symbol) return kAudioHardwareBadObjectError;
    const AudioObjectPropertyAddress a = {s, scope, kAudioObjectPropertyElementMain};
    return ((HalGetPropertySizeFn)signed_symbol)(o, &a, 0, NULL, size);
}
static AudioObjectID halVirtualAudioPluginDiag(OSStatus *status_out, UInt32 *size_out) {
    CFStringRef key = CFSTR("com.apple.audio.CoreAudio.VirtualAudio");
    AudioObjectID id = kAudioObjectUnknown;
    AudioValueTranslation t = {&key, sizeof key, &id, sizeof id};
    UInt32 size = sizeof t;
    const OSStatus status = halGetProperty(1 /* kAudioObjectSystemObject */, 'pibi', kAudioObjectPropertyScopeGlobal, 0, NULL, &size, &t);
    if (status_out) *status_out = status;
    if (size_out) *size_out = size;
    if (status || size != sizeof t) return kAudioObjectUnknown;
    return id;
}
static int halSerializationRead(AudioObjectID va, uint64_t listener[2], OSStatus *status_out) {
    listener[0] = listener[1] = 0;
    UInt32 size = sizeof(uint64_t) * 2;
    const OSStatus status = va ? halGetProperty(va, 'srzl', kAudioObjectPropertyScopeGlobal, 0, NULL, &size, listener)
                               : kAudioHardwareBadObjectError;
    if (status_out) *status_out = status;
    if (status || size != sizeof(uint64_t) * 2) return -1;
    return (listener[0] || listener[1]) ? 1 : 0;
}
// ---- Route probe (ported from PaganiAudioPlugIn.c pagani_audio_probe_route) ------------------------------------------------
// Read-only through the CoreAudio HAL, called from the repair thread after VirtualAudio deferred init completes
// (never under gLock: the HAL's answer to 'vold' comes back into this plug-in). Fills ShengAudioProbe for BootLog's
// [audio-probe] row. 'vold' says whether the HAL finds the output volume control on our device (VirtualAudio's
// Thunderbolt port only gets one then); 'vcsp' is what MediaExperience reads for CurrentRouteHasVolumeControl (0 = no
// volume HUD); 'aprc'/'prts'/'ptyp' say whether the routing layer activated our Thunderbolt output port ('ptbo').
static int vaProbeSerialization(AudioObjectID va) {
    uint64_t listener[2] = {0, 0};
    OSStatus status = 0;
    const int present = halSerializationRead(va, listener, &status);
    return present;
}
static OSStatus vaProbeConnected(AudioObjectID va, uint32_t *count, uint32_t *first, int *thunderbolt) {
    CFTypeRef list = NULL;
    UInt32 size = sizeof list;
    if (!va) return kAudioHardwareBadObjectError;
    OSStatus r = halGetProperty(va, 'prts', kAudioObjectPropertyScopeOutput, 0, NULL, &size, &list);
    if (r || size != sizeof list || !list) return r ? r : kAudioHardwareBadPropertySizeError;
    if (CFGetTypeID(list) == CFArrayGetTypeID()) {
        const CFIndex n = CFArrayGetCount(list);
        *count = (uint32_t)n;
        for (CFIndex k = 0; k < n && k < 16; ++k) {
            CFNumberRef number = CFArrayGetValueAtIndex(list, k);
            SInt32 port = 0;
            uint32_t type = 0;
            if (!number || CFGetTypeID(number) != CFNumberGetTypeID() || !CFNumberGetValue(number, kCFNumberSInt32Type, &port) || !port ||
                halGetU32((AudioObjectID)port, 'ptyp', kAudioObjectPropertyScopeGlobal, &type)) continue;
            if (!*first) *first = type;
            if (type == 'ptbo') *thunderbolt = 1;
        }
    } else {
        r = kAudioHardwareUnspecifiedError;
    }
    CFRelease(list);
    return r;
}
static uint32_t vaProbeWhy(int serial, int hog, OSStatus connStatus, uint32_t conn, int thunderbolt) {
    const uint32_t c0 = serial > 0 ? 'S' : serial == 0 ? 's' : '?';
    const uint32_t c1 = hog == 1 ? 'H' : hog == 0 ? 'h' : hog == -1 ? 'x' : '?';
    const uint32_t c2 = connStatus ? '?' : conn > 9 ? '+' : '0' + conn;
    const uint32_t c3 = thunderbolt ? 'T' : 't';
    return c0 << 24 | c1 << 16 | c2 << 8 | c3;
}
static OSStatus vaProbePorts(AudioObjectID va, uint32_t *count, uint32_t types[2]) {
    CFTypeRef list = NULL;
    UInt32 size = sizeof list;
    OSStatus r = halGetProperty(va, 'aprc', kAudioObjectPropertyScopeOutput, 0, NULL, &size, &list);
    if (r || size != sizeof list || !list) return r ? r : kAudioHardwareBadPropertySizeError;
    if (CFGetTypeID(list) == CFArrayGetTypeID()) {
        for (CFIndex i = 0; i < CFArrayGetCount(list); ++i) {
            CFDictionaryRef d = CFArrayGetValueAtIndex(list, i);
            if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID()) continue;
            CFStringRef uid = CFDictionaryGetValue(d, CFSTR("device UID"));
            CFArrayRef ports = CFDictionaryGetValue(d, CFSTR("output ports"));
            if (!uid || CFGetTypeID(uid) != CFStringGetTypeID() || CFStringCompare(uid, CFSTR("VirtualAudioDevice_Default"), 0) ||
                !ports || CFGetTypeID(ports) != CFArrayGetTypeID()) continue;
            *count = (uint32_t)CFArrayGetCount(ports);
            for (CFIndex k = 0; k < CFArrayGetCount(ports) && k < 2; ++k) {
                CFNumberRef n = CFArrayGetValueAtIndex(ports, k);
                SInt32 port = 0;
                uint32_t type = 0;
                if (n && CFGetTypeID(n) == CFNumberGetTypeID() && CFNumberGetValue(n, kCFNumberSInt32Type, &port) && port &&
                    !halGetU32((AudioObjectID)port, 'ptyp', kAudioObjectPropertyScopeGlobal, &type)) types[k] = type;
            }
            break;
        }
    } else {
        r = kAudioHardwareUnspecifiedError;
    }
    CFRelease(list);
    return r;
}
/* AudioToolbox's HapticServerManager::HapticsVADRoutedToActuator() reads 'dacp' (global scope) on the Actuator VAD,
 * a CFArray of port IDs, and tests each port's 'ptyp' for 'pact'.  Report that same read-only view so BootLog can
 * separate an actuator-routing readiness deferral from a later UIKit/CoreHaptics/feedback-mode issue. */
static OSStatus vaProbeActuatorRoute(AudioObjectID act, uint32_t *ports, uint32_t *firstType, int *pact) {
    *ports = 0;
    *firstType = 0;
    *pact = 0;
    if (!act) return kAudioHardwareBadObjectError;
    CFTypeRef list = NULL;
    UInt32 size = sizeof list;
    OSStatus r = halGetProperty(act, 'dacp', kAudioObjectPropertyScopeGlobal, 0, NULL, &size, &list);
    if (r || size != sizeof list || !list) return r ? r : kAudioHardwareBadPropertySizeError;
    if (CFGetTypeID(list) == CFArrayGetTypeID()) {
        const CFIndex n = CFArrayGetCount(list);
        *ports = n > 0xffff ? 0xffffu : (uint32_t)n;
        for (CFIndex k = 0; k < n && k < 32; ++k) {
            CFNumberRef number = CFArrayGetValueAtIndex(list, k);
            SInt32 port = 0;
            if (!number || CFGetTypeID(number) != CFNumberGetTypeID() ||
                !CFNumberGetValue(number, kCFNumberSInt32Type, &port) || !port) continue;
            uint32_t type = 0;
            if (halGetU32((AudioObjectID)port, 'ptyp', kAudioObjectPropertyScopeGlobal, &type)) continue;
            if (!*firstType) *firstType = type;
            if (type == 'pact') *pact = 1;
        }
    } else {
        r = kAudioHardwareUnspecifiedError;
    }
    CFRelease(list);
    return r;
}
static void vaRouteProbe(ShengAudioDiag *diag, AudioObjectID va) {
    ShengAudioProbe *p = audioProbe();
    if (!p || !va) return;
    AudioObjectID list[64];
    UInt32 size = sizeof list;
    const uint32_t devices = halGetProperty(1, 'dev#', kAudioObjectPropertyScopeGlobal, 0, NULL, &size, list) ? 0
                             : size / (UInt32)sizeof(AudioObjectID);
    const AudioObjectID ours = vaVadByUID(CFSTR(kDeviceUID));
    const AudioObjectID vad = vaVadByUID(CFSTR("VirtualAudioDevice_Default"));
    const AudioObjectID act = vaVadByUID(CFSTR("VirtualAudioDevice_Actuator"));
    uint32_t dacpPorts = 0, dacpType = 0;
    int dacpPact = 0;
    const OSStatus dacp_status = vaProbeActuatorRoute(act, &dacpPorts, &dacpType, &dacpPact);
    int32_t vold = -1, running = -1;
    uint32_t value = 0;
    if (ours) {
        vold = halHasProperty(ours, 'vold', kAudioObjectPropertyScopeOutput);
        if (!halGetU32(ours, 'gone', kAudioObjectPropertyScopeGlobal, &value)) running = value != 0;
    }
    uint32_t vcsp = 0, category = 0, mode = 0, volume = 0xffffffffu;
    const OSStatus vcsp_status = vad ? halGetU32(vad, 'vcsp', kAudioObjectPropertyScopeOutput, &vcsp) : kAudioHardwareBadObjectError;
    Float32 scalar = 0;
    size = sizeof scalar;
    if (vad && !halGetProperty(vad, 'volm', kAudioObjectPropertyScopeOutput, 0, NULL, &size, &scalar) && size == sizeof scalar &&
        scalar >= 0 && scalar <= 1) volume = (uint32_t)(scalar * 1000.0f + 0.5f);
    uint32_t outPorts = 0, types[2] = {0, 0};
    OSStatus ports_status = kAudioHardwareBadObjectError;
    if (!halGetU32(va, 'rctx', kAudioObjectPropertyScopeGlobal, &category)) {
        if (halGetU32(va, 'inpm', kAudioObjectPropertyScopeGlobal, &mode)) mode = 0;
        ports_status = vaProbePorts(va, &outPorts, types);
    } else {
        category = 0;
    }
    if (!outPorts) {
        // No active output port: t0/t1 say why (see ShengAudioAbi.h / PaganiAudio README).
        uint32_t connected = 0, first = 0;
        int thunderbolt = 0;
        const OSStatus conn_status = vaProbeConnected(va, &connected, &first, &thunderbolt);
        types[0] = conn_status ? 0 : first;
        types[1] = vaProbeWhy(vaProbeSerialization(va), vaHogState(ours), conn_status, connected, thunderbolt);
    }
    p->devices = devices;
    p->va_plugin = va;
    p->vad = vad;
    p->ours = ours;
    p->vold = vold;
    p->running = running;
    p->vcsp_status = vcsp_status;
    p->vcsp = vcsp;
    p->category = category;
    p->mode = mode;
    p->ports_status = ports_status;
    p->out_ports = outPorts;
    p->port_type[0] = types[0];
    p->port_type[1] = types[1];
    p->volume_milli = volume;
    p->act_vad = act;
    p->dacp_status = dacp_status;
    p->dacp_ports = dacpPorts;
    p->dacp_type = dacpType;
    p->dacp_pact = dacpPact;
    p->count += 1;
    if (diag) diag->va_hog_device = vaHogState(ours);
}
static uint64_t halSignFunction(uintptr_t address) {
#if __has_feature(ptrauth_calls)
    return (uint64_t)(uintptr_t)ptrauth_sign_unauthenticated((void *)address, ptrauth_key_function_pointer, 0);
#else
    return (uint64_t)address;
#endif
}
static void *srzlRepairThread(void *arg) {
    (void)arg;
    uintptr_t mx = 0;
    uintptr_t slide = 0;
    for (uint32_t i = 0;; ++i) {
        struct timespec req = i < 120 ? (struct timespec){.tv_sec = 0, .tv_nsec = 250 * 1000 * 1000}
                                      : (struct timespec){.tv_sec = 1, .tv_nsec = 0};
        struct timespec rem = {0, 0};
        int sleep_rc;
        while ((sleep_rc = nanosleep(&req, &rem)) != 0 && errno == EINTR) req = rem;
        ShengAudioDiag *diag = audioDiag();
        if (diag) {
            diag->va_iterations = i + 1;
            diag->va_step = 1;
            if (sleep_rc != 0) diag->va_sleep_failures += 1;
        }
        vaSettingsSample(__atomic_load_n(&gVaHeader27, __ATOMIC_SEQ_CST));
        if (!mx) {
            void *const signed_symbol = dlsym(RTLD_DEFAULT, "MXInitialize");
#if __has_feature(ptrauth_calls)
            mx = signed_symbol ? (uintptr_t)ptrauth_strip(signed_symbol, ptrauth_key_function_pointer) : 0;
#else
            mx = (uintptr_t)signed_symbol & (((uintptr_t)1 << 47) - 1);
#endif
            if (!mx) {if (diag) {diag->va_srzl_state = kVaSrzlStNoSymbol; diag->va_exit_reason = 1;} return NULL;}
            Dl_info info = {};
            if (!dladdr((const void *)mx, &info) || !info.dli_fname || !strstr(info.dli_fname, "MediaExperience")) {
                if (diag) {diag->va_srzl_state = kVaSrzlStCodeMismatch; diag->va_exit_reason = 2;}
                return NULL;
            }
            if (memcmp((const void *)mx, kMx24InitializeCode, sizeof kMx24InitializeCode) != 0) {
                if (diag) {diag->va_srzl_state = kVaSrzlStCodeMismatch; diag->va_exit_reason = 3;}
                return NULL;
            }
            slide = mx - (uintptr_t)kMx24Initialize;
        }
        const uintptr_t cmsm = (uintptr_t)slide + (uintptr_t)kMx24CMSM;
        const uint32_t session = *(const volatile uint32_t *)cmsm;
        const uint32_t serialDone = *(const volatile uint32_t *)(cmsm + 0x64) | *(const volatile uint32_t *)(cmsm + 0x68);
        const uint32_t plugin = *(const volatile uint32_t *)(cmsm + 0x74);
        if (diag) {
            diag->va_progress = (plugin ? 1u : 0u) | (serialDone ? 2u : 0u);
            diag->va_gcmsm_session = session;
            diag->va_gcmsm_plugin = plugin;
        }
        AudioObjectID va = plugin ? (AudioObjectID)plugin : kAudioObjectUnknown;
        if (!va) {
            OSStatus pibi_status = 0;
            UInt32 pibi_size = 0;
            va = halVirtualAudioPluginDiag(&pibi_status, &pibi_size);
            if (diag) {
                diag->va_pibi_status = pibi_status;
                diag->va_pibi_size = pibi_size;
                diag->va_pibi_id = va;
            }
        }
        if (!va) {if (diag) diag->va_step = 2; continue;}
        // VirtualAudio's deferred initialization is asynchronous (it can wait up to ~8 s for the actuator
        // port). Its HasProperty/SetPropertyData paths throw/return unknown property until state == 2.
        // 'vain' is the read-only query that bypasses that check and returns 0 only when initialized.
        // Do not touch 'srzl', 'rwbu' or 'rctx' before this gate opens: an early call can poison CoreAudio's
        // cached custom-property list for the plugin object for the rest of the boot.
        uint32_t vain = ~0u;
        const OSStatus vain_status = halGetU32(va, 'vain', kAudioObjectPropertyScopeGlobal, &vain);
        if (diag) {diag->va_vain_status = vain_status; diag->va_vain_value = vain;}
        if (vain_status != 0 || vain != 0) {
            if (diag) {
                diag->va_srzl_state = kVaSrzlStNotReady;
                diag->va_step = 3;
                if (i < 8 || (i & 7u) == 0) vaCoreProbe(diag);
            }
            continue;
        }
        // r30: once initialized, keep sampling CoreAudio's device list/virtual device ids/hog state;
        // after the serialization repair succeeds the loop only refreshes this probe.
        if (diag && (diag->va_srzl_state == kVaSrzlStPresent || diag->va_srzl_state == kVaSrzlStDone)) {
            diag->va_step = 8;
            vaCoreProbe(diag);
            vaRouteProbe(diag, va);
            continue;
        }
        if (diag) {
            diag->va_step = 4;
            vaCoreProbe(diag);
        }
        const int has = halHasProperty(va, 'srzl', kAudioObjectPropertyScopeGlobal);
        int settable = 0;
        const OSStatus settable_status = halIsSettable(va, 'srzl', kAudioObjectPropertyScopeGlobal, &settable);
        UInt32 prop_size = 0;
        const OSStatus size_status = halGetPropertySize(va, 'srzl', kAudioObjectPropertyScopeGlobal, &prop_size);
        if (diag) {
            diag->va_has_srzl = has;
            diag->va_settable_srzl = settable_status ? -1 : (settable ? 1 : 0);
            diag->va_getsize_status = size_status;
            diag->va_getsize = prop_size;
        }
        if (has != 1 || settable_status != 0 || !settable || size_status != 0 || prop_size != 16) {
            if (diag) diag->va_srzl_state = kVaSrzlStNoProperty;
            continue;
        }
        if (diag) diag->va_step = 5;
        uint64_t listener[2] = {0, 0};
        OSStatus read_status = 0;
        const int present = halSerializationRead(va, listener, &read_status);
        if (diag) {
            diag->va_readback_status = read_status;
            diag->va_srzl_before = present > 0 ? 1u : 0u;
        }
        if (present > 0) {
            if (diag) {diag->va_srzl_state = kVaSrzlStPresent; diag->va_srzl_after = 1; diag->va_step = 7;}
            os_log_error(OS_LOG_DEFAULT, "ShengAudio: srzl repair: listener already present on plug-in %u", va);
            continue;
        }
        uint32_t category = 0;
        const OSStatus rctx_status = halGetU32(va, 'rctx', kAudioObjectPropertyScopeGlobal, &category);
        if (diag) diag->va_rctx = rctx_status ? 0 : category;
        // Verify both listener prologues before synthesizing signed pointers.
        const uintptr_t serialAddr = (uintptr_t)slide + (uintptr_t)kMx24SerialListener;
        const uintptr_t receiverAddr = (uintptr_t)slide + (uintptr_t)kMx24ReceiverListener;
        if (memcmp((const void *)serialAddr, kMx24SerialCode, sizeof kMx24SerialCode) != 0 ||
            memcmp((const void *)receiverAddr, kMx24ReceiverCode, sizeof kMx24ReceiverCode) != 0) {
            if (diag) {diag->va_srzl_state = kVaSrzlStCodeMismatch; diag->va_exit_reason = 4;}
            return NULL;
        }
        if (diag) {diag->va_srzl_state = kVaSrzlStTried; diag->va_step = 6; diag->va_srzl_attempts += 1;}
        const uint64_t serialListener[2] = {halSignFunction(serialAddr), 0};
        const uint64_t receiverListener[2] = {halSignFunction(receiverAddr), 0};
        const OSStatus r1 = halSetProperty(va, 'srzl', kAudioObjectPropertyScopeGlobal, sizeof serialListener, serialListener);
        const OSStatus r2 = halSetProperty(va, 'rwbu', kAudioObjectPropertyScopeGlobal, sizeof receiverListener, receiverListener);
        uint64_t readback[2] = {0, 0};
        OSStatus readback_status = 0;
        const int after = halSerializationRead(va, readback, &readback_status);
        if (diag) {
            diag->va_srzl_status = r1;
            diag->va_rwbu_status = r2;
            diag->va_srzl_after = after > 0 ? 1u : 0u;
            diag->va_readback_status = readback_status;
            diag->va_step = 7;
        }
        if (!r1 && !r2) {
            if (diag) {diag->va_srzl_state = kVaSrzlStDone; diag->va_srzl_after = after > 0 ? 1u : 2u; diag->va_exit_reason = 0;}
            os_log_error(OS_LOG_DEFAULT, "ShengAudio: srzl repair: srzl %d rwbu %d, readback %d (status %d), rctx '%c%c%c%c', it %u",
                         (int)r1, (int)r2, after, (int)readback_status, (char)(category >> 24), (char)(category >> 16),
                         (char)(category >> 8), (char)category, i + 1);
            continue;
        }
        if (diag) {diag->va_srzl_state = kVaSrzlStSetFailed; diag->va_exit_reason = 5;}
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: srzl repair attempt %u: srzl %d rwbu %d, listener now %d, rctx '%c%c%c%c'",
                     diag ? diag->va_srzl_attempts : 0, (int)r1, (int)r2, after, (char)(category >> 24), (char)(category >> 16),
                     (char)(category >> 8), (char)category);
    }
}
static void startSrzlRepair(void) {
    static atomic_int started;
    if (atomic_exchange(&started, 1)) return;
    pthread_t thread;
    if (pthread_create(&thread, NULL, srzlRepairThread, NULL) == 0) pthread_detach(thread);
    else if (gControl) audioDiag()->va_srzl_state = kVaSrzlStNoThread;
}

// No service yet when the audio server initialises the plug-in (the kernel thread is still bringing the path up): the option is out of
// reach, so ask what VirtualAudio's deferred initialisation is about to ask in this same process, MGGetBoolAnswer("cBy4BcYs5YWtFHbBpt4C6A",
// the obfuscated key of DeviceSupportsHaptics). Only on this failure path; with the service its option decides and nothing is asked.
static void expectActuator(void) {
    void *const signed_symbol = dlsym(RTLD_DEFAULT, "MGGetBoolAnswer");
#if __has_feature(ptrauth_calls)
    const uintptr_t symbol = (uintptr_t)ptrauth_strip(signed_symbol, ptrauth_key_function_pointer);
#else
    const uintptr_t symbol = (uintptr_t)signed_symbol & (((uintptr_t)1 << 47) - 1);
#endif
    if (!symbol || !((Boolean (*)(CFStringRef))signed_symbol)(CFSTR("cBy4BcYs5YWtFHbBpt4C6A"))) return;
    atomic_store(&gActListed, 1);
    os_log_error(OS_LOG_DEFAULT, "ShengAudio: no service but iOS expects the actuator: listed, IO refused");
}
static kern_return_t call(uint32_t selector) {return gConnect ? IOConnectCallScalarMethod(gConnect, selector, NULL, 0, NULL, NULL) : KERN_FAILURE;}

// CoreAudio's host clock frequency is a constant of 24 MHz (Apple's timer) that its IO clock and IO thread read directly; this board's timer
// runs at 19.2 MHz, so the audio server's IO cycles came 25 % late (i546), and each recording fell silent from about 1.0 to 1.8 s until its
// clock caught up (i548 to i551; gone with the constant set, i552). AudioGetHostClockFrequency loads it with adrp and ldr d0: the address
// is taken from those two instructions and the service sets the constant (on the shared page it cannot be written from here).
static void setHostClock(void) {
    ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
    // dlsym signs the pointer for an arm64e caller: the code is read through the stripped address and called through the signed one
    // (an arm64 build sees the signature bits only in an arm64e server, and neither reads nor calls through them).
    void *const signed_symbol = dlsym(RTLD_DEFAULT, "AudioGetHostClockFrequency");
#if __has_feature(ptrauth_calls)
    const uintptr_t symbol = (uintptr_t)ptrauth_strip(signed_symbol, ptrauth_key_function_pointer);
    Float64 (*frequency)(void) = (Float64 (*)(void))signed_symbol;
#else
    const uintptr_t symbol = (uintptr_t)signed_symbol & (((uintptr_t)1 << 47) - 1);
    Float64 (*frequency)(void) = (Float64 (*)(void))symbol;
#endif
    if (!symbol) {diag->host_clock_result = -1; return;}
    const uint32_t *code = (const uint32_t *)symbol, adrp = code[0], ldr = code[1];
    if ((adrp & 0x9f000000u) != 0x90000000u || (ldr & 0xffc00000u) != 0xfd400000u || ((ldr >> 5) & 31) != (adrp & 31)) {
        diag->host_clock_result = -1;
        return;
    }
    int64_t page = (int64_t)(((adrp >> 5) & 0x7ffffu) << 2 | ((adrp >> 29) & 3u));
    if (page & (1 << 20)) page -= 1 << 21;
    const uint64_t address = ((uintptr_t)code & ~(uintptr_t)0xfff) + (uint64_t)(page << 12) + ((ldr >> 10) & 0xfffu) * 8;
    const kern_return_t r = IOConnectCallScalarMethod(gConnect, ShengAudioSetHostClock, &address, 1, NULL, NULL);
    diag->host_clock_result = r;
    diag->host_clock = (uint32_t)frequency();
}

// ---- Helpers ---------------------------------------------------------------------------------------------------------------------
static AudioStreamBasicDescription format(UInt32 channels) {
    AudioStreamBasicDescription f = {0};
    f.mSampleRate = kRate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    f.mBytesPerPacket = 4 * channels; f.mFramesPerPacket = 1; f.mBytesPerFrame = 4 * channels;
    f.mChannelsPerFrame = channels; f.mBitsPerChannel = 32;
    return f;
}
#define REPLY(type, value) do { if (inDataSize < sizeof(type)) return kAudioHardwareBadPropertySizeError; *(type *)outData = (value); *outDataSize = sizeof(type); return 0; } while (0)
#define REPLY_STR(text) REPLY(CFStringRef, CFSTR(text))
static UInt32 periodFrames(void) {return gControl && gControl->period_frames ? gControl->period_frames : SHENG_AUDIO_PERIOD_FRAMES;}
#if !TARGET_OS_OSX
static UInt32 latencyFrames(void) {return gControl ? gControl->lead_frames : 2 * periodFrames();}
#endif
static UInt32 outputLatencyFrames(void) {
#if TARGET_OS_OSX
    // On macOS, lead_frames is the ring write-ahead (SafetyOffset); DeviceLatency reports only post-playhead DSP/I2S/DAC delay.
    return periodFrames();
#else
    return latencyFrames();
#endif
}
static UInt32 outputSafetyOffsetFrames(void) {
#if TARGET_OS_OSX
    return gControl && gControl->lead_frames ? gControl->lead_frames : 3 * periodFrames();
#else
    return latencyFrames() + 2 * periodFrames();
#endif
}
static UInt32 inputLatencyFrames(void) {
#if TARGET_OS_OSX
    return periodFrames();
#else
    return SHENG_AUDIO_MIC_LATENCY_FRAMES;
#endif
}
static UInt32 inputSafetyOffsetFrames(void) {
#if TARGET_OS_OSX
    return gControl && gControl->in_lead_frames ? gControl->in_lead_frames : periodFrames();
#else
    return SHENG_AUDIO_MIC_SAFETY_FRAMES;
#endif
}

// ---- IUnknown --------------------------------------------------------------------------------------------------------------------
static HRESULT QueryInterface(void *self, REFIID uuid, LPVOID *out);
static ULONG AddRef(void *self) {(void)self; return atomic_fetch_add(&gRefs, 1) + 1;}
static ULONG Release(void *self) {(void)self; UInt32 r = atomic_load(&gRefs); if (r) r = atomic_fetch_sub(&gRefs, 1) - 1; return r;}

// Connects at once, so the service sees the audio server load the plug-in; a failure here is retried at the first StartIO.
static OSStatus Initialize(AudioServerPlugInDriverRef d, AudioServerPlugInHostRef host) {
    (void)d;
    gHost = host;
    pthread_mutex_lock(&gLock);
    const int connected = connectService();
    pthread_mutex_unlock(&gLock);
    if (connected) expectActuator();
    if (haveActuator()) vaSettingsAsk();
    startSrzlRepair();
    os_log_error(OS_LOG_DEFAULT, "ShengAudio: loaded, service %{public}s", connected ? "not connected" : "connected");
    if (gControl) {
        ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
        diag->loads += 1;
        diag->volume_milli = (UInt32)(gVolume * 1000.0f);
    }
    return 0;
}
static OSStatus CreateDevice(AudioServerPlugInDriverRef d, CFDictionaryRef desc, const AudioServerPlugInClientInfo *c, AudioObjectID *o) {(void)d; (void)desc; (void)c; (void)o; return kAudioHardwareUnsupportedOperationError;}
static OSStatus DestroyDevice(AudioServerPlugInDriverRef d, AudioObjectID o) {(void)d; (void)o; return kAudioHardwareUnsupportedOperationError;}
static OSStatus AddDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID o, const AudioServerPlugInClientInfo *c) {(void)d; (void)o; (void)c; return 0;}
static OSStatus RemoveDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID o, const AudioServerPlugInClientInfo *c) {(void)d; (void)o; (void)c; return 0;}
static OSStatus PerformDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID o, UInt64 a, void *i) {(void)d; (void)o; (void)a; (void)i; return 0;}
static OSStatus AbortDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID o, UInt64 a, void *i) {(void)d; (void)o; (void)a; (void)i; return 0;}

// ---- Properties ------------------------------------------------------------------------------------------------------------------
static Boolean HasProperty(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a);
static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a,
                                    UInt32 qs, const void *q, UInt32 *size);
static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, UInt32 qs,
                                const void *q, UInt32 inDataSize, UInt32 *outDataSize, void *outData);

static void trace(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 kind, OSStatus r) {
    if (!gControl) return;
    ShengAudioTrace *tr = (ShengAudioTrace *)((uint8_t *)gControl + SHENG_AUDIO_TRACE_OFFSET);
    const UInt32 info = (UInt32)o << 24 | (a->mScope >> 24) << 16 | kind | (r ? 2u : 0u);
    const UInt32 n = tr->count < SHENG_AUDIO_TRACE_SLOTS ? tr->count : SHENG_AUDIO_TRACE_SLOTS;
    for (UInt32 i = 0; i < n; ++i) if (tr->entry[i][0] == a->mSelector && tr->entry[i][1] == info) return;
    if (n < SHENG_AUDIO_TRACE_SLOTS) {tr->entry[n][0] = a->mSelector; tr->entry[n][1] = info; tr->count = n + 1;}
}

static OSStatus IsPropertySettable(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, Boolean *out) {
    (void)d; (void)pid;
    *out = (o == kVolume && (a->mSelector == kAudioLevelControlPropertyScalarValue || a->mSelector == kAudioLevelControlPropertyDecibelValue)) ||
           ((o == kOutStream || o == kInStream || o == kActStream) &&
            (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat ||
             a->mSelector == kAudioStreamPropertyIsActive)) ||
           ((o == kDevice || o == kActuator) && a->mSelector == kAudioDevicePropertyNominalSampleRate);
    return HasProperty(d, o, pid, a) ? 0 : kAudioHardwareUnknownPropertyError;
}

// The output volume spans kMinDb..0 dB on a squared curve over the scalar (loud in the middle, fine steps near the bottom); scalar 0
// mutes. The audio server maps its user volume onto this range: a -96 dB floor made a third of full volume -56 dB (i532), a linear
// -40 dB range still -26 dB (i533, quiet); now it is -16 dB.
static const Float32 kMinDb = -36.0f;
static Float32 toDb(Float32 scalar) {const Float32 r = 1.0f - (scalar < 0 ? 0 : scalar > 1 ? 1 : scalar); return kMinDb * r * r;}
static Float32 toScalar(Float32 db) {return db <= kMinDb ? 0.0f : db >= 0 ? 1.0f : 1.0f - sqrtf(db / kMinDb);}
static Float32 gain(void) {return gVolume <= 0.0f ? 0.0f : powf(10.0f, toDb(gVolume) / 20.0f);}

// The actuator's properties as the routing layer and the haptic server set them: its one format (48 kHz mono float) and rate, the
// stream's activity; anything else is accepted and recorded, so a write the plug-in does not know cannot make VirtualAudio drop the
// device. Without a ring the same answers, nothing recorded.
static OSStatus setActuatorProperty(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 size, const void *data) {
    if (!haveActuator()) return kAudioHardwareBadObjectError;
    ShengAudioActuatorControl *act = __atomic_load_n(&gAct, __ATOMIC_ACQUIRE);
    const AudioObjectPropertySelector s = a->mSelector;
    if (o == kActStream && (s == kAudioStreamPropertyVirtualFormat || s == kAudioStreamPropertyPhysicalFormat)) {
        const AudioStreamBasicDescription *f = data;
        if (size < sizeof *f || f->mSampleRate != kRate || f->mChannelsPerFrame != 1 || f->mFormatID != kAudioFormatLinearPCM ||
            !(f->mFormatFlags & kAudioFormatFlagIsFloat) || f->mBitsPerChannel != 32) return kAudioDeviceUnsupportedFormatError;
        if (act) act->format_sets += 1;
        return 0;
    }
    if (o == kActuator && s == kAudioDevicePropertyNominalSampleRate) {
        if (size < sizeof(Float64) || *(const Float64 *)data != kRate) return kAudioDeviceUnsupportedFormatError;
        if (act) act->format_sets += 1;
        return 0;
    }
    if (o == kActStream && s == kAudioStreamPropertyIsActive) return size >= sizeof(UInt32) ? 0 : kAudioHardwareBadPropertySizeError;
    if (act) {
        act->unknown_sets += 1;
        act->unknown_selector = s;
        act->unknown_where = (UInt32)o << 24 | (a->mScope >> 24) << 16 | (size & 0xffffu);
    }
    os_log_error(OS_LOG_DEFAULT, "ShengAudio: actuator write accepted: object %u selector '%c%c%c%c' scope '%c%c%c%c' size %u", o,
                 (char)(s >> 24), (char)(s >> 16), (char)(s >> 8), (char)s, (char)(a->mScope >> 24), (char)(a->mScope >> 16),
                 (char)(a->mScope >> 8), (char)a->mScope, size);
    return 0;
}

static OSStatus setProperty(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 size, const void *data) {
    if (o == kActuator || o == kActStream) return setActuatorProperty(o, a, size, data);
    if (o == kVolume && size >= sizeof(Float32)) {
        Float32 v = *(const Float32 *)data;
        if (a->mSelector == kAudioLevelControlPropertyDecibelValue) v = toScalar(v);
        else if (a->mSelector != kAudioLevelControlPropertyScalarValue) return kAudioHardwareUnknownPropertyError;
        gVolume = v < 0 ? 0 : v > 1 ? 1 : v;
        if (gControl) {
            ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
            diag->volume_milli = (UInt32)(gVolume * 1000.0f);
            diag->volume_sets += 1;
        }
        AudioObjectPropertyAddress changed[2] = {{kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
                                                 {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}};
        gHost->PropertiesChanged(gHost, kVolume, 2, changed);
        return 0;
    }
    if ((o == kOutStream || o == kInStream) && (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat)) {
        const AudioStreamBasicDescription *f = data;
        return size >= sizeof *f && f->mSampleRate == kRate && f->mChannelsPerFrame == (o == kOutStream ? 2u : 1u) ? 0 : kAudioDeviceUnsupportedFormatError;
    }
    if (o == kDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate)
        return size >= sizeof(Float64) && *(const Float64 *)data == kRate ? 0 : kAudioDeviceUnsupportedFormatError;
    // The audio server turns streams it does not use off and on (i530); both streams stay running, so this only acknowledges it.
    if ((o == kOutStream || o == kInStream) && a->mSelector == kAudioStreamPropertyIsActive) return size >= sizeof(UInt32) ? 0 : kAudioHardwareBadPropertySizeError;
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus SetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, UInt32 qs,
                                const void *q, UInt32 size, const void *data) {
    (void)d; (void)pid; (void)qs; (void)q;
    if (!objectExists(o)) {
        const OSStatus r = kAudioHardwareBadObjectError;
        trace(o, a, 1, r);
        return r;
    }
    const OSStatus r = setProperty(o, a, size, data);
    trace(o, a, 1, r);
    return r;
}

static Boolean HasProperty(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a) {
    UInt32 size = 0;
    return GetPropertyDataSize(d, o, pid, a, 0, NULL, &size) == 0;
}

static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a,
                                    UInt32 qs, const void *q, UInt32 *size) {
    UInt8 scratch[1024];
    UInt32 written = 0;
    OSStatus r = GetPropertyData(d, o, pid, a, qs, q, sizeof scratch, &written, scratch);
    if (r == 0) *size = written;
    return r;
}

static UInt32 objects(AudioObjectID o, AudioObjectPropertyScope scope, AudioObjectID *list) {
    UInt32 n = 0;
    if (o == kPlugIn) {
        if (haveDevice()) list[n++] = kDevice;
        if (haveActuator()) list[n++] = kActuator;
    } else if (o == kDevice && haveDevice()) {
        if (scope != kAudioObjectPropertyScopeInput) list[n++] = kOutStream;
        if (scope != kAudioObjectPropertyScopeOutput) list[n++] = kInStream;
        if (scope != kAudioObjectPropertyScopeInput) list[n++] = kVolume;
    } else if (o == kActuator && haveActuator()) {
        if (scope != kAudioObjectPropertyScopeInput) list[n++] = kActStream;
    }
    return n;
}
static int objectExists(AudioObjectID o) {
    return o == kPlugIn || (haveDevice() && o >= kDevice && o <= kVolume) ||
           ((o == kActuator || o == kActStream) && haveActuator());
}
static UInt32 copyList(const AudioObjectID *list, UInt32 n, UInt32 inDataSize, void *outData) {
    UInt32 out = 0;
    for (UInt32 i = 0; i < n && (out + 1) * sizeof(AudioObjectID) <= inDataSize; ++i) ((AudioObjectID *)outData)[out++] = list[i];
    return out * (UInt32)sizeof(AudioObjectID);
}


static AudioStreamBasicDescription actuatorFormat(void) {return format(1);}
static OSStatus actuatorData(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 inDataSize, UInt32 *outDataSize, void *outData) {
    const AudioObjectPropertySelector s = a->mSelector;
    if (o == kActuator) {
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioDeviceClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kPlugIn);
        case kAudioObjectPropertyName: REPLY_STR("Actuator");
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioDevicePropertyDeviceUID: REPLY_STR(kActuatorUID);
        case kAudioDevicePropertyModelUID: REPLY_STR(kActuatorModelUID);
        case kAudioObjectPropertyModelName: REPLY_STR("Actuator");
        case kAudioObjectPropertySerialNumber: REPLY_STR("0001");
        case kAudioObjectPropertyFirmwareVersion: REPLY_STR("1.0");
        case kAudioObjectPropertyIdentify: REPLY(UInt32, 0);
        case 'accs': REPLY(UInt32, 0);
        case 'auto': REPLY(UInt32, 0);
        // Private device-manager probes seen in the iOS 27 trace on both the speaker and actuator objects.
        case 'siso': REPLY(UInt32, 0);
        case 'exsm': REPLY(UInt32, 0);
        case 'drte': REPLY(UInt32, 0);
        case kAudioObjectPropertyElementName: REPLY_STR("");
        case kAudioDevicePropertyConfigurationApplication: REPLY_STR("com.apple.Preferences");
        // The actuator is a Built-in device: VirtualAudio's DeviceFactory_Aspen makes Device_Actuator_Aspen (port 'pact') only for
        // kAudioDeviceTransportTypeBuiltIn; Thunderbolt is for the speaker/output device below (i529, Pagani working HAL).
        case kAudioDevicePropertyTransportType: REPLY(UInt32, kAudioDeviceTransportTypeBuiltIn);
        case kAudioDevicePropertyRelatedDevices: REPLY(AudioObjectID, kActuator);
        case kAudioDevicePropertyClockDomain: REPLY(UInt32, 0);
        case kAudioDevicePropertyDeviceIsAlive: REPLY(UInt32, 1);
        case kAudioDevicePropertyDeviceIsRunning: REPLY(UInt32, gActIoUsers > 0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice: REPLY(UInt32, 0);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: REPLY(UInt32, 0);
        case kAudioDevicePropertyLatency: REPLY(UInt32, 0);
        case kAudioDevicePropertySafetyOffset: REPLY(UInt32, SHENG_AUDIO_ACT_SAFETY_FRAMES);
        case kAudioDevicePropertyNominalSampleRate: REPLY(Float64, kRate);
        case kAudioDevicePropertyAvailableNominalSampleRates: REPLY(AudioValueRange, ((AudioValueRange){kRate, kRate}));
        case kAudioDevicePropertyIsHidden: REPLY(UInt32, 0);
        case kAudioDevicePropertyZeroTimeStampPeriod: REPLY(UInt32, SHENG_AUDIO_ACT_RING_FRAMES);
        case kAudioDevicePropertyClockIsStable: REPLY(UInt32, 1);
        case kAudioDevicePropertyClockAlgorithm: REPLY(UInt32, kAudioDeviceClockAlgorithmRaw);
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            if (inDataSize < 2 * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            ((UInt32 *)outData)[0] = 1; ((UInt32 *)outData)[1] = 1;
            *outDataSize = 2 * sizeof(UInt32); return 0;
        }
        case kAudioDevicePropertyPreferredChannelLayout: {
            const UInt32 bytes = (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) + sizeof(AudioChannelDescription));
            if (inDataSize < bytes) return kAudioHardwareBadPropertySizeError;
            AudioChannelLayout *l = outData;
            memset(l, 0, bytes);
            l->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
            l->mNumberChannelDescriptions = 1;
            l->mChannelDescriptions[0].mChannelLabel = kAudioChannelLabel_Mono;
            *outDataSize = bytes; return 0;
        }
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams: {
            AudioObjectID list[1];
            *outDataSize = copyList(list, objects(kActuator, a->mScope, list), inDataSize, outData);
            return 0;
        }
        case kAudioObjectPropertyControlList: *outDataSize = 0; return 0;
        default: return kAudioHardwareUnknownPropertyError;
        }
    }
    switch (s) {   // kActStream
    case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
    case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioStreamClassID);
    case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kActuator);
    case kAudioObjectPropertyName: REPLY_STR("Actuator");
    case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
    case kAudioStreamPropertyIsActive: REPLY(UInt32, 1);
    case kAudioStreamPropertyDirection: REPLY(UInt32, 0);
    case kAudioStreamPropertyTerminalType: REPLY(UInt32, kAudioStreamTerminalTypeSpeaker);
    case kAudioStreamPropertyStartingChannel: REPLY(UInt32, 1);
    case kAudioStreamPropertyLatency: REPLY(UInt32, 0);
    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyPhysicalFormat: REPLY(AudioStreamBasicDescription, actuatorFormat());
    case kAudioStreamPropertyAvailableVirtualFormats:
    case kAudioStreamPropertyAvailablePhysicalFormats: {
        AudioStreamRangedDescription r = {actuatorFormat(), {kRate, kRate}};
        REPLY(AudioStreamRangedDescription, r);
    }
    default: return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus propertyData(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 inDataSize,
                             UInt32 *outDataSize, void *outData) {
    if (!objectExists(o)) return kAudioHardwareBadObjectError;
    const AudioObjectPropertySelector s = a->mSelector;
    // Lists every object answers, empty here: custom properties ('cust'), and on the plug-in its boxes and clock devices. The audio
    // server's device manager reads them for each new device and drops a device whose answer is an unknown-property error (i525).
    if (objectExists(o) && (s == kAudioObjectPropertyCustomPropertyInfoList || ((s == kAudioPlugInPropertyBoxList ||
        s == kAudioPlugInPropertyClockDeviceList) && o == kPlugIn) ||
        ((s == 'taps') && (o == kOutStream || o == kInStream || o == kActStream)))) {
        *outDataSize = 0;
        return 0;
    }
    switch (o) {
    case kPlugIn:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioPlugInClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kAudioObjectUnknown);
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList: {
            AudioObjectID list[2];
            *outDataSize = copyList(list, objects(kPlugIn, a->mScope, list), inDataSize, outData);
            return 0;
        }
        case kAudioPlugInPropertyTranslateUIDToDevice: {
            CFStringRef uid = qs >= sizeof(CFStringRef) ? *(const CFStringRef *)q : NULL;
            const int ours = haveDevice() && uid && CFGetTypeID(uid) == CFStringGetTypeID() &&
                             CFStringCompare(uid, CFSTR(kDeviceUID), 0) == kCFCompareEqualTo;
            const int actuator = uid && CFGetTypeID(uid) == CFStringGetTypeID() && haveActuator() &&
                                 CFStringCompare(uid, CFSTR(kActuatorUID), 0) == kCFCompareEqualTo;
            REPLY(AudioObjectID, ours ? kDevice : actuator ? kActuator : kAudioObjectUnknown);
        }
        case kAudioPlugInPropertyResourceBundle: REPLY_STR("");
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kDevice:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioDeviceClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kPlugIn);
        case kAudioObjectPropertyName: REPLY_STR("Speaker");
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioDevicePropertyDeviceUID: REPLY_STR(kDeviceUID);
        case kAudioDevicePropertyModelUID: REPLY_STR(kModelUID);
        case kAudioObjectPropertyModelName: REPLY_STR("Speaker");
        case kAudioObjectPropertySerialNumber: REPLY_STR("0001");
        case kAudioObjectPropertyFirmwareVersion: REPLY_STR("1.0");
        case kAudioObjectPropertyIdentify: REPLY(UInt32, 0);
        // Private device properties the audio server reads for each new device (i526: 'accs' and 'auto' were its last unanswered ones).
        case 'accs': REPLY(UInt32, 0);
        case 'auto': REPLY(UInt32, 0);
        case 'siso': REPLY(UInt32, 0);
        case 'exsm': REPLY(UInt32, 0);
        case 'drte': REPLY(UInt32, 0);
        case kAudioObjectPropertyElementName: REPLY_STR("");
        case kAudioDevicePropertyConfigurationApplication: REPLY_STR("com.apple.Preferences");
        // Thunderbolt: the audio server's routing layer makes a device of this transport a driver device with one output and one input
        // port of its own. Built-in devices are only used through Apple's port descriptions, and a USB device must carry a USB location
        // ('lcID') that the HAL does not take from a plug-in (i529).
        case kAudioDevicePropertyTransportType: REPLY(UInt32, kAudioDeviceTransportTypeThunderbolt);
        case kAudioDevicePropertyRelatedDevices: REPLY(AudioObjectID, kDevice);
        case kAudioDevicePropertyClockDomain: REPLY(UInt32, 0);
        case kAudioDevicePropertyDeviceIsAlive: REPLY(UInt32, 1);
        case kAudioDevicePropertyDeviceIsRunning: REPLY(UInt32, gIoUsers > 0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice: REPLY(UInt32, 1);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: REPLY(UInt32, 1);
        case kAudioDevicePropertyLatency:
            REPLY(UInt32, a->mScope == kAudioObjectPropertyScopeInput ? inputLatencyFrames() : outputLatencyFrames());
        // SafetyOffset is the ring-buffer lead/lag margin the audio server needs around the shared timeline; input and output
        // scopes are reported separately so DAWs do not double-count output ring lead as both latency and safety offset.
        case kAudioDevicePropertySafetyOffset:
            REPLY(UInt32, a->mScope == kAudioObjectPropertyScopeInput ? inputSafetyOffsetFrames() : outputSafetyOffsetFrames());
        case kAudioDevicePropertyNominalSampleRate: REPLY(Float64, kRate);
        case kAudioDevicePropertyAvailableNominalSampleRates: REPLY(AudioValueRange, ((AudioValueRange){kRate, kRate}));
        case kAudioDevicePropertyIsHidden: REPLY(UInt32, 0);
        case kAudioDevicePropertyZeroTimeStampPeriod: REPLY(UInt32, gZeroPeriod);
        case kAudioDevicePropertyClockIsStable: REPLY(UInt32, 1);
        // Raw: the zero time stamps are exact (one host clock), so smoothing only delays the audio server's view of them.
        case kAudioDevicePropertyClockAlgorithm: REPLY(UInt32, kAudioDeviceClockAlgorithmRaw);
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            if (inDataSize < 2 * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            ((UInt32 *)outData)[0] = 1; ((UInt32 *)outData)[1] = a->mScope == kAudioObjectPropertyScopeInput ? 1 : 2;
            *outDataSize = 2 * sizeof(UInt32); return 0;
        }
        case kAudioDevicePropertyPreferredChannelLayout: {
            const UInt32 channels = a->mScope == kAudioObjectPropertyScopeInput ? 1 : 2;
            const UInt32 bytes = (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) + channels * sizeof(AudioChannelDescription));
            if (inDataSize < bytes) return kAudioHardwareBadPropertySizeError;
            AudioChannelLayout *l = outData;
            memset(l, 0, bytes);
            l->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
            l->mNumberChannelDescriptions = channels;
            l->mChannelDescriptions[0].mChannelLabel = channels == 1 ? kAudioChannelLabel_Mono : kAudioChannelLabel_Left;
            if (channels == 2) l->mChannelDescriptions[1].mChannelLabel = kAudioChannelLabel_Right;
            *outDataSize = bytes; return 0;
        }
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
        case kAudioObjectPropertyControlList: {
            AudioObjectID list[3];
            UInt32 n = objects(kDevice, a->mScope, list), out = 0;
            for (UInt32 i = 0; i < n; ++i) {
                if (s == kAudioDevicePropertyStreams && list[i] == kVolume) continue;
                if (s == kAudioObjectPropertyControlList && list[i] != kVolume) continue;
                if ((out + 1) * sizeof(AudioObjectID) > inDataSize) break;
                ((AudioObjectID *)outData)[out++] = list[i];
            }
            *outDataSize = out * (UInt32)sizeof(AudioObjectID); return 0;
        }
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kOutStream:
    case kInStream: {
        const UInt32 channels = o == kOutStream ? 2 : 1;
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioStreamClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyName: if (o == kOutStream) REPLY_STR("Speaker"); REPLY_STR("Microphone");
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioStreamPropertyIsActive: REPLY(UInt32, 1);
        case kAudioStreamPropertyDirection: REPLY(UInt32, o == kInStream);
        case kAudioStreamPropertyTerminalType: REPLY(UInt32, o == kOutStream ? kAudioStreamTerminalTypeSpeaker : kAudioStreamTerminalTypeMicrophone);
        case kAudioStreamPropertyStartingChannel: REPLY(UInt32, 1);
        case kAudioStreamPropertyLatency: REPLY(UInt32, 0);
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat: REPLY(AudioStreamBasicDescription, format(channels));
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            AudioStreamRangedDescription r = {format(channels), {kRate, kRate}};
            REPLY(AudioStreamRangedDescription, r);
        }
        default: return kAudioHardwareUnknownPropertyError;
        }
    }
    case kVolume:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioLevelControlClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioVolumeControlClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeOutput);
        case kAudioControlPropertyElement: REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        case kAudioLevelControlPropertyScalarValue: REPLY(Float32, gVolume);
        case kAudioLevelControlPropertyDecibelValue: REPLY(Float32, toDb(gVolume));
        case kAudioLevelControlPropertyDecibelRange: REPLY(AudioValueRange, ((AudioValueRange){kMinDb, 0.0}));
        case kAudioLevelControlPropertyConvertScalarToDecibels:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = toDb(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = toScalar(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kActuator:
    case kActStream:
        return haveActuator() ? actuatorData(o, a, inDataSize, outDataSize, outData) : kAudioHardwareBadObjectError;
    default:
        return kAudioHardwareBadObjectError;
    }
}

// Every property the audio server asks for and the plug-in does not answer is logged once (object, selector, scope), so a client that
// drops the device after an unknown-property error names what it wanted.
static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, UInt32 qs,
                                const void *q, UInt32 inDataSize, UInt32 *outDataSize, void *outData) {
    (void)d;
    if (o == kVolume) {
        ShengAudioProbe *p = audioProbe();
        if (p) p->vol_queries += 1;
    }
    const OSStatus r = propertyData(o, a, qs, q, inDataSize, outDataSize, outData);
    trace(o, a, 0, r);
    if (r == kAudioHardwareUnknownPropertyError) {
        static UInt64 seen[128];
        static atomic_uint count;
        const UInt64 key = (UInt64)o << 56 ^ (UInt64)a->mSelector << 24 ^ a->mScope;
        unsigned n = atomic_load(&count);
        for (unsigned i = 0; i < n && i < 128; ++i) if (seen[i] == key) return r;
        n = atomic_fetch_add(&count, 1);
        if (n < 128) seen[n] = key;
        const UInt32 v = a->mSelector, sc = a->mScope;
        if (gControl && n < SHENG_AUDIO_DIAG_SLOTS) {
            ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
            diag->selector[n] = v;
            diag->where[n] = (UInt32)o << 24 | (sc >> 24);
            diag->count = n + 1;
        }
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: unknown property object %u selector '%c%c%c%c' scope '%c%c%c%c' element %u pid %d", o,
               (char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v, (char)(sc >> 24), (char)(sc >> 16), (char)(sc >> 8), (char)sc,
               a->mElement, pid);
    }
    return r;
}

// ---- The audio server's view of the device ---------------------------------------------------------------------------------------
// The routing layer of the audio server (VirtualAudio.plugin, in the same process) drops the device after a 'who?' error that never
// reaches this plug-in (i528). Its HAL calls and C++ throws are rebound here through its symbol pointers: every failing call (object,
// selector, scope, status) and every throw (the thrower's offset in the image, the exception's first word) is logged once and added to the
// trace with kind 4 (call) or 8 (throw, the offset in place of the selector).
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <sys/mman.h>
static OSStatus (*gRealGet)(AudioObjectID, const AudioObjectPropertyAddress *, UInt32, const void *, UInt32 *, void *);
static OSStatus (*gRealGetSize)(AudioObjectID, const AudioObjectPropertyAddress *, UInt32, const void *, UInt32 *);
static Boolean (*gRealHas)(AudioObjectID, const AudioObjectPropertyAddress *);
static void (*gRealThrow)(void *, void *, void (*)(void *));

static void noteCall(AudioObjectID o, const AudioObjectPropertyAddress *a, OSStatus r, const char *what) {
    const AudioObjectPropertyAddress t = {a->mSelector, a->mScope, 0};
    if (!gControl) return;
    ShengAudioTrace *tr = (ShengAudioTrace *)((uint8_t *)gControl + SHENG_AUDIO_TRACE_OFFSET);
    const UInt32 before = tr->count;
    trace(o & 0xff, &t, 4, r ? r : 1);
    if (tr->count == before) return;
    const UInt32 v = a->mSelector, sc = a->mScope;
    os_log_error(OS_LOG_DEFAULT, "ShengAudio: va %{public}s object %u '%c%c%c%c' scope '%c%c%c%c' element %u status %d", what, o,
                 (char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v, (char)(sc >> 24), (char)(sc >> 16), (char)(sc >> 8), (char)sc,
                 a->mElement, (int)r);
}
static OSStatus hookGet(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 *size, void *data) {
    const OSStatus r = gRealGet(o, a, qs, q, size, data);
    if (r && o) noteCall(o, a, r, "get");
    return r;
}
static OSStatus hookGetSize(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 *size) {
    const OSStatus r = gRealGetSize(o, a, qs, q, size);
    if (r && o) noteCall(o, a, r, "size");
    return r;
}
static Boolean hookHas(AudioObjectID o, const AudioObjectPropertyAddress *a) {
    const Boolean r = gRealHas(o, a);
    if (!r && o) noteCall(o, a, 0, "has");
    return r;
}
static void hookThrow(void *thrown, void *type, void (*destroy)(void *)) {
#if __has_feature(ptrauth_calls)
    const uintptr_t ret = (uintptr_t)ptrauth_strip((void *)__builtin_return_address(0), ptrauth_key_return_address);
#else
    const uintptr_t ret = (uintptr_t)__builtin_return_address(0);
#endif
    const uintptr_t at = gVaBase && ret >= gVaBase ? ret - gVaBase : ret;
    const UInt32 first = thrown ? *(const UInt32 *)thrown : 0;
    // CAException carries its status/code in the word at +8; the first word is only the vtable pointer.
    const UInt32 code = thrown ? ((const UInt32 *)thrown)[2] : 0;
    const char *name = type ? ((const char *const *)type)[1] : "";
    uint32_t type_tag = 0;
    for (unsigned i = 0; i < 4 && name && name[i]; ++i) type_tag |= (uint32_t)(uint8_t)name[i] << (24 - 8 * i);
    ShengAudioDiag *diag = audioDiag();
    if (diag) {
        if (diag->va_throw_count == 0) {
            diag->va_throw_offset = (UInt32)at;
            diag->va_throw_type = type_tag;
            diag->va_throw_code = code;
        }
        diag->va_throw_count = diag->va_throw_count + 1;
    }
    if (gControl) {
        const AudioObjectPropertyAddress t = {(UInt32)at, kAudioObjectPropertyScopeGlobal, 0};
        trace(0, &t, 8, (OSStatus)(first | 1));
    }
    os_log_error(OS_LOG_DEFAULT, "ShengAudio: va throw at 0x%lx type %{public}s first 0x%08x code 0x%08x", (unsigned long)at, name, first, code);
    if (!gRealThrow) {
        void *const symbol = dlsym(RTLD_DEFAULT, "__cxa_throw");
        if (symbol) gRealThrow = (void (*)(void *, void *, void (*)(void *)))symbol;
    }
    __attribute__((musttail)) return gRealThrow(thrown, type, destroy);
}
// arm64e: the four imports live in __auth_got as pointers signed with key IA and the slot address (the stubs load the slot
// into x17 and execute braa x16, x17). Only ___cxa_throw is rebound here: an exception swallowed by VirtualAudio's
// ExceptionBarrier leaves its deferred initialisation at state 1 for the whole boot, and this records the thrower's offset in
// the image. The other calls stay untouched because their wrappers would call signed pointers through the wrong key.
#if __has_feature(ptrauth_calls)
__attribute__((unused)) static void vaHookThrowAuth(const struct mach_header_64 *h, intptr_t slide) {
    static atomic_int tried;
    if (atomic_exchange(&tried, 1)) return;
    const struct load_command *lc = (const void *)(h + 1);
    const struct segment_command_64 *linkedit = NULL;
    const struct symtab_command *symtab = NULL;
    const struct dysymtab_command *dysymtab = NULL;
    for (uint32_t i = 0; i < h->ncmds; ++i, lc = (const void *)((const uint8_t *)lc + lc->cmdsize)) {
        if (lc->cmd == LC_SEGMENT_64 && !strcmp(((const struct segment_command_64 *)lc)->segname, SEG_LINKEDIT)) linkedit = (const void *)lc;
        else if (lc->cmd == LC_SYMTAB) symtab = (const void *)lc;
        else if (lc->cmd == LC_DYSYMTAB) dysymtab = (const void *)lc;
    }
    if (!linkedit || !symtab || !dysymtab) {atomic_store(&gThrowHookState, -1); return;}
    const uintptr_t base = (uintptr_t)slide + linkedit->vmaddr - linkedit->fileoff;
    const struct nlist_64 *syms = (const void *)(base + symtab->symoff);
    const char *strs = (const char *)(base + symtab->stroff);
    const uint32_t *indirect = (const void *)(base + dysymtab->indirectsymoff);
    int hooked = 0;
    lc = (const void *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; ++i, lc = (const void *)((const uint8_t *)lc + lc->cmdsize)) {
        if (lc->cmd != LC_SEGMENT_64) continue;
        const struct segment_command_64 *seg = (const void *)lc;
        const struct section_64 *sect = (const void *)(seg + 1);
        for (uint32_t s = 0; s < seg->nsects; ++s, ++sect) {
            const uint32_t type = sect->flags & SECTION_TYPE;
            if (type != S_NON_LAZY_SYMBOL_POINTERS && type != S_LAZY_SYMBOL_POINTERS) continue;
            void **slots = (void **)((uintptr_t)slide + sect->addr);
            for (uint64_t k = 0; k < sect->size / sizeof(void *); ++k) {
                const uint32_t index = indirect[sect->reserved1 + k];
                if (index & (INDIRECT_SYMBOL_ABS | INDIRECT_SYMBOL_LOCAL)) continue;
                const char *name = strs + syms[index].n_un.n_strx;
                if (strcmp(name, "___cxa_throw")) continue;
                const uintptr_t page = (uintptr_t)&slots[k] & ~(uintptr_t)(getpagesize() - 1);
                if (mprotect((void *)page, (size_t)getpagesize(), PROT_READ | PROT_WRITE) &&
                    vm_protect(mach_task_self(), page, (vm_size_t)getpagesize(), false, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) {
                    os_log_error(OS_LOG_DEFAULT, "ShengAudio: va throw hook rebind failed");
                    continue;
                }
                slots[k] = ptrauth_sign_unauthenticated((void *)hookThrow, ptrauth_key_asia, (uintptr_t)&slots[k]);
                hooked = 1;
                os_log_error(OS_LOG_DEFAULT, "ShengAudio: va throw hook installed");
            }
        }
    }
    atomic_store(&gThrowHookState, hooked ? 1 : -1);
    if (!hooked) os_log_error(OS_LOG_DEFAULT, "ShengAudio: va throw hook not found");
}
#else
static void vaHookThrowAuth(const struct mach_header_64 *h, intptr_t slide) {(void)h; (void)slide;}
#endif

// Rebinds the named imports of one image: its non-lazy and lazy symbol pointer sections, through the indirect symbol table.
static void rebind(const struct mach_header_64 *h, intptr_t slide) {
    const struct load_command *lc = (const void *)(h + 1);
    const struct segment_command_64 *linkedit = NULL;
    const struct symtab_command *symtab = NULL;
    const struct dysymtab_command *dysymtab = NULL;
    for (uint32_t i = 0; i < h->ncmds; ++i, lc = (const void *)((const uint8_t *)lc + lc->cmdsize)) {
        if (lc->cmd == LC_SEGMENT_64 && !strcmp(((const struct segment_command_64 *)lc)->segname, SEG_LINKEDIT)) linkedit = (const void *)lc;
        else if (lc->cmd == LC_SYMTAB) symtab = (const void *)lc;
        else if (lc->cmd == LC_DYSYMTAB) dysymtab = (const void *)lc;
    }
    if (!linkedit || !symtab || !dysymtab) return;
    const uintptr_t base = (uintptr_t)slide + linkedit->vmaddr - linkedit->fileoff;
    const struct nlist_64 *syms = (const void *)(base + symtab->symoff);
    const char *strs = (const char *)(base + symtab->stroff);
    const uint32_t *indirect = (const void *)(base + dysymtab->indirectsymoff);
    static const char *const names[] = {"_AudioObjectGetPropertyData", "_AudioObjectGetPropertyDataSize", "_AudioObjectHasProperty", "___cxa_throw"};
    void *const hooks[] = {(void *)hookGet, (void *)hookGetSize, (void *)hookHas, (void *)hookThrow};
    void **const reals[] = {(void **)&gRealGet, (void **)&gRealGetSize, (void **)&gRealHas, (void **)&gRealThrow};
    lc = (const void *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; ++i, lc = (const void *)((const uint8_t *)lc + lc->cmdsize)) {
        if (lc->cmd != LC_SEGMENT_64) continue;
        const struct segment_command_64 *seg = (const void *)lc;
        const struct section_64 *sect = (const void *)(seg + 1);
        for (uint32_t s = 0; s < seg->nsects; ++s, ++sect) {
            const uint32_t type = sect->flags & SECTION_TYPE;
            if (type != S_NON_LAZY_SYMBOL_POINTERS && type != S_LAZY_SYMBOL_POINTERS) continue;
            void **slots = (void **)((uintptr_t)slide + sect->addr);
            for (uint64_t k = 0; k < sect->size / sizeof(void *); ++k) {
                const uint32_t index = indirect[sect->reserved1 + k];
                if (index & (INDIRECT_SYMBOL_ABS | INDIRECT_SYMBOL_LOCAL)) continue;
                const char *name = strs + syms[index].n_un.n_strx;
                for (unsigned n = 0; n < 4; ++n) {
                    if (strcmp(name, names[n]) || slots[k] == hooks[n]) continue;
                    const uintptr_t page = (uintptr_t)&slots[k] & ~(uintptr_t)(getpagesize() - 1);
                    if (mprotect((void *)page, (size_t)getpagesize(), PROT_READ | PROT_WRITE) &&
                        vm_protect(mach_task_self(), page, (vm_size_t)getpagesize(), false, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) {
                        os_log_error(OS_LOG_DEFAULT, "ShengAudio: va rebind %{public}s failed", name);
                        continue;
                    }
                    if (!*reals[n]) *reals[n] = slots[k];
                    slots[k] = hooks[n];
                    if (n == 3) atomic_store(&gThrowHookState, 1);
                    os_log_error(OS_LOG_DEFAULT, "ShengAudio: va rebind %{public}s", name);
                }
            }
        }
    }
}
__attribute__((unused)) static void imageAdded(const struct mach_header *h, intptr_t slide) {
    Dl_info info;
    if (h->magic != MH_MAGIC_64 || !dladdr(h, &info) || !info.dli_fname || !strstr(info.dli_fname, "VirtualAudio.plugin/")) return;
    gVaBase = (uintptr_t)h;
    rebind((const struct mach_header_64 *)h, slide);
}
// arm64e (iPadOS 27's server): the symbol pointers are authenticated with their slot address, so a plain rebind faults; the trace is off.
#if !__has_feature(ptrauth_calls)
__attribute__((constructor)) static void watchAudioServer(void) {_dyld_register_func_for_add_image(imageAdded);}
#endif

// ---- IO ----------------------------------------------------------------------------------------------------------------------------
// The device list changed (the service came up after the plug-in loaded and offers the actuator): the audio server is told.
static void announceDevices(void) {
    const AudioObjectPropertyAddress changed[2] = {
        {kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
        {kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}};
    if (gHost) gHost->PropertiesChanged(gHost, kPlugIn, 2, changed);
}
// Host ticks at which the previous Actuator loud run ended, and a per-session reset in startActuator
// so a new run's first loud frame always refreshes sound_host (a stopped/restarted client cannot reuse
// the previous run's measurement or confuse the bridge latency diagnostic).
static uint64_t gActLastLoudEnd;
static OSStatus startActuator(void) {
    pthread_mutex_lock(&gLock);
    OSStatus r = 0;
    uint64_t probeHost = 0;
    if (!haveActuator()) {
        pthread_mutex_unlock(&gLock);
        return kAudioHardwareBadObjectError;
    }
    if (!__atomic_load_n(&gAct, __ATOMIC_ACQUIRE)) {
        if (gControl) mapActuator(gControl);
        else (void)connectService();
    }
    ShengAudioActuatorControl *act = __atomic_load_n(&gAct, __ATOMIC_ACQUIRE);
    if (!act) r = kAudioHardwareNotRunningError;
    else if (gActIoUsers == 0) {
        // A new CoreAudio Actuator session starts on the shared timeline: drop whatever the previous session (or a
        // session the service did not observe) left in the ring before any client mixes into it. The service bridge
        // sets taken to the current frame when it sees this start; clearing here cannot drop the new session's writes.
        if (gActRing) memset(gActRing, 0, SHENG_AUDIO_ACT_RING_FRAMES * sizeof(int16_t));
        for (UInt32 i = 0; i < SHENG_AUDIO_ACT_RING_FRAMES; ++i) gActSlotTime[i] = ~(uint64_t)0;
        atomic_store(&gActZtsRecorded, 0);
        atomic_store(&gActWriteRecorded, 0);
        actEvent(act, SHENG_AUDIO_EV_ACT_CALL_IN, mach_absolute_time(), act->io_starts, act->taken);
        if (call(ShengAudioStartActuator) != KERN_SUCCESS) r = kAudioHardwareNotRunningError;
        else {
            const uint64_t host = mach_absolute_time(), anchor = act->anchor_host;
            gActZeroOrigin = host > anchor ? (uint64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
            gActZeroSeed++;
            gActLastLoudEnd = 0;
            gActLoudActive = 0;
            act->sound_frame = 0;
            act->sound_host = 0;
            act->io_starts += 1;
            actEvent(act, SHENG_AUDIO_EV_ACT_IO_START, host, act->io_starts, act->taken);
            probeHost = host;
        }
    }
    if (!r) gActIoUsers++;
    pthread_mutex_unlock(&gLock);
    if (probeHost && act) {
        probe_arm(act, probeHost);
        actEvent(act, SHENG_AUDIO_EV_ACT_IO_RETURN, mach_absolute_time(), gActIoUsers, (uint64_t)(uint32_t)r);
    }
    return r;
}
static OSStatus StartIO(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client) {
    (void)d; (void)client;
    if (o == kActuator) return startActuator();
    if (o != kDevice || !haveDevice()) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    OSStatus r = 0;
    const int actuatorBefore = haveActuator();
    if (gIoUsers == 0) {
        if (connectService()) r = kAudioHardwareNotRunningError;
        else if (!gControl) r = kAudioHardwareNotRunningError;
        else {
            setHostClock();   // again: the shared page may have been read back from disk since
            if (call(ShengAudioStartOutput) != KERN_SUCCESS) r = kAudioHardwareNotRunningError;
            else {
                call(ShengAudioStartInput);
                const uint64_t host = mach_absolute_time(), anchor = gControl->out_anchor_host;
                gZeroOrigin = host > anchor ? (uint64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
                gZeroSeed++;
            }
        }
    }
    if (!r) gIoUsers++;
    const int appeared = !actuatorBefore && haveActuator();
    pthread_mutex_unlock(&gLock);
    if (appeared) announceDevices();
    return r;
}
static OSStatus StopIO(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client) {
    (void)d; (void)client;
    if (o == kActuator) {
        pthread_mutex_lock(&gLock);
        ShengAudioActuatorControl *act = __atomic_load_n(&gAct, __ATOMIC_ACQUIRE);
        if (act && gActIoUsers && --gActIoUsers == 0) {
            const uint64_t host = mach_absolute_time();
            call(ShengAudioStopActuator);
            act->io_stops += 1;
            actEvent(act, SHENG_AUDIO_EV_ACT_IO_STOP, host, act->io_stops, act->taken);
        }
        pthread_mutex_unlock(&gLock);
        return haveActuator() ? 0 : kAudioHardwareBadObjectError;
    }
    if (o != kDevice || !haveDevice()) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    if (gIoUsers && --gIoUsers == 0) {call(ShengAudioStopOutput); call(ShengAudioStopInput);}
    pthread_mutex_unlock(&gLock);
    return 0;
}
static OSStatus actuatorZeroTimeStamp(Float64 *sampleTime, UInt64 *hostTime, UInt64 *seed) {
    const ShengAudioActuatorControl *act = __atomic_load_n(&gAct, __ATOMIC_ACQUIRE);
    if (!act || !gControl) return kAudioHardwareNotRunningError;
    if (!atomic_exchange(&gActZtsRecorded, 1))
        actEvent((ShengAudioActuatorControl *)act, SHENG_AUDIO_EV_ACT_ZTS_FIRST, mach_absolute_time(),
                 (uint64_t)gActZeroOrigin, (uint64_t)gActZeroSeed);
    const uint64_t now = mach_absolute_time(), anchor = act->anchor_host;
    const Float64 period = gHostTicksPerFrame * SHENG_AUDIO_ACT_RING_FRAMES;
    const uint64_t origin = anchor + (uint64_t)((Float64)gActZeroOrigin * gHostTicksPerFrame);
    const uint64_t wraps = now > origin ? (uint64_t)((Float64)(now - origin) / period) : 0;
    *sampleTime = (Float64)(gActZeroOrigin + wraps * SHENG_AUDIO_ACT_RING_FRAMES);
    *hostTime = origin + (uint64_t)((Float64)wraps * period);
    *seed = 1 + gActZeroSeed;
    return 0;
}
static OSStatus GetZeroTimeStamp(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, Float64 *sampleTime, UInt64 *hostTime, UInt64 *seed) {
    (void)d; (void)client;
    if (o == kActuator) return actuatorZeroTimeStamp(sampleTime, hostTime, seed);
    if (o != kDevice || !gControl || !haveDevice()) return kAudioHardwareNotRunningError;
    uint32_t seq;
    uint64_t anchor;
    do {seq = gControl->out_seq; anchor = gControl->out_anchor_host;} while ((seq & 1) || seq != gControl->out_seq);
    const uint64_t now = mach_absolute_time();
    const Float64 period = gHostTicksPerFrame * gZeroPeriod;
    const uint64_t origin = anchor + (uint64_t)((Float64)gZeroOrigin * gHostTicksPerFrame);
    const uint64_t wraps = now > origin ? (uint64_t)((Float64)(now - origin) / period) : 0;
    *sampleTime = (Float64)(gZeroOrigin + wraps * gZeroPeriod);
    *hostTime = origin + (uint64_t)((Float64)wraps * period);
    *seed = 1 + seq / 2 + gZeroSeed;
    return 0;
}
static OSStatus WillDoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, Boolean *will, Boolean *inPlace) {
    (void)d; (void)client;
    *will = op == kAudioServerPlugInIOOperationWriteMix || (op == kAudioServerPlugInIOOperationReadInput && o != kActuator);
    *inPlace = true;
    return 0;
}
static OSStatus BeginIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info) {
    (void)d; (void)o; (void)client; (void)op; (void)frames; (void)info; return 0;
}
// Records how the audio server schedules its IO thread (i545: 98 gaps of more than 160 ms between IO cycles).
static void noteThread(ShengAudioDiag *diag) {
    const thread_act_t self = mach_thread_self();
    thread_extended_info_data_t info;
    mach_msg_type_number_t count = THREAD_EXTENDED_INFO_COUNT;
    if (thread_info(self, THREAD_EXTENDED_INFO, (thread_info_t)&info, &count) == KERN_SUCCESS) {
        diag->io_pri = info.pth_curpri;
        diag->io_base = info.pth_priority;
        diag->io_policy = info.pth_policy;
        if (!diag->io_pri_min || info.pth_curpri < diag->io_pri_min) diag->io_pri_min = info.pth_curpri;
    }
    thread_time_constraint_policy_data_t tc;
    count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
    boolean_t def = false;
    if (thread_policy_get(self, THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&tc, &count, &def) == KERN_SUCCESS) {
        diag->io_tc = def ? 0 : 1;
        diag->io_period = tc.period;
        diag->io_computation = tc.computation;
        diag->io_constraint = tc.constraint;
    } else diag->io_tc = -1;
    mach_port_deallocate(mach_task_self(), self);
}
static inline int16_t toS16(Float32 v) {v *= 32767.0f; return (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v);}
static void writeActuator(const AudioServerPlugInIOCycleInfo *info, UInt32 frames, const Float32 *src) {
    ShengAudioActuatorControl *act = __atomic_load_n(&gAct, __ATOMIC_ACQUIRE);
    if (!act || !src) return;
    const uint64_t host = mach_absolute_time(), anchor = act->anchor_host;
    const int64_t nowFrames = host > anchor ? (int64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
    const int32_t ahead = (int32_t)((int64_t)info->mOutputTime.mSampleTime - nowFrames);
    if (!atomic_exchange(&gActWriteRecorded, 1))
        actEvent(act, SHENG_AUDIO_EV_ACT_WRITE_FIRST, host, frames, (uint64_t)(int64_t)ahead);
    if (!act->writes || ahead < act->ahead_min) act->ahead_min = ahead;
    if (!act->writes || ahead > act->ahead_max) act->ahead_max = ahead;
    act->writes += 1;
    uint64_t t = (uint64_t)info->mOutputTime.mSampleTime;
    const uint64_t taken = __atomic_load_n(&act->taken, __ATOMIC_ACQUIRE);
    UInt32 first = 0;
    if (t < taken) {
        first = taken - t < frames ? (UInt32)(taken - t) : frames;
        act->dropped_frames += first;
        act->dropped_writes += 1;
        t += first;
    }
    Float32 peak = 0;
    uint64_t loud = 0;
    for (UInt32 i = first; i < frames; ++i, ++t) {
        const Float32 v = src[i];
        const UInt32 slot = (UInt32)(t & (SHENG_AUDIO_ACT_RING_FRAMES - 1));
        int16_t *dst = gActRing + slot;
        // Same-slot mixing from several IO contexts at the same sample time adds; a later sample time (including
        // silence) replaces what the slot held one ring turn earlier.
        if (gActSlotTime[slot] == t) *dst = toS16(*dst / 32767.0f + v);
        else {
            *dst = toS16(v);
            gActSlotTime[slot] = t;
        }
        const Float32 m = fabsf(v);
        if (m > peak) peak = m;
        if (m >= 1.0f / 32767.0f && !loud) loud = t + 1;
    }
    if (loud) {
        if (!gActLastLoudEnd || loud - 1 > gActLastLoudEnd + 4800) {
            act->sound_frame = loud - 1;
            act->sound_host = host;
            actEvent(act, SHENG_AUDIO_EV_ACT_LOUD, host, loud - 1, (uint64_t)(int64_t)ahead);
            gActLoudActive = 1;
        }
        gActLastLoudEnd = t;
    } else if (gActLoudActive) {
        gActLoudActive = 0;
        actEvent(act, SHENG_AUDIO_EV_ACT_QUIET, host, gActLastLoudEnd, (uint64_t)(int64_t)ahead);
    }
    const UInt32 p = (UInt32)(fminf(peak, 1.0f) * 32767.0f);
    if (p > act->peak) act->peak = p;
    act->frames += frames - first;
    if (t > act->written) act->written = t;
    act->written_host = host;
}
static OSStatus DoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, AudioObjectID stream, UInt32 client, UInt32 op, UInt32 frames,
                              const AudioServerPlugInIOCycleInfo *info, void *main, void *secondary) {
    (void)d; (void)client; (void)secondary;
    if (o == kActuator) {
        if (op == kAudioServerPlugInIOOperationWriteMix && stream == kActStream) writeActuator(info, frames, main);
        return 0;
    }
    if (!gControl || !haveDevice()) return 0;
    // The play position now, on the timeline GetZeroTimeStamp gives the audio server.
    const uint64_t host = mach_absolute_time(), anchor = gControl->out_anchor_host;
    const int64_t nowFrames = host > anchor ? (int64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
    ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
    if (op == kAudioServerPlugInIOOperationWriteMix && stream == kOutStream) {
        const int32_t ahead = (int32_t)((int64_t)info->mOutputTime.mSampleTime - nowFrames);
        // Where the audio server places now, against the timeline.
        const int32_t skew = (int32_t)((int64_t)info->mCurrentTime.mSampleTime - nowFrames);
        if (!diag->writes || skew < diag->skew_min) diag->skew_min = skew;
        if (!diag->writes || skew > diag->skew_max) diag->skew_max = skew;
        if (!diag->writes || ahead < diag->ahead_min) diag->ahead_min = ahead;
        if (!diag->writes || ahead > diag->ahead_max) diag->ahead_max = ahead;
        diag->io_frames = frames;
        if (diag->writes % 256 == 0) noteThread(diag);
        diag->writes += 1;
        const Float32 *src = main;
        uint64_t t = (uint64_t)info->mOutputTime.mSampleTime;
        const Float32 g = gain();
        Float32 peak = 0;
        for (UInt32 i = 0; i < 2 * frames; ++i) {const Float32 v = fabsf(src[i]); if (v > peak) peak = v;}
        const UInt32 p = (UInt32)(fminf(peak, 1.0f) * 32767.0f);
        if (p > diag->mix_peak) diag->mix_peak = p;
        // The audio server runs more than one IO context on the device (i539: 65291 writes of 1024 frames in a 600 s run, 2.3 times the
        // frames that played), each with its own mix. Each is added to what the ring holds, so a context writing silence does not replace
        // another one's sound; the service clears every period it takes.
        if (diag->last_host) {
            const Float64 ms = (Float64)(host - diag->last_host) / gHostTicksPerFrame / (kRate / 1000.0);
            diag->interval[ms < 15 ? 0 : ms < 25 ? 1 : ms < 40 ? 2 : ms < 80 ? 3 : ms < 160 ? 4 : 5] += 1;
            if (ms < 160 && t > diag->last_end) {diag->gaps += 1; diag->gap_frames += (uint32_t)(t - diag->last_end);}
        }
        diag->last_host = host;
        diag->last_end = t + frames;
        diag->frames_total += frames;
        const uint64_t written = gControl->out_written;
        if (t < written) {
            diag->overlaps += 1;
            if (written - t > diag->overlap_max) diag->overlap_max = (uint32_t)(written - t);
        }
        // Never write into ring slots the kernel service already consumed & cleared: doing so would leave stale samples
        // in the ring that play back one full ring wrap (1.37 s) later as a ghost echo.
        const uint64_t consumed = __atomic_load_n(&gControl->out_consumed, __ATOMIC_ACQUIRE);
        uint32_t dropped = 0;
        for (UInt32 i = 0; i < frames; ++i, ++t) {
            if (t < consumed) {dropped++; continue;}
            int16_t *dst = gOut + 2 * (t % SHENG_AUDIO_RING_FRAMES);
            dst[0] = toS16(dst[0] / 32767.0f + src[2 * i] * g);
            dst[1] = toS16(dst[1] / 32767.0f + src[2 * i + 1] * g);
        }
        if (dropped) gControl->late_drops = gControl->late_drops + dropped;
        if (t > gControl->out_written) gControl->out_written = t;
        gControl->out_written_host = host;
    } else if (op == kAudioServerPlugInIOOperationReadInput && stream == kInStream) {
        // Frames the service has not captured yet read as silence, not as what the ring held one turn earlier; such reads are counted.
        const int32_t behind = (int32_t)(nowFrames - (int64_t)info->mInputTime.mSampleTime);
        if (!diag->behind_max || behind < diag->behind_min) diag->behind_min = behind;
        if (behind > diag->behind_max) diag->behind_max = behind;
        Float32 *dst = main;
        uint64_t t = (uint64_t)info->mInputTime.mSampleTime;
        const uint64_t written = gControl->in_written;
        if (t + frames > written) diag->in_misses += 1;
        for (UInt32 i = 0; i < frames; ++i, ++t) dst[i] = t < written ? gIn[t % SHENG_AUDIO_RING_FRAMES] / 32768.0f : 0.0f;
    }
    return 0;
}
static OSStatus EndIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info) {
    (void)d; (void)o; (void)client; (void)op; (void)frames; (void)info; return 0;
}

static AudioServerPlugInDriverInterface gInterface = {
    NULL, QueryInterface, AddRef, Release, Initialize, CreateDevice, DestroyDevice, AddDeviceClient, RemoveDeviceClient,
    PerformDeviceConfigurationChange, AbortDeviceConfigurationChange, HasProperty, IsPropertySettable, GetPropertyDataSize,
    GetPropertyData, SetPropertyData, StartIO, StopIO, GetZeroTimeStamp, WillDoIOOperation, BeginIOOperation, DoIOOperation, EndIOOperation};
static AudioServerPlugInDriverInterface *gInterfacePtr = &gInterface;

static HRESULT QueryInterface(void *self, REFIID uuid, LPVOID *out) {
    CFUUIDRef requested = CFUUIDCreateFromUUIDBytes(NULL, uuid);
    HRESULT r = E_NOINTERFACE;
    if (CFEqual(requested, IUnknownUUID) || CFEqual(requested, kAudioServerPlugInDriverInterfaceUUID)) {
        AddRef(self);
        *out = &gInterfacePtr;
        r = S_OK;
    }
    CFRelease(requested);
    return r;
}

__attribute__((visibility("default"))) void *ShengAudio_Create(CFAllocatorRef allocator, CFUUIDRef type) {
    (void)allocator;
    if (!CFEqual(type, kAudioServerPlugInTypeUUID)) return NULL;
    if (!gHostTicksPerFrame) {
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        gHostTicksPerFrame = 1e9 / kRate * tb.denom / tb.numer;
    }
    return &gInterfacePtr;
}
