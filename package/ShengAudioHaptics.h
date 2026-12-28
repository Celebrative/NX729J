/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved.
 * The haptic actuator bridge of the ShengAudio service, adapted from PaganiAudioHaptics.h/.c (same ABI revision 2 layout).
 * iOS's CoreHaptics / vibe engine plays 48 kHz mono Float32 to the HAL device UID "Actuator". The plug-in mixes it into the memory
 * type 3 ring; this bridge on the service thread takes frames shortly before they are due, decimates to the vibrator FIFO rate,
 * scales to signed 8-bit FIFO samples and feeds the NX729J dual AW86927 RTP FIFO via the Nx729jHaptics API. */
#ifndef SHENG_AUDIO_HAPTICS_H
#define SHENG_AUDIO_HAPTICS_H
#include <stdint.h>
#include "ShengAudioAbi.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Host timeline constants from the service thread (same values as the control page): one frame = tick_num / tick_den host ticks. */
typedef struct {
    const ShengAudioControl *ctl;
    uint64_t anchor, tick_num, tick_den, ticks_100ms;
} ShengHapticsClock;

/* The vibrator's stream API as the bridge calls it (the kernel passes Nx729jHaptics' functions; host tests a fake). begin, write and
 * end return what the NX haptics calls return (write: samples taken, or negative); cap answers the runtime cap in mV (0: unknown). */
typedef struct {
    int (*begin)(void *context, uint32_t rate_hz, uint32_t vmax_mv);
    int (*write)(void *context, const int8_t *samples, uint32_t count);
    int (*end)(void *context, int drain);
    uint32_t (*cap)(void *context);
    void *context;
} ShengAudioHapticsOps;

enum {
    SHENG_AUDIO_HAPTICS_FULL_MV = 7450,     /* the board's FIFO full scale: what a sample of 1.0 drives */
    SHENG_AUDIO_HAPTICS_CAP_MV = 3600,      /* the driver's default runtime cap, used when it does not say */
    SHENG_AUDIO_HAPTICS_SUSTAIN_MV = 1260,  /* the board's sustained drive (DIRECT_PLAY): the default sustained level */
    SHENG_AUDIO_HAPTICS_MIN_MV = 50,        /* the least level the driver can set (a VMAX step) */
    SHENG_AUDIO_HAPTICS_BURST_MS = 80,      /* drive above the sustained level allowed at a stretch */
    SHENG_AUDIO_HAPTICS_RECOVERY = 4,       /* samples at or below it that give one sample above it back */
    SHENG_AUDIO_HAPTICS_RATE = 8000,        /* the default FIFO rate: 6 actuator frames a sample */
    SHENG_AUDIO_HAPTICS_SILENCE_MS = 100,   /* a stream ends after this much silence */
    SHENG_AUDIO_HAPTICS_STREAM_MS = 25000,  /* and at this length (the driver stops one at 30 s) */
    SHENG_AUDIO_HAPTICS_RETRY_MS = 1000,    /* a refused begin is not asked again sooner */
    SHENG_AUDIO_HAPTICS_KEEP_FRAMES = 512,  /* after the last client stops, frames still taken (the plug-in wrote up to 384 ahead) */
    SHENG_AUDIO_HAPTICS_POLL_MS = 1,        /* the actuator bridge thread's round while the actuator runs: lower onset jitter */
    SHENG_AUDIO_HAPTICS_EVENTS = 32,        /* bounded history of bridge state changes */
    SHENG_AUDIO_HAPTICS_CHUNK = 64,         /* 8 ms at 8 kHz: hand over the first samples without a 32 ms delay */
    SHENG_AUDIO_HAPTICS_LATE_FRAMES = 512,  /* ~10.7 ms at 48 kHz: older queued frames are discarded, not replayed */
};

typedef struct {
    uint64_t frames;
    uint64_t loud_frames;
    uint64_t samples;
    uint64_t refused;
    uint64_t skipped;
    uint64_t late;
    uint32_t late_events;
    uint32_t runs, run_ends;
    uint32_t streams;
    uint32_t stream_ends;
    uint32_t rollovers;
    uint32_t begin_failed;
    int32_t last_rc;
    uint32_t peak_in;
    uint32_t peak_out;
    uint32_t clips;
    uint32_t limited;
    uint32_t stale;
    int32_t latency_us;
    int32_t latency_max_us;
    uint32_t cap_mv, full_mv, rate;
} ShengAudioHapticsStats;

typedef struct {
    ShengAudioActuatorControl *ctl;
    int16_t *ring;
    uint32_t ring_frames, take_frames, rate, decimate, full_mv, cap_mv, silence_samples, stream_samples;
    uint32_t sustain_mv;
    uint32_t sustain_q;
    uint32_t credit;
    uint32_t credit_max;
    ShengAudioHapticsOps ops;
    /* Bridge-side timing history, read by BootLog alongside the HAL events. */
    volatile uint32_t event_seq;
    ShengAudioEvent events[SHENG_AUDIO_HAPTICS_EVENTS];
    int running, stop_pending, streaming;
    uint64_t taken;
    uint64_t stop_frame;
    uint64_t ended_frame;
    uint64_t retry_host;
    uint64_t quiet;
    uint64_t length;
    int32_t sum;
    uint32_t summed;
    uint32_t pending;
    int8_t out[SHENG_AUDIO_HAPTICS_CHUNK];
    ShengAudioHapticsStats stats;
} ShengAudioHaptics;

int sheng_audio_haptics_init(ShengAudioHaptics *h, const ShengHapticsClock *clock, void *memory, const ShengAudioHapticsOps *ops,
                             uint32_t rate, uint32_t full_mv, uint32_t sustain_mv);
uint32_t sheng_audio_haptics_poll(ShengAudioHaptics *h, const ShengHapticsClock *clock, int want, uint64_t now);
int8_t sheng_audio_haptics_scale(int32_t sum, uint32_t count, uint32_t full_mv, uint32_t cap_mv, int *clipped);

#ifdef __cplusplus
}
#endif
#endif
