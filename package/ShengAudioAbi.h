/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The interface between the sheng audio service (AudioProbe.cpp, IOKit class ShengAudio) and the audio server plug-in that iOS loads
 * (hal/ShengAudioPlugIn.c). The plug-in opens the service, maps three memory types and starts and stops each direction.
 *
 * Memory type 0 is the control page; 1 the playback ring; 2 the capture ring. Rings hold 16-bit little-endian interleaved samples,
 * ring_frames frames each. Sample time t lives at frame t % ring_frames. Sample time 0 of a direction is the frame the DSP plays (or
 * captures) at host time anchor_host of that direction; one frame lasts ticks_per_frame_q32 / 2^32 host ticks. The anchors are set
 * once, when the service starts, so one timeline holds for the whole boot; the service clears each playback period once it has taken it. The service consumes
 * playback frames lead_frames ahead of the play position and fills capture frames lead_frames behind it, so the plug-in writes at least
 * lead_frames ahead and reads at least lead_frames behind. */
#ifndef SHENG_AUDIO_ABI_H
#define SHENG_AUDIO_ABI_H
#include <stdint.h>

#define SHENG_AUDIO_CLASS "ShengAudio"
#define SHENG_AUDIO_MAGIC 0x53484155u        /* 'SHAU' */
#define SHENG_AUDIO_VERSION 2u
#define SHENG_AUDIO_EFFECTS_PROPERTY 0x78736571u /* xseq, legacy CFPropertyList/CFNumber: read-only 0 (generic effects bypassed), not Dolby */
#define SHENG_AUDIO_RATE 48000u
#define SHENG_AUDIO_OUT_CHANNELS 2u
#define SHENG_AUDIO_IN_CHANNELS 1u
#define SHENG_AUDIO_PERIOD_FRAMES 480u        /* 10 ms */
#define SHENG_AUDIO_RING_FRAMES 65536u        /* 1.37 s: room for the 300 ms lead and the audio server's late IO cycles */

#define SHENG_AUDIO_CONTROL_BYTES 4096u
enum {ShengAudioMemoryControl = 0, ShengAudioMemoryOutput = 1, ShengAudioMemoryInput = 2, ShengAudioMemoryActuator = 3};
enum {ShengAudioStartOutput = 0, ShengAudioStopOutput = 1, ShengAudioStartInput = 2, ShengAudioStopInput = 3,
      ShengAudioStartActuator = 5, ShengAudioStopActuator = 6};
/* Scalar input: the address of CoreAudio's host clock frequency constant in the caller (24 MHz, the timer of Apple's chips); the service
 * sets it to this board's timer frequency. */
enum {ShengAudioSetHostClock = 4};
enum {ShengAudioOutputRunning = 1u << 0, ShengAudioInputRunning = 1u << 1, ShengAudioOutputReady = 1u << 2, ShengAudioInputReady = 1u << 3,
      ShengAudioActuatorRunning = 1u << 4};
/* ShengAudioControl.options: additions a plug-in uses only when the service publishes this bit.
 * ActuatorOnly (NativeIOA2 transition profile): the kernel publishes the playback/recording device through NativeIOA2Audio
 * (IOAudio2Device, driven by stock audiomxd), and keeps this ShengAudio service/HAL plug-in solely for the haptics
 * Actuator endpoint. The plug-in then omits the Speaker/input/volume objects so it cannot compete with the native
 * Speaker as the default output device. Old kernels leave the bit clear and the same plug-in behaves as before. */
enum {ShengAudioOptionActuator = 1u << 4, ShengAudioOptionActuatorOnly = 1u << 5};

typedef struct {
    uint32_t magic, version;
    uint32_t rate, out_channels, in_channels, period_frames, ring_frames, lead_frames;
    volatile uint32_t state;                 /* ShengAudio*Running / *Ready bits */
    volatile uint32_t effects_mode;         /* Retired generic control: keep 0, ignore nonzero; ABI slot formerly reserved0 */
    uint64_t ticks_per_frame_q32;            /* host ticks per frame, 32.32 fixed point */
    volatile uint64_t out_anchor_host, in_anchor_host;
    volatile uint64_t out_frames, in_frames; /* frames the service consumed / produced so far */
    volatile uint32_t out_late, in_late;     /* periods the service had to send or deliver without fresh data */
    volatile uint32_t out_seq, in_seq;       /* incremented around anchor updates (odd while writing) */
    volatile uint64_t out_written;           /* the plug-in: the sample time after the last frame it wrote */
    volatile uint64_t in_written;            /* the service: the sample time after the last captured frame in the ring */
    volatile uint64_t out_written_host;      /* the plug-in: host time of its last write */
    volatile uint32_t out_holes;             /* the service: written periods that held a run of 64 or more silent frames */
    volatile uint32_t volume_gain_q24;       /* HAL linear gain, for level-independent dynamics thresholds */
    uint32_t options;                        /* ShengAudioOption* */
    volatile uint64_t out_taken;             /* the service: the sample time after the last frame it took (cleared) in this run */
    volatile uint32_t in_lead_frames;        /* capture safety lead frames (0: plug-in fallback) */
    volatile uint32_t zero_period_frames;    /* fixed ZeroTimeStampPeriod chosen once at service init */
    volatile uint64_t out_consumed;          /* the service: timeline sample time past the last period consumed & cleared */
    volatile int32_t base_lead, drift_min, drift_max, play_resyncs;
    volatile int32_t base_capture, cap_resyncs, dsp_status;
    volatile uint32_t periods_sent, periods_done, late_drops;
} ShengAudioControl;

/* ABI revision 2 additions live in the free space of the control page (same layout as PaganiAudioAbi.h revision 2). The haptic
 * actuator is iOS's CoreHaptics/vibe output device (UID "Actuator"): 48 kHz mono Float32 in IO cycles of 256 frames, mixed by the
 * plug-in into memory type 3 and decoded by the kernel bridge to the vibrator's FIFO. */
#define SHENG_AUDIO_REVISION 2u
#define SHENG_AUDIO_REVISION_MAGIC 0x53484152u   /* 'SHAR' */
#define SHENG_AUDIO_REVISION_OFFSET 1024u
typedef struct {
    uint32_t magic, revision;
    uint32_t actuator_frames;                /* actuator ring frames when the actuator is offered, else 0 */
    uint32_t actuator_rate;
} ShengAudioRevision;

#define SHENG_AUDIO_ACT_MAGIC 0x53484148u        /* 'SHAH' */
#define SHENG_AUDIO_ACT_VERSION 1u
#define SHENG_AUDIO_ACT_RATE 48000u
#define SHENG_AUDIO_ACT_IO_FRAMES 256u
#define SHENG_AUDIO_ACT_SAFETY_FRAMES 128u
#define SHENG_AUDIO_ACT_TAKE_FRAMES 64u
#define SHENG_AUDIO_ACT_RING_FRAMES 16384u
/* r300 diagnostic build: the actuator header also carries the bounded thread-stack probe below.
 * Both the kernel allocation and the HAL map use this constant, so the ring starts at 16384. */
#define SHENG_AUDIO_ACT_HEADER_BYTES 16384u
#define SHENG_AUDIO_ACT_BYTES (SHENG_AUDIO_ACT_HEADER_BYTES + SHENG_AUDIO_ACT_RING_FRAMES * 2u)
#define SHENG_AUDIO_EVENTS 64u
#define SHENG_AUDIO_ACT_EVENTS 32u

/* Bounded, persistent timing history shared by the actuator HAL (shared page) and
 * the kernel bridge (AudioProbe.cpp). host is mach_absolute_time on the board's
 * single monotonic clock; arg and aux carry event-specific values. seq is written
 * last and checked twice by readers, so an entry being overwritten is skipped. */
enum ShengAudioEventKind {
    SHENG_AUDIO_EV_OUT_START = 1, SHENG_AUDIO_EV_OUT_START_EXIT,
    SHENG_AUDIO_EV_OUT_STOP, SHENG_AUDIO_EV_OUT_STOP_EXIT,
    SHENG_AUDIO_EV_IN_START, SHENG_AUDIO_EV_IN_START_EXIT,
    SHENG_AUDIO_EV_IN_STOP, SHENG_AUDIO_EV_IN_STOP_EXIT,
    SHENG_AUDIO_EV_REQ_OUT_START, SHENG_AUDIO_EV_REQ_OUT_STOP,
    SHENG_AUDIO_EV_REQ_IN_START, SHENG_AUDIO_EV_REQ_IN_STOP,
    SHENG_AUDIO_EV_REQ_ACT_START, SHENG_AUDIO_EV_REQ_ACT_STOP,
    SHENG_AUDIO_EV_SPK_PARK, SHENG_AUDIO_EV_SPK_WAKE, SHENG_AUDIO_EV_SPK_PCM,
    SHENG_AUDIO_EV_SPK_START_OBS, SHENG_AUDIO_EV_SPK_STOP_OBS,
    SHENG_AUDIO_EV_HAP_RUN, SHENG_AUDIO_EV_HAP_RUN_END,
    SHENG_AUDIO_EV_HAP_STREAM_BEGIN, SHENG_AUDIO_EV_HAP_LATE_SKIP,
    SHENG_AUDIO_EV_HAP_STALE, SHENG_AUDIO_EV_TORCH_ON, SHENG_AUDIO_EV_TORCH_OFF,
    SHENG_AUDIO_EV_TORCH_REQ, SHENG_AUDIO_EV_AW_GO,
    SHENG_AUDIO_EV_ACT_IO_START = 30, SHENG_AUDIO_EV_ACT_IO_STOP,
    SHENG_AUDIO_EV_ACT_LOUD, SHENG_AUDIO_EV_ACT_QUIET,
    /* r300 haptics-delay diagnostic: controlled HAL and probe milestones. */
    SHENG_AUDIO_EV_ACT_CALL_IN = 34, SHENG_AUDIO_EV_ACT_IO_RETURN,
    SHENG_AUDIO_EV_ACT_ZTS_FIRST, SHENG_AUDIO_EV_ACT_WRITE_FIRST,
    SHENG_AUDIO_EV_ACT_PROBE_DONE
};

typedef struct {
    volatile uint32_t seq, kind;
    volatile uint64_t host, arg, aux;
} ShengAudioEvent;

typedef struct {
    uint32_t magic, version, rate, ring_frames, io_frames, safety_frames, take_frames, reserved0;
    uint64_t ticks_per_frame_q32, anchor_host;
    volatile uint32_t state;
    volatile uint32_t reserved1;
    volatile uint64_t written;
    volatile uint64_t written_host;
    volatile uint64_t taken;
    volatile uint32_t loads, io_starts, io_stops, writes;
    volatile uint64_t frames, dropped_frames;
    volatile uint32_t dropped_writes, peak;
    volatile int32_t ahead_min, ahead_max;
    volatile uint32_t unknown_sets, unknown_selector, unknown_where;
    volatile uint32_t format_sets;
    volatile uint64_t sound_frame, sound_host;
    volatile uint32_t va_device;
    volatile int32_t hog;
    /* HAL timing history: actuator StartIO/StopIO and the first/last nonzero
     * actuator write of each run. Written only through the shared actuator page. */
    volatile uint32_t event_count;
    ShengAudioEvent events[SHENG_AUDIO_ACT_EVENTS];
} ShengAudioActuatorControl;

/* r300 haptics-delay probe: starts at the first Actuator StartIO and samples thread stacks in the audio server
 * (audiomxd hosts both the HAL plug-in and AudioToolbox's haptic server). The HAL writes it; BootLog prints it once
 * after done. Addresses are raw mach_absolute_time/loaded addresses; the base fields let a reader subtract the
 * dyld shared-cache slide for CoreAudio/AudioToolbox and the main executable load base for audiomxd. */
#define SHENG_AUDIO_ACT_PROBE_MAGIC 0x53415052u  /* 'SAPR' */
#define SHENG_AUDIO_ACT_PROBE_OFFSET 4096u
#define SHENG_AUDIO_ACT_PROBE_SAMPLES 32u
#define SHENG_AUDIO_ACT_PROBE_THREADS 4u
#define SHENG_AUDIO_ACT_PROBE_FRAMES 8u
typedef struct {
    volatile uint64_t host;
    volatile uint32_t tid;
    volatile uint32_t nframes;
    volatile uint64_t frames[SHENG_AUDIO_ACT_PROBE_FRAMES];
} ShengAudioActProbeThread;
typedef struct {
    volatile uint32_t magic, done, count, rows;
    volatile int32_t pid;
    volatile uint32_t trigger_tid;
    volatile uint64_t start_host;
    volatile uint64_t base_main;
    volatile uint64_t base_coreaudio, span_coreaudio;
    volatile uint64_t base_audiotoolbox, span_audiotoolbox;
    ShengAudioActProbeThread samples[SHENG_AUDIO_ACT_PROBE_SAMPLES][SHENG_AUDIO_ACT_PROBE_THREADS];
} ShengAudioActProbe;
typedef char sheng_audio_act_probe_layout_fits[(SHENG_AUDIO_ACT_PROBE_OFFSET + sizeof(ShengAudioActProbe) <= SHENG_AUDIO_ACT_HEADER_BYTES) ? 1 : -1];

/* Second half of the control page: the plug-in records what the audio server asked for and it does not answer (selector, object id
 * << 24 | scope fourcc's first byte), so the kernel log names them without the unified log. */
#define SHENG_AUDIO_DIAG_OFFSET 2048u
#define SHENG_AUDIO_DIAG_SLOTS 32u
typedef struct {
    volatile uint32_t count, loads;
    volatile uint32_t selector[SHENG_AUDIO_DIAG_SLOTS], where[SHENG_AUDIO_DIAG_SLOTS];
    volatile uint32_t volume_milli, volume_sets;  /* the output volume (scalar x 1000) and how often the audio server set it */
    volatile uint32_t mix_peak;                   /* the largest output sample before the volume, x 32767 */
    volatile uint32_t in_misses;                  /* input reads that asked for frames the service had not captured yet */
    /* How far ahead of the play position the audio server writes (output time minus now, frames) and how far behind it reads, the
     * least and most of each, and the frames of the last write. */
    volatile int32_t ahead_min, ahead_max, behind_min, behind_max;
    volatile uint32_t io_frames, writes;
    /* Writes that began inside frames already written (another IO context of the audio server mixing into the same ring), and the most
     * frames such a write went back. */
    volatile uint32_t overlaps, overlap_max;
    /* Every frame written; writes that began past the end of the one before (a skipped stretch) and the frames skipped; the time from
     * one write to the next in buckets below 15, 25, 40, 80 and 160 ms and above (one IO cycle of 1024 frames is 21.3 ms). */
    volatile uint32_t frames_total, gaps, gap_frames;
    volatile uint32_t interval[6];
    volatile uint64_t last_end, last_host;
    volatile int32_t skew_min, skew_max;          /* the audio server's current sample time minus the timeline's, least and most */
    /* The audio server's IO thread as the plug-in sees it: current and base priority, scheduling policy, whether it has a time constraint
     * and that constraint's period, computation and constraint (host ticks); the lowest current priority seen. */
    volatile int32_t io_pri, io_base, io_policy, io_tc, io_pri_min;
    volatile uint32_t io_period, io_computation, io_constraint;
    /* CoreAudio's host clock frequency (Hz) after the plug-in asked the service to set it, and that request's result (0 done, -1 the
     * constant was not found, else the kernel's return). */
    volatile uint32_t host_clock;
    volatile int32_t host_clock_result;
    /* VirtualAudio's ActuatorSettingsFactory table on this build (iPadOS 27 24A446, UUID 6776A3C8-...): the J120 product has no row, so
     * a haptics node would throw "Invalid Product Type" in its deferred initialisation. 1 given (kind 1, format "dflt"), 2 already
     * present, 3 another VirtualAudio build, 4 another product, 5 VirtualAudio had initialised first, 6 none/not run. */
    volatile int32_t va_settings;
    /* r17 VirtualAudio routing repair (MediaExperience 24A446 serialization listener 'srzl'/'rwbu'):
     * va_srzl_state 0 waiting, 1 already present, 2 set attempted, 3 successful, negative refused/failed;
     * va_srzl_before/after are the raw listener words ('S'/zero), va_srzl/rwbu_status the HAL results,
     * va_rctx the VirtualAudio routing-context/category, va_progress the MediaExperience progress bits (va_plugin << 1 | serial_done). */
    volatile int32_t va_srzl_state;
    volatile int32_t va_srzl_status, va_rwbu_status;
    volatile uint32_t va_srzl_before, va_srzl_after;
    volatile uint32_t va_rctx, va_progress;
    /* r20 srzl repair diagnostics: retry count and last step (1 resolve MXInitialize, 2 no VirtualAudio id, 3 read srzl,
     * 4 srzl read failed, 5 read rctx, 6 set listeners, 7 readback), pibi fallback status/size/id, MediaExperience gCMSM
     * session/plugin words, last srzl readback status, and exit reason (0 success/already present, non-zero stopped). */
    volatile uint32_t va_iterations, va_step;
    volatile int32_t va_pibi_status, va_pibi_size;
    volatile uint32_t va_pibi_id;
    volatile uint32_t va_gcmsm_session, va_gcmsm_plugin;
    volatile int32_t va_readback_status, va_exit_reason;
    /* r22 VirtualAudio init gate: 'vain' status/value (0 means deferred init complete), HasProperty/settable
     * answers for 'srzl', GetPropertyDataSize status/size, Set attempts, and failed sleeps. */
    volatile int32_t va_vain_status;
    volatile uint32_t va_vain_value;
    volatile int32_t va_has_srzl, va_settable_srzl;
    volatile int32_t va_getsize_status;
    volatile uint32_t va_getsize;
    volatile uint32_t va_srzl_attempts, va_sleep_failures;
    /* r23 VirtualAudio deferred-init diagnostics: ActuatorSettingsFactory_Aspen's static (guard byte 0x755eb8, kind word
     * 0x755dc0, format word 0x755e10) sampled through the tracked VirtualAudio image base (gVaHeader27). va_settings_image is
     * 1 when the image UUID/layout match, 0 before the image is known and negative for another build/layout. va_throw_hook is
     * 1 when VirtualAudio's ___cxa_throw import was rebound (arm64e slot signed with key IA and the slot address) and negative
     * when not found; va_throw_count/offset/type/code record the first exception thrown inside VirtualAudio (the
     * ExceptionBarrier swallows it and leaves the plug-in state at 1 forever; code is the word at exception object +8, which
     * is CAException's status/code). The CoreAudio probes record the system device
     * count, the virtual device ids resolved by UID ("VirtualAudioDevice_Default"/"_Actuator"), and the hog owner of our
     * speaker/actuator devices as 1 this process, 0 none, -1 another process, -2 unreadable. */
    volatile int32_t va_settings_image;
    volatile uint32_t va_settings_guard, va_settings_kind, va_settings_format;
    volatile int32_t va_throw_hook;
    volatile uint32_t va_throw_count, va_throw_offset, va_throw_type, va_throw_code;
    volatile uint32_t va_devices;
    volatile uint32_t va_vad_default, va_vad_actuator;
    volatile int32_t va_hog_device, va_hog_actuator;
} ShengAudioDiag;
/* After it, every distinct property access in the order the audio server made it. 2624 keeps the trace clear of the 576-byte
 * ShengAudioDiag (2048 + 576). */
#define SHENG_AUDIO_TRACE_OFFSET 2624u
#define SHENG_AUDIO_TRACE_SLOTS 128u
typedef struct {
    volatile uint32_t count;
    volatile uint32_t entry[SHENG_AUDIO_TRACE_SLOTS][2];
} ShengAudioTrace;

/* Route probe at the end of the 4096-byte control page (trace ends at 3652), leaving the new upstream fault record at 3800. */
#define SHENG_AUDIO_PROBE_OFFSET 3712u
typedef struct {
    volatile uint32_t count, devices, va_plugin, vad, ours;
    volatile int32_t vold, running;
    volatile int32_t vcsp_status;
    volatile uint32_t vcsp;
    volatile uint32_t category, mode;
    volatile int32_t ports_status;
    volatile uint32_t out_ports, port_type[2];
    volatile uint32_t volume_milli, vol_queries;
    volatile uint32_t act_vad;                 /* VirtualAudioDevice_Actuator VAD id */
    volatile int32_t dacp_status;              /* status of 'dacp' global read on act_vad */
    volatile uint32_t dacp_ports, dacp_type;   /* dacp port array count / first port 'ptyp' */
    volatile int32_t dacp_pact;                /* 1 when a dacp port's 'ptyp' is 'pact' */
} ShengAudioProbe;

/* First output failure of this boot, in the unused tail of the control page (after the board probe).
 * magic is published last; no reader performs hardware I/O. */
#define SHENG_AUDIO_FAULT_OFFSET 3800u
#define SHENG_AUDIO_FAULT_MAGIC 0x53414631u
typedef struct {
    uint32_t magic, stage, amp, phase, reg, value, io, dsp_status;
    uint32_t done_periods, in_flight, dsp_up, recovery;
    uint32_t hardware[24]; /* muted startup failure only; see HALO adapter */
} ShengAudioFault;
#if defined(__cplusplus)
static_assert(SHENG_AUDIO_DIAG_OFFSET + sizeof(ShengAudioDiag) <= SHENG_AUDIO_TRACE_OFFSET);
static_assert(SHENG_AUDIO_TRACE_OFFSET + sizeof(ShengAudioTrace) <= SHENG_AUDIO_PROBE_OFFSET);
static_assert(SHENG_AUDIO_PROBE_OFFSET + sizeof(ShengAudioProbe) <= SHENG_AUDIO_FAULT_OFFSET);
static_assert(SHENG_AUDIO_FAULT_OFFSET + sizeof(ShengAudioFault) <= 4096);
#endif
#endif
