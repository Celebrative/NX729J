/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved.
 *
 * NX729J dual Awinic AW86927 haptics actuator API.  The implementation is in
 * Nx729jHapticsProbe.cpp.inc (built into ButtonProbe.cpp) and owns the two
 * QUPV3 hub I2C buses (right i2c@990000, left i2c@994000); callers only
 * enqueue 8-bit samples at 8/16/24/48 kHz, which are resampled to the chips'
 * 24 kHz RTP rate.  All functions return a negative errno value (-19 when
 * the hardware is unavailable or has faulted, -22 for invalid arguments or
 * state, -5 on a command timeout).
 */
#ifndef NX729J_HAPTICS_H
#define NX729J_HAPTICS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 1 once both AW86927 chips have been initialised and the service thread is live. */
int nx_haptics_ready(void);

/* Start (or replace) a stream: rate_hz is one of 8000, 16000, 24000, 48000.
 * vmax_mv is the runtime cap (clamped to 50..3600 mV and quantised to 50 mV);
 * 0 selects the board default (3600 mV).  The chips start once a few ms of
 * resampled audio have been queued. */
int nx_haptics_stream_begin(uint32_t rate_hz, uint32_t vmax_mv);

/* Non-blocking producer enqueue.  Returns the number of samples accepted
 * (0 if the kernel ring is full), or a negative errno value. */
int nx_haptics_stream_write(const int8_t *samples, uint32_t count);

/* End the current stream.  drain != 0 lets queued samples and the hardware
 * FIFO play out before stopping the actuators; drain == 0 stops at once and
 * discards queued samples.  The drain completes asynchronously. */
int nx_haptics_stream_end(int drain);

/* Immediately stop playback, discard queued samples and return to idle. */
int nx_haptics_stop(void);

/* Current runtime cap in mV, or 0 when the hardware is not ready. */
uint32_t nx_haptics_cap_mv(void);

#ifdef __cplusplus
}
#endif
#endif
