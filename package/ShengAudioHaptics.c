/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved.
 * The haptic actuator bridge of the ShengAudio service (adapted from PaganiAudio/PaganiAudioHaptics.c, same ABI revision 2 layout).
 * Freestanding: no headers beyond the service's own; integer arithmetic only (the kernel builds with -mgeneral-regs-only). */
#include "ShengAudioHaptics.h"

#define LOAD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)

enum {kIdleWaitMs = 1000};

static uint32_t clamp_rate(uint32_t rate)
{
    return rate == 16000 || rate == 24000 || rate == 48000 ? rate : SHENG_AUDIO_HAPTICS_RATE;
}

int sheng_audio_haptics_init(ShengAudioHaptics *h, const ShengHapticsClock *e, void *memory, const ShengAudioHapticsOps *ops,
                              uint32_t rate, uint32_t full_mv, uint32_t sustain_mv)
{
    if (!h || !e || !e->ctl || !e->tick_num || !e->tick_den || !memory || !ops || !ops->begin || !ops->write || !ops->end) return -1;
    __builtin_memset(h, 0, sizeof *h);
    h->ctl = (ShengAudioActuatorControl *)memory;
    h->ring = (int16_t *)((uint8_t *)memory + SHENG_AUDIO_ACT_HEADER_BYTES);
    h->ring_frames = SHENG_AUDIO_ACT_RING_FRAMES;
    h->take_frames = SHENG_AUDIO_ACT_TAKE_FRAMES;
    h->rate = clamp_rate(rate);
    h->decimate = SHENG_AUDIO_ACT_RATE / h->rate;
    h->full_mv = full_mv && full_mv < SHENG_AUDIO_HAPTICS_FULL_MV ? full_mv : SHENG_AUDIO_HAPTICS_FULL_MV;
    h->cap_mv = SHENG_AUDIO_HAPTICS_CAP_MV;
    if (!sustain_mv) sustain_mv = SHENG_AUDIO_HAPTICS_SUSTAIN_MV;
    if (sustain_mv < SHENG_AUDIO_HAPTICS_MIN_MV) sustain_mv = SHENG_AUDIO_HAPTICS_MIN_MV;
    h->sustain_mv = sustain_mv < h->full_mv ? sustain_mv : h->full_mv;
    h->sustain_q = 127;
    h->credit_max = h->rate / 1000 * SHENG_AUDIO_HAPTICS_BURST_MS * SHENG_AUDIO_HAPTICS_RECOVERY;
    h->silence_samples = h->rate / 1000 * SHENG_AUDIO_HAPTICS_SILENCE_MS;
    h->stream_samples = h->rate / 1000 * SHENG_AUDIO_HAPTICS_STREAM_MS;
    h->ops = *ops;
    h->stats.latency_us = -1;
    __builtin_memset(memory, 0, SHENG_AUDIO_ACT_BYTES);
    ShengAudioActuatorControl *c = h->ctl;
    c->version = SHENG_AUDIO_ACT_VERSION;
    c->rate = SHENG_AUDIO_ACT_RATE;
    c->ring_frames = SHENG_AUDIO_ACT_RING_FRAMES;
    c->io_frames = SHENG_AUDIO_ACT_IO_FRAMES;
    c->safety_frames = SHENG_AUDIO_ACT_SAFETY_FRAMES;
    c->take_frames = SHENG_AUDIO_ACT_TAKE_FRAMES;
    c->ticks_per_frame_q32 = e->ctl->ticks_per_frame_q32;
    c->anchor_host = e->anchor;
    __atomic_store_n(&c->magic, SHENG_AUDIO_ACT_MAGIC, __ATOMIC_RELEASE);
    return 0;
}

int8_t sheng_audio_haptics_scale(int32_t sum, uint32_t count, uint32_t full_mv, uint32_t cap_mv, int *clipped)
{
    *clipped = 0;
    if (!count || !cap_mv) return 0;
    const int64_t num = (int64_t)sum * (int64_t)full_mv * 127, den = (int64_t)32767 * cap_mv * count;
    int64_t q = (num >= 0 ? num + den / 2 : num - den / 2) / den;
    if (q > 127) {q = 127; *clipped = 1;}
    if (q < -127) {q = -127; *clipped = 1;}
    return (int8_t)q;
}

/* Shared timeline frame at host time now (same arithmetic as the service thread). */
static uint64_t clock_frame_at(const ShengHapticsClock *e, uint64_t now)
{
    if (now <= e->anchor) return 0;
    const uint64_t dt = now - e->anchor;
    return dt / e->tick_num * e->tick_den + dt % e->tick_num * e->tick_den / e->tick_num;
}

/* Host ticks to microseconds on the engine's timeline (one frame = tick_num / tick_den ticks = 1e6 / 48000 us). */
static int32_t ticks_us(const ShengHapticsClock *e, uint64_t ticks)
{
    const uint64_t us = ticks * e->tick_den * 125 / (e->tick_num * 6);
    return us > 0x7fffffffu ? 0x7fffffff : (int32_t)us;
}

/* Records one bridge event. Readers validate seq on both sides of the copy, so an
 * entry reused while it is being read is skipped rather than reported torn. */
static void hap_event(ShengAudioHaptics *h, uint32_t kind, uint64_t host, uint64_t arg, uint64_t aux)
{
    const uint32_t seq = __atomic_add_fetch(&h->event_seq, 1u, __ATOMIC_RELAXED);
    ShengAudioEvent *e = &h->events[(seq - 1u) % SHENG_AUDIO_HAPTICS_EVENTS];
    __atomic_store_n(&e->seq, 0u, __ATOMIC_RELAXED);
    e->kind = kind;
    e->host = host;
    e->arg = arg;
    e->aux = aux;
    __atomic_store_n(&e->seq, seq, __ATOMIC_RELEASE);
}

static void flush(ShengAudioHaptics *h)
{
    if (!h->pending) return;
    const uint32_t total = h->pending;
    const int taken = h->ops.write(h->ops.context, h->out, total);
    if (taken < 0) {
        h->stats.last_rc = taken;
        if (taken == -16) return; /* API lock busy: keep the chunk and retry next poll */
        h->stats.refused += total;
        h->pending = 0;
        return;
    }
    uint32_t got = (uint32_t)taken;
    if (got > total) got = total;
    h->stats.samples += got;
    if (got < total) { /* ring full/partial: retain the unsent tail for the next poll */
        if (got) __builtin_memmove(h->out, h->out + got, total - got);
        h->pending = total - got;
    } else {
        h->pending = 0;
    }
}

static void end_stream(ShengAudioHaptics *h, int rollover)
{
    if (!h->streaming) return;
    flush(h);
    if (h->pending) { /* end cannot retain a partial chunk: drop it explicitly and count it */
        h->stats.refused += h->pending;
        h->pending = 0;
    }
    const int rc = h->ops.end(h->ops.context, 1);
    if (rc < 0) h->stats.last_rc = rc;
    h->streaming = 0;
    h->stats.stream_ends++;
    if (rollover) h->stats.rollovers++;
}

/* A new stream at the first loud sample: the driver's runtime cap (at most the full scale) becomes the stream's VMAX. */
static int begin_stream(ShengAudioHaptics *h, const ShengHapticsClock *e, uint64_t now)
{
    if (h->retry_host && now < h->retry_host) return 0;
    uint32_t cap = h->ops.cap ? h->ops.cap(h->ops.context) : 0;
    if (!cap) cap = SHENG_AUDIO_HAPTICS_CAP_MV;
    if (cap > h->full_mv) cap = h->full_mv;
    if (cap < 50) cap = 50;
    const int rc = h->ops.begin(h->ops.context, h->rate, cap);
    if (rc) {
        h->stats.begin_failed++;
        h->stats.last_rc = rc;
        h->retry_host = now + e->ticks_100ms * (SHENG_AUDIO_HAPTICS_RETRY_MS / 100);
        return 0;
    }
    h->retry_host = 0;
    h->cap_mv = cap;
    const uint32_t q = 127 * h->sustain_mv / cap;
    h->sustain_q = q > 127 ? 127 : q ? q : 1;
    h->streaming = 1;
    h->quiet = 0;
    h->length = 0;
    h->stats.streams++;
    h->stats.cap_mv = cap;
    h->stats.full_mv = h->full_mv;
    h->stats.rate = h->rate;
    /* From the plug-in's write of the first loud frame in this run (sound_host) to this
     * begin. Keep values of any duration: the earlier one-second gate hid delayed events. */
    const uint64_t sound = LOAD(&h->ctl->sound_host);
    h->stats.latency_us = sound && sound <= now ? ticks_us(e, now - sound) : -1;
    if (h->stats.latency_us > h->stats.latency_max_us) h->stats.latency_max_us = h->stats.latency_us;
    hap_event(h, SHENG_AUDIO_EV_HAP_STREAM_BEGIN, now, sound, LOAD(&h->ctl->sound_frame));
    return 1;
}

/* Sustained drive (ShengAudioHaptics.h): a sample above the sustained level uses SHENG_AUDIO_HAPTICS_RECOVERY of the credit, or is clipped
 * to that level when it is used up; any other sample gives one back. */
static int8_t limit(ShengAudioHaptics *h, int8_t v)
{
    const uint32_t m = (uint32_t)(v < 0 ? -v : v);
    if (m <= h->sustain_q) {
        if (h->credit) h->credit--;
        return v;
    }
    if (h->credit + SHENG_AUDIO_HAPTICS_RECOVERY > h->credit_max) {
        h->stats.limited++;
        return (int8_t)(v < 0 ? -(int32_t)h->sustain_q : (int32_t)h->sustain_q);
    }
    h->credit += SHENG_AUDIO_HAPTICS_RECOVERY;
    return v;
}

/* One FIFO sample of a running stream: silence is carried until it lasts silence_samples, then the stream ends (as at its length limit). */
static void emit(ShengAudioHaptics *h, int8_t v)
{
    if (h->pending == SHENG_AUDIO_HAPTICS_CHUNK) flush(h);
    if (h->pending < SHENG_AUDIO_HAPTICS_CHUNK) h->out[h->pending++] = v;
    else h->stats.refused++;
    const uint32_t m = (uint32_t)(v < 0 ? -v : v);
    if (m > h->stats.peak_out) h->stats.peak_out = m;
    h->quiet = v ? 0 : h->quiet + 1;
    h->length++;
    if (h->quiet >= h->silence_samples) end_stream(h, 0);
    else if (h->length >= h->stream_samples) end_stream(h, 1);
}

static void take(ShengAudioHaptics *h, const ShengHapticsClock *e, uint64_t until, uint64_t now, uint64_t frame)
{
    const uint64_t mask = h->ring_frames - 1;
    /* If the service thread stalled, frames older than the late grace have already played.  Skip them
     * instead of replaying an old event/backlog when the thread wakes (the HAL ring holds 341 ms).  Do not
     * clear the skipped slots: HAL writes ahead of now and those slots may already carry newer frames. */
    if (frame > SHENG_AUDIO_HAPTICS_LATE_FRAMES && h->taken + SHENG_AUDIO_HAPTICS_LATE_FRAMES < frame) {
        const uint64_t skipped = frame - h->taken;
        const uint64_t previous = h->taken;
        h->stats.late += skipped;
        h->stats.late_events++;
        hap_event(h, SHENG_AUDIO_EV_HAP_LATE_SKIP, now, skipped, previous);
        h->sum = 0;
        h->summed = 0;
        h->taken = frame;
    }
    if (until > h->taken + h->ring_frames) {
        /* A stall longer than the ring: older frames alias the same slots; they are cleared below as the walk passes them. */
        h->stats.skipped += until - h->ring_frames - h->taken;
        h->taken = until - h->ring_frames;
        h->sum = 0;
        h->summed = 0;
    }
    for (; h->taken < until; h->taken++) {
        int16_t *slot = &h->ring[h->taken & mask];
        const int16_t s = *slot;
        *slot = 0;
        const uint32_t m = (uint32_t)(s < 0 ? -(int32_t)s : s);
        if (m > h->stats.peak_in) h->stats.peak_in = m > 32767 ? 32767 : m;
        if (s) h->stats.loud_frames++;
        h->stats.frames++;
        h->sum += s;
        if (++h->summed < h->decimate) continue;
        /* Outside a stream nothing is sent while silent (by the last stream's cap, at first the driver's default); a loud sample
         * begins a stream, and is scaled again with the cap that stream runs at. */
        int clipped = 0;
        int8_t v = sheng_audio_haptics_scale(h->sum, h->summed, h->full_mv, h->cap_mv, &clipped);
        if (!h->streaming && v && begin_stream(h, e, now)) v = sheng_audio_haptics_scale(h->sum, h->summed, h->full_mv, h->cap_mv, &clipped);
        h->sum = 0;
        h->summed = 0;
        if (!h->streaming) {
            if (h->credit) h->credit--;
            continue;
        }
        emit(h, limit(h, v));
        if (clipped) h->stats.clips++;
    }
    flush(h);
    __atomic_store_n(&h->ctl->taken, h->taken, __ATOMIC_RELEASE);
}

/* A run starts at the frame that plays now. Nothing is cleared here: the audio server mixes as soon as StartIO returns, possibly before
 * this round, and what it wrote ahead belongs to the run; the ring was cleared when the last run ended. */
static void start_run(ShengAudioHaptics *h, uint64_t frame, uint64_t now)
{
    const uint64_t rest = frame > h->ended_frame ? (frame - h->ended_frame) / h->decimate : 0;
    hap_event(h, SHENG_AUDIO_EV_HAP_RUN, now, frame, h->taken);
    h->credit = rest < h->credit ? h->credit - (uint32_t)rest : 0;
    h->taken = frame;
    h->sum = 0;
    h->summed = 0;
    h->pending = 0;
    h->running = 1;
    h->stop_pending = 0;
    __atomic_store_n(&h->ctl->taken, frame, __ATOMIC_RELEASE);
    __atomic_or_fetch(&h->ctl->state, ShengAudioActuatorRunning, __ATOMIC_ACQ_REL);
    h->stats.runs++;
}

/* A run ends (its frames taken up to stop_frame, past the plug-in's lead): the stream drains, and whatever the ring still holds (written
 * after the clients stopped, which a run never plays) is cleared and counted, so the next run cannot meet it a ring turn later. */
static void end_run(ShengAudioHaptics *h, uint64_t now)
{
    end_stream(h, 0);
    uint32_t stale = 0;
    for (uint32_t i = 0; i < h->ring_frames; ++i) {
        if (h->ring[i]) {
            h->ring[i] = 0;
            h->stats.stale++;
            stale++;
        }
    }
    if (stale) hap_event(h, SHENG_AUDIO_EV_HAP_STALE, now, stale, h->taken);
    hap_event(h, SHENG_AUDIO_EV_HAP_RUN_END, now, h->taken, stale);
    h->running = 0;
    h->stop_pending = 0;
    h->ended_frame = h->taken;
    __atomic_and_fetch(&h->ctl->state, ~(uint32_t)ShengAudioActuatorRunning, __ATOMIC_ACQ_REL);
    h->stats.run_ends++;
}

uint32_t sheng_audio_haptics_poll(ShengAudioHaptics *h, const ShengHapticsClock *e, int want, uint64_t now)
{
    if (!h || !h->ctl) return kIdleWaitMs;
    const uint64_t frame = clock_frame_at(e, now);
    if (want && !h->running) start_run(h, frame, now);
    else if (want) h->stop_pending = 0;
    else if (h->running && !h->stop_pending) {
        h->stop_pending = 1;
        h->stop_frame = frame + SHENG_AUDIO_HAPTICS_KEEP_FRAMES;
    }
    if (!h->running) return kIdleWaitMs;
    const uint64_t due = frame + h->take_frames;
    take(h, e, h->stop_pending && due > h->stop_frame ? h->stop_frame : due, now, frame);
    if (h->stop_pending && h->taken >= h->stop_frame) {
        end_run(h, now);
        return kIdleWaitMs;
    }
    return SHENG_AUDIO_HAPTICS_POLL_MS;
}
