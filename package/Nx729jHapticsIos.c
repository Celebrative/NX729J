/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved.
 * Rules of the NX729J haptics ADT node (adapted from PaganiHaptics/HapticsIos.c). Freestanding. */
#include "Nx729jHapticsIos.h"

static int refuse(NxhIosPlan *plan, const char *why)
{
    plan->create = 0;
    plan->third_party = plan->closed_loop = plan->stage = 0;
    plan->why = why;
    return -1;
}

int nxh_ios_plan(unsigned ios, unsigned haptics, unsigned audio, NxhIosPlan *plan)
{
    if (!plan) return -1;
    if (!ios) {
        refuse(plan, "off");
        return 0;
    }
    if (ios > 2) return refuse(plan, "nx-haptics-ios takes 1 (stage A) or 2 (stage B)");
    if (!haptics) return refuse(plan, "needs the NX vibrator enabled (nx-haptics is not 0)");
    if (!audio) return refuse(plan, "needs the audio service (sheng-audio) for the Actuator device");
    plan->create = 1;
    plan->third_party = 1;
    plan->closed_loop = ios == 2;
    plan->stage = ios == 2 ? 'B' : 'A';
    plan->why = "";
    return 0;
}

int nxh_ios_final(const NxhIosPlan *plan, int actuator, int audio_visible, int tunings_visible, NxhIosPlan *final)
{
    if (!plan || !final) return -1;
    *final = *plan;
    if (!plan->create) return 0;
    if (!actuator) return refuse(final, "the audio service does not offer the actuator");
    if (!audio_visible) return refuse(final, "the audio plug-in is not on the root");
    if (plan->closed_loop && !tunings_visible) {
        final->closed_loop = 0;
        final->stage = 'A';
        final->why = "no closed-loop: hapticengineconfig.plist is not visible";
    }
    return 0;
}
