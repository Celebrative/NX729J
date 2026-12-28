/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved.
 * NX729J iOS haptics switch, adapted from UniXNU-Pagani-Drivers/drivers/PaganiHaptics/HapticsIos.h.
 * Creates IODeviceTree:/product/haptics before launchd (when the audio service offers the "Actuator" device and the HAL plug-in is
 * visible) so libMobileGestalt answers DeviceSupportsHaptics (stage A) and, with closed-loop, DeviceSupportsClosedLoopHaptics (B). */
#ifndef NX729J_HAPTICS_IOS_H
#define NX729J_HAPTICS_IOS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t create, third_party, closed_loop, stage;
    const char *why;
} NxhIosPlan;

int nxh_ios_plan(unsigned ios, unsigned haptics, unsigned audio, NxhIosPlan *plan);
int nxh_ios_final(const NxhIosPlan *plan, int actuator, int audio_visible, int tunings_visible, NxhIosPlan *final);
int sheng_audio_actuator_enabled(void);

#define NXH_IOS_PARENT "/product"
#define NXH_IOS_NODE "haptics"
#define NXH_IOS_THIRD_PARTY "supports-3rd-party-haptics"
#define NXH_IOS_CLOSED_LOOP "closed-loop"
#define NXH_IOS_POWER_CONTROL "power-control-features"   /* D93AP: 2 (MobileGestalt HapticsPowerControlFeatures) */
#define NXH_IOS_POWER_CONTROL_VALUE 2u

void nx_haptics_ios_publish(unsigned ios, unsigned haptics);
void nx_haptics_ios_start(void);
void nx_haptics_ios_commit(int audio_visible, int tunings_visible);
extern volatile int32_t nx_haptics_ios_status[4];

#ifdef __cplusplus
}
#endif
#endif
