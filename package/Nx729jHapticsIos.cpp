// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, UniXNU contributors. All rights reserved.
// The NX729J kernel half of the iOS haptics switch (adapted from PaganiHaptics/PaganiHapticsIos.cpp). publish() runs early with the
// boot arguments; commit() runs from load_init_program just before launchd, after the HAL overlay is visible, and creates
// IODeviceTree:/product/haptics with supports-3rd-party-haptics (closed-loop if the haptics tunings file is visible, and
// D93AP power-control-features=2 for MobileGestalt HapticsPowerControlFeatures). Never panics.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "Nx729jHapticsIos.h"
void boot_progress_trace(const char *line);
volatile int32_t nx_haptics_ios_status[4];
}

namespace {
volatile uint32_t gIosDone, gIosCommitted;
NxhIosPlan gIosPlan;

void say(const char *line) { boot_progress_trace(line); IOLog("%s\n", line); }
bool putU32(IORegistryEntry *node, const char *key, uint32_t value) {
    OSData *data = OSData::withBytes(&value, sizeof value);
    if (!data) return false;
    const bool ok = node->setProperty(key, data);
    data->release();
    return ok;
}
void fail(int32_t code, const char *what) {
    nx_haptics_ios_status[0] = code;
    char line[192];
    snprintf(line, sizeof line, "[haptics] ios node not created: %s", what);
    say(line);
}
}

extern "C" void nx_haptics_ios_start(void)
{
    // iOS 27 uses closed-loop/CoreHaptics feedback; stage B is the safe default when the D93 tunings file is visible
    // and nxh_ios_final() still falls back to stage A if it is absent. Boot argument nx-haptics-ios=1 can force stage A.
    unsigned ios = 2, haptics = 1;
    (void)PE_parse_boot_argn("nx-haptics-ios", &ios, sizeof ios);
    (void)PE_parse_boot_argn("nx-haptics", &haptics, sizeof haptics);
    nx_haptics_ios_publish(ios, haptics);
}

extern "C" void nx_haptics_ios_publish(unsigned ios, unsigned haptics)
{
    if (__atomic_exchange_n(&gIosDone, 1u, __ATOMIC_ACQ_REL)) return;
    unsigned audio = 0;
    // Upstream cards use the unprefixed audio= boot argument; accept the legacy sheng-audio name as fallback.
    if (!PE_parse_boot_argn("audio", &audio, sizeof audio) || !audio) {
        audio = 0;
        PE_parse_boot_argn("sheng-audio", &audio, sizeof audio);
    }
    if (nxh_ios_plan(ios, haptics, audio, &gIosPlan) || !gIosPlan.create) return fail(-1, gIosPlan.why);
    nx_haptics_ios_status[0] = 1;
}

extern "C" void nx_haptics_ios_commit(int audio_visible, int tunings_visible)
{
    if (!gIosPlan.create || __atomic_exchange_n(&gIosCommitted, 1u, __ATOMIC_ACQ_REL)) return;
    NxhIosPlan plan;
    if (nxh_ios_final(&gIosPlan, sheng_audio_actuator_enabled(), audio_visible, tunings_visible, &plan) || !plan.create)
        return fail(-6, plan.why);
    IORegistryEntry *product = IORegistryEntry::fromPath(NXH_IOS_PARENT, gIODTPlane);
    if (!product) return fail(-2, "no /product in the device tree");
    IORegistryEntry *existing = product->childFromPath(NXH_IOS_NODE, gIODTPlane);
    if (existing) {
        existing->release();
        product->release();
        return fail(-3, "/product/haptics is already there (left as it is)");
    }
    IOService *node = new IOService;
    if (node && !node->init()) { node->release(); node = nullptr; }
    if (!node) { product->release(); return fail(-4, "no memory"); }
    static const char name[] = NXH_IOS_NODE;
    OSData *nameData = OSData::withBytes(name, sizeof name);
    bool ok = nameData && node->setProperty("name", nameData);
    if (nameData) nameData->release();
    node->setName(NXH_IOS_NODE);
    ok = ok && putU32(node, NXH_IOS_THIRD_PARTY, 1);
    if (plan.closed_loop) ok = ok && putU32(node, NXH_IOS_CLOSED_LOOP, 1);
    ok = ok && putU32(node, NXH_IOS_POWER_CONTROL, NXH_IOS_POWER_CONTROL_VALUE);
    ok = ok && node->attachToParent(product, gIODTPlane);
    node->release();
    product->release();
    if (!ok) return fail(-5, "a property or the attach to /product failed");
    nx_haptics_ios_status[1] = plan.closed_loop;
    nx_haptics_ios_status[2] = plan.third_party;
    nx_haptics_ios_status[3] = plan.closed_loop ? 3 : 2;
    nx_haptics_ios_status[0] = plan.stage;
    char line[192];
    snprintf(line, sizeof line, "[haptics] ios stage %c: /product/haptics created (supports-3rd-party-haptics=1%s power-control-features=2)%s%s",
             (char)plan.stage, plan.closed_loop ? " closed-loop=1" : "", plan.why[0] ? ": " : "", plan.why);
    say(line);
}
