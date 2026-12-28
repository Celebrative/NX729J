/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * NX729J cellular voice-call state reader.
 *
 * Nx729jCellularKernel.cpp publishes the QMI VOICE All Call Status list in a revisioned
 * flat table (the same wire format xigua's xigua_audio_modem_call_list receives):
 *
 *   gNxVoiceCalls[0] = count (0..16)
 *   gNxVoiceCalls[1 + 3*i]     = call_id | (subscription << 8)
 *   gNxVoiceCalls[1 + 3*i + 1] = QMI call state (1..9)
 *   gNxVoiceCalls[1 + 3*i + 2] = direction (1 = outgoing, 2 = incoming)
 *
 * The writer sets gNxVoiceRevision odd before changing the words and publishes an even
 * revision with release semantics afterwards. Readers acquire the revision, copy the
 * complete snapshot, re-acquire the revision and validate every field before use. The
 * table is retried a bounded number of times; an odd revision or a revision change is
 * reported as "no stable snapshot" rather than a terminated call.
 *
 * Freestanding C11/C++: host tests define the three globals, the kernel links them from
 * Nx729jCellularKernel.o. No allocation, I/O, logging or call identifiers leak out.
 */
#ifndef NX729J_VOICE_CALL_H
#define NX729J_VOICE_CALL_H

#include <stdbool.h>
#include <stdint.h>

#define NX_VOICE_MAX_CALLS 16u
#define NX_VOICE_CALL_WORDS 49u
#define NX_VOICE_READ_ATTEMPTS 64u

/* Route values follow NativeIOA2Audio.h and xigua's XiguaIOA2Audio.h. */
#define NX_VOICE_ROUTE_NONE 0u
#define NX_VOICE_ROUTE_SPEAKER 1u
#define NX_VOICE_ROUTE_RECEIVER 2u

/* vsids from APM_SUB_GRAPH_VSID_SUB1 / _SUB2 and xigua's voice graph. */
#define NX_VOICE_VSID_SUB1 0x11C05000u
#define NX_VOICE_VSID_SUB2 0x11DC5000u

typedef struct NxVoiceCall {
    uint32_t id;        /* 1..255 */
    uint32_t sub;       /* 0 = SIM 1, 1 = SIM 2 */
    uint32_t state;     /* QMI call state 1..9 */
    uint32_t direction; /* 1 = outgoing, 2 = incoming */
} NxVoiceCall;

#ifdef __cplusplus
extern "C" {
#endif

extern volatile uint32_t gNxVoiceCalls[NX_VOICE_CALL_WORDS];
extern volatile uint32_t gNxVoiceRevision;
extern volatile uint32_t gNxVoiceState;

#ifdef __cplusplus
}
#endif

static inline bool nx_voice_state_terminal(uint32_t state)
{
    return state == 8u || state == 9u;
}

/* xigua_voice_media_needed (XiguaVoiceCallState.h): active call (state 3), or an
 * outgoing call still in setup/alerting (state 1 or 5). State 5 (alerting) is needed
 * only for outgoing calls in xigua; incoming ringing does not start the modem media
 * path until the call state reaches 3. */
static inline bool nx_voice_media_needed(uint32_t state, uint32_t direction)
{
    return state == 3u || (direction == 1u && (state == 1u || state == 5u));
}

static inline uint32_t nx_voice_call_key(const NxVoiceCall *call)
{
    return call ? (call->id & 0xffu) | ((call->sub & 0xffu) << 8) : 0u;
}

static inline uint32_t nx_voice_vsid(const NxVoiceCall *call)
{
    return (call && call->sub == 0u) ? NX_VOICE_VSID_SUB1 : NX_VOICE_VSID_SUB2;
}

/* 1 = stable valid snapshot (count may be zero), 0 = transient/inconsistent snapshot
 * after the bounded retries, -1 = stable but malformed table contents. */
static inline int nx_voice_calls_snapshot(NxVoiceCall *calls, uint32_t capacity,
                                          uint32_t *count_out)
{
    if (!calls || capacity < NX_VOICE_MAX_CALLS || !count_out)
        return -1;
    for (uint32_t attempt = 0; attempt < NX_VOICE_READ_ATTEMPTS; ++attempt) {
        const uint32_t revision = __atomic_load_n(&gNxVoiceRevision, __ATOMIC_ACQUIRE);
        if (revision & 1u)
            continue;
        const uint32_t count = __atomic_load_n(&gNxVoiceCalls[0], __ATOMIC_RELAXED);
        if (count > NX_VOICE_MAX_CALLS) {
            if (__atomic_load_n(&gNxVoiceRevision, __ATOMIC_ACQUIRE) == revision)
                return -1;
            continue;
        }
        uint32_t raw[NX_VOICE_MAX_CALLS * 3u];
        const uint32_t words = count * 3u;
        for (uint32_t i = 0; i < words; ++i)
            raw[i] = __atomic_load_n(&gNxVoiceCalls[1u + i], __ATOMIC_RELAXED);
        if (__atomic_load_n(&gNxVoiceRevision, __ATOMIC_ACQUIRE) != revision)
            continue;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t key = raw[i * 3u];
            const uint32_t id = key & 0xffu;
            const uint32_t sub = (key >> 8) & 0xffu;
            const uint32_t state = raw[i * 3u + 1u];
            const uint32_t direction = raw[i * 3u + 2u];
            if (!id || sub > 1u || (key >> 16) != 0u || state < 1u || state > 9u ||
                (direction != 1u && direction != 2u))
                return -1;
            for (uint32_t previous = 0; previous < i; ++previous)
                if (raw[previous * 3u] == key)
                    return -1;
            calls[i] = (NxVoiceCall){id, sub, state, direction};
        }
        *count_out = count;
        return 1;
    }
    return 0;
}

/* Select the call whose modem media path must be active. Mirrors
 * xigua_voice_call_select(): prefer an active call (state 3), otherwise the first
 * media-needed call in table order. */
static inline bool nx_voice_call_select(NxVoiceCall *selected)
{
    if (!selected)
        return false;
    NxVoiceCall calls[NX_VOICE_MAX_CALLS];
    uint32_t count = 0;
    if (nx_voice_calls_snapshot(calls, NX_VOICE_MAX_CALLS, &count) != 1)
        return false;
    NxVoiceCall choice = {0u, 0u, 0u, 0u};
    bool found = false;
    for (uint32_t i = 0; i < count; ++i) {
        const NxVoiceCall *call = &calls[i];
        if (!nx_voice_media_needed(call->state, call->direction))
            continue;
        if (call->state == 3u) {
            choice = *call;
            found = true;
            break;
        }
        if (!found) {
            choice = *call;
            found = true;
        }
    }
    if (found)
        *selected = choice;
    return found;
}

/* Re-read one selected call by (id, sub) key after a snapshot:
 * 1 = still present (current holds its latest state/direction),
 * 0 = removed from the authoritative All Call Status list,
 * -1 = table revision was transient/malformed (publication in progress). */
static inline int nx_voice_call_find(uint32_t key, NxVoiceCall *current)
{
    const uint32_t id = key & 0xffu;
    const uint32_t sub = (key >> 8) & 0xffu;
    if (!id || sub > 1u || (key >> 16) != 0u)
        return 0;
    NxVoiceCall calls[NX_VOICE_MAX_CALLS];
    uint32_t count = 0;
    if (nx_voice_calls_snapshot(calls, NX_VOICE_MAX_CALLS, &count) != 1)
        return -1;
    for (uint32_t i = 0; i < count; ++i) {
        if (calls[i].id == id && calls[i].sub == sub) {
            if (current)
                *current = calls[i];
            return 1;
        }
    }
    return 0;
}

static inline uint32_t nx_voice_modem_state(void)
{
    return __atomic_load_n(&gNxVoiceState, __ATOMIC_ACQUIRE);
}

#endif /* NX729J_VOICE_CALL_H */
