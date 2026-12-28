/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the ShengAudio haptic bridge timing and event history.
 * Compile as C11 with ASan/UBSan; no kernel, flash or phone access. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ShengAudioHaptics.h"

typedef struct FakeOps {
    int8_t out[200000];
    uint32_t out_len;
    uint32_t begins, ends, drains;
    int32_t last_drain;
    uint32_t last_cap;
    int busy_left;
    uint32_t write_calls;
} FakeOps;

static FakeOps fake;
static ShengAudioHaptics hap;
static ShengHapticsClock clk;
static ShengAudioHapticsOps ops;
static uint8_t *memory;
static ShengAudioActuatorControl *ctl;

static int fake_begin(void *ctx, uint32_t rate, uint32_t cap_mv)
{
    (void)ctx;
    fake.begins++;
    fake.last_cap = cap_mv;
    if (rate != 8000 && rate != 16000 && rate != 24000 && rate != 48000) return -22;
    return 0;
}

static int fake_write(void *ctx, const int8_t *samples, uint32_t count)
{
    (void)ctx;
    fake.write_calls++;
    if (fake.busy_left > 0) {
        fake.busy_left--;
        return -16;
    }
    if (fake.out_len + count > sizeof fake.out) return 0;
    __builtin_memcpy(fake.out + fake.out_len, samples, count);
    fake.out_len += count;
    return (int)count;
}

static int fake_end(void *ctx, int drain)
{
    (void)ctx;
    fake.ends++;
    fake.drains++;
    fake.last_drain = drain;
    return 0;
}

static uint32_t fake_cap(void *ctx)
{
    (void)ctx;
    return 3600;
}

static void init_bridge(void)
{
    __builtin_memset(&fake, 0, sizeof fake);
    __builtin_memset(&clk, 0, sizeof clk);
    __builtin_memset(&hap, 0, sizeof hap);
    memory = (uint8_t *)calloc(1, SHENG_AUDIO_ACT_BYTES);
    if (!memory) {
        fprintf(stderr, "FAIL: calloc\n");
        exit(1);
    }
    clk.ctl = (const ShengAudioControl *)memory;
    clk.anchor = 0;
    clk.tick_num = 400;          /* 19.2 MHz / 48 kHz */
    clk.tick_den = 1;
    clk.ticks_100ms = 1920000;   /* 100 ms at 19.2 MHz */
    ops.begin = fake_begin;
    ops.write = fake_write;
    ops.end = fake_end;
    ops.cap = fake_cap;
    ops.context = &fake;
    ctl = (ShengAudioActuatorControl *)memory;
    if (sheng_audio_haptics_init(&hap, &clk, memory, &ops, 8000, 0, 0) != 0) {
        fprintf(stderr, "FAIL: bridge init\n");
        exit(1);
    }
    if (ctl->rate != SHENG_AUDIO_ACT_RATE || ctl->ring_frames != SHENG_AUDIO_ACT_RING_FRAMES ||
        ctl->take_frames != SHENG_AUDIO_ACT_TAKE_FRAMES) {
        fprintf(stderr, "FAIL: control page geometry\n");
        exit(1);
    }
}

static void free_bridge(void)
{
    free(memory);
    memory = NULL;
}

static uint64_t now_for_frame(uint64_t frame)
{
    return frame * 400ull;
}

static void put_frames(uint64_t first_frame, uint64_t count, int16_t value)
{
    int16_t *ring = (int16_t *)(memory + SHENG_AUDIO_ACT_HEADER_BYTES);
    for (uint64_t i = 0; i < count; ++i)
        ring[(first_frame + i) & (SHENG_AUDIO_ACT_RING_FRAMES - 1u)] = value;
}

static void fill_advancing(uint64_t *last_taken, uint64_t until, uint64_t loud_end, int16_t loud, int16_t quiet)
{
    for (uint64_t f = *last_taken; f < until; ++f)
        put_frames(f, 1, f < loud_end ? loud : quiet);
    *last_taken = until;
}

static int test_normal_stream_and_end(void)
{
    init_bridge();
    const uint64_t f0 = 48000;
    uint64_t frame = f0;
    sheng_audio_haptics_poll(&hap, &clk, 1, now_for_frame(frame));
    uint64_t last_taken = hap.taken;
    /* 10 ms loud, then silence, polled every 2 ms (96 frames). */
    const uint64_t loud_end = last_taken + 480;
    for (int i = 0; i < 80; ++i) {
        frame += 96;
        fill_advancing(&last_taken, frame + SHENG_AUDIO_ACT_TAKE_FRAMES, loud_end, 16384, 0);
        sheng_audio_haptics_poll(&hap, &clk, 1, now_for_frame(frame));
    }
    if (fake.begins < 1 || fake.ends < 1 || fake.drains < 1 || fake.last_drain != 1 ||
        hap.stats.samples == 0 || hap.stats.late != 0 || hap.stats.refused != 0) {
        fprintf(stderr, "FAIL: normal stream begins=%u ends=%u drains=%u lastDrain=%d samples=%llu late=%llu refused=%llu\n",
                fake.begins, fake.ends, fake.drains, fake.last_drain,
                (unsigned long long)hap.stats.samples, (unsigned long long)hap.stats.late,
                (unsigned long long)hap.stats.refused);
        free_bridge();
        return 1;
    }
    free_bridge();
    return 0;
}

static int test_late_stall_skips_old_event(void)
{
    init_bridge();
    const uint64_t f0 = 48000;
    uint64_t frame = f0;
    sheng_audio_haptics_poll(&hap, &clk, 1, now_for_frame(frame));
    uint64_t last_taken = hap.taken;
    /* 100 ms old loud event (+8000), fully consumed before the stall. */
    for (int i = 0; i < 50; ++i) {
        frame += 96;
        fill_advancing(&last_taken, frame + SHENG_AUDIO_ACT_TAKE_FRAMES, UINT64_MAX, 8000, 0);
        sheng_audio_haptics_poll(&hap, &clk, 1, now_for_frame(frame));
    }
    if (hap.stats.late != 0 || hap.stats.late_events != 0 || hap.stats.samples == 0 || hap.streaming != 1) {
        fprintf(stderr, "FAIL: late prepoll late=%llu events=%u samples=%llu streaming=%d\n",
                (unsigned long long)hap.stats.late, hap.stats.late_events,
                (unsigned long long)hap.stats.samples, hap.streaming);
        free_bridge();
        return 1;
    }
    const uint32_t before_len = fake.out_len;
    const uint64_t taken_before = hap.taken;
    /* Service thread stalls 350 ms (16800 frames) while HAL keeps writing.  A fresh negative event
     * (+/- sign distinct from the old positive one) is at the current timeline. */
    const uint64_t new_frame = taken_before + 16800;
    last_taken = taken_before;
    fill_advancing(&last_taken, new_frame + SHENG_AUDIO_ACT_TAKE_FRAMES, UINT64_MAX, -8000, 0);
    const uint32_t before_calls = fake.write_calls;
    uint64_t now_frame = new_frame;
    sheng_audio_haptics_poll(&hap, &clk, 1, now_for_frame(now_frame));
    last_taken = hap.taken;
    const uint64_t expect_late = new_frame - taken_before;
    if (hap.stats.late != expect_late || hap.stats.late_events != 1 || hap.taken != new_frame + SHENG_AUDIO_ACT_TAKE_FRAMES) {
        fprintf(stderr, "FAIL: late skip late=%llu/%llu events=%u taken=%llu expected=%llu\n",
                (unsigned long long)hap.stats.late, (unsigned long long)expect_late,
                hap.stats.late_events, (unsigned long long)hap.taken,
                (unsigned long long)(new_frame + SHENG_AUDIO_ACT_TAKE_FRAMES));
        free_bridge();
        return 1;
    }
    const uint32_t late_written = fake.out_len - before_len;
    if (late_written == 0 || late_written > SHENG_AUDIO_HAPTICS_CHUNK || fake.write_calls - before_calls > 2) {
        fprintf(stderr, "FAIL: late skip emitted backlog bytes=%u calls=%u\n", late_written, fake.write_calls - before_calls);
        free_bridge();
        return 1;
    }
    for (uint32_t i = before_len; i < fake.out_len; ++i) {
        if (fake.out[i] >= 0) { /* old +8000 event must not be replayed after the stall */
            fprintf(stderr, "FAIL: late skip replayed stale positive byte %d at %u\n", fake.out[i], i - before_len);
            free_bridge();
            return 1;
        }
    }
    /* keep polling the fresh event; only the fresh negative event should be emitted. */
    const uint32_t fresh_start = fake.out_len;
    for (int i = 0; i < 50; ++i) {
        now_frame += 96;
        fill_advancing(&last_taken, now_frame + SHENG_AUDIO_ACT_TAKE_FRAMES, UINT64_MAX, -8000, 0);
        sheng_audio_haptics_poll(&hap, &clk, 1, now_for_frame(now_frame));
    }
    if (fake.out_len <= fresh_start) {
        fprintf(stderr, "FAIL: late skip fresh event not emitted\n");
        free_bridge();
        return 1;
    }
    for (uint32_t i = fresh_start; i < fake.out_len; ++i) {
        if (fake.out[i] >= 0) {
            fprintf(stderr, "FAIL: stale positive byte %d after fresh start at %u\n", fake.out[i], i - fresh_start);
            free_bridge();
            return 1;
        }
    }
    free_bridge();
    return 0;
}

static int test_busy_retry_and_backpressure(void)
{
    init_bridge();
    const uint64_t f0 = 48000;
    uint64_t frame = f0;
    sheng_audio_haptics_poll(&hap, &clk, 1, now_for_frame(frame));
    uint64_t last_taken = hap.taken;
    fake.busy_left = 1; /* first write returns kernel -16; bridge must retain the chunk */
    for (int i = 0; i < 50; ++i) {
        frame += 96;
        fill_advancing(&last_taken, frame + SHENG_AUDIO_ACT_TAKE_FRAMES, UINT64_MAX, -6000, 0);
        sheng_audio_haptics_poll(&hap, &clk, 1, now_for_frame(frame));
    }
    if (fake.busy_left != 0 || fake.out_len == 0 || hap.stats.refused != 0 || hap.stats.last_rc != -16) {
        fprintf(stderr, "FAIL: busy retry left=%d out=%u refused=%llu last_rc=%d\n",
                fake.busy_left, fake.out_len, (unsigned long long)hap.stats.refused, hap.stats.last_rc);
        free_bridge();
        return 1;
    }
    free_bridge();
    return 0;
}

static int event_seen(uint32_t kind)
{
    const uint32_t total = __atomic_load_n(&hap.event_seq, __ATOMIC_ACQUIRE);
    for (uint32_t seq = 1; seq <= total; ++seq) {
        const volatile ShengAudioEvent *e = &hap.events[(seq - 1u) % SHENG_AUDIO_HAPTICS_EVENTS];
        if (__atomic_load_n(&e->seq, __ATOMIC_ACQUIRE) == seq && e->kind == kind) return 1;
    }
    return 0;
}

static int test_long_latency_and_event_history(void)
{
    init_bridge();
    uint64_t frame = 300000;       /* 2.5 s at 19.2 MHz / 400 ticks per frame */
    sheng_audio_haptics_poll(&hap, &clk, 1, now_for_frame(frame));
    uint64_t last_taken = hap.taken;
    /* Simulate the HAL having first written nonzero audio 2.6 s before the
     * bridge reaches it. The old diagnostic dropped every interval >= 1 s. */
    const uint64_t now = now_for_frame(frame);
    ctl->sound_host = now - 50000000ull;
    ctl->sound_frame = last_taken;
    fill_advancing(&last_taken, frame + SHENG_AUDIO_ACT_TAKE_FRAMES + 96, frame + 96, 16384, 0);
    frame += 96;
    sheng_audio_haptics_poll(&hap, &clk, 1, now_for_frame(frame));
    if (hap.stats.latency_us < 2500000 || hap.stats.latency_us > 2700000 ||
        hap.stats.latency_max_us != hap.stats.latency_us || fake.begins != 1) {
        fprintf(stderr, "FAIL: long latency us=%d max=%d begins=%u\n",
                hap.stats.latency_us, hap.stats.latency_max_us, fake.begins);
        free_bridge();
        return 1;
    }
    for (int i = 0; i < 40; ++i) {
        frame += 96;
        fill_advancing(&last_taken, frame + SHENG_AUDIO_ACT_TAKE_FRAMES, UINT64_MAX, 0, 0);
        sheng_audio_haptics_poll(&hap, &clk, 0, now_for_frame(frame));
    }
    if (!event_seen(SHENG_AUDIO_EV_HAP_RUN) || !event_seen(SHENG_AUDIO_EV_HAP_STREAM_BEGIN) ||
        !event_seen(SHENG_AUDIO_EV_HAP_RUN_END) || hap.running) {
        fprintf(stderr, "FAIL: bridge event history run=%d begin=%d end=%d running=%d\n",
                event_seen(SHENG_AUDIO_EV_HAP_RUN), event_seen(SHENG_AUDIO_EV_HAP_STREAM_BEGIN),
                event_seen(SHENG_AUDIO_EV_HAP_RUN_END), hap.running);
        free_bridge();
        return 1;
    }
    free_bridge();
    return 0;
}

int main(void)
{
    if (test_normal_stream_and_end()) return 1;
    if (test_late_stall_skips_old_event()) return 1;
    if (test_busy_retry_and_backpressure()) return 1;
    if (test_long_latency_and_event_history()) return 1;
    printf("PASS: ShengAudio haptic bridge host model (normal stream end, 350ms stall skips stale backlog, fresh event only, busy write retry, >1s latency retained, bounded event history)\n");
    return 0;
}
