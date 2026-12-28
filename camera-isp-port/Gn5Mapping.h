#pragma once
#include <stdint.h>

/* A memory type identifies one immutable snapshot on one connection. */
enum { GN_GET_MAPPING=9, GN_TRACE=10, GN_SET_3A=11, GN_FOCUS=12 };
enum { GN_LOADED, GN_FACTORY, GN_CREATED, GN_CONTROL, GN_HANDLER, GN_START,
       GN_DELIVERED, GN_ERROR, GN_CONFIG, GN_ENABLE, GN_TRIGGER, GN_PHOTO,
       GN_DEVICE_INIT, GN_PORTS, GN_PORT_RESULT, GN_PROBE, GN_QUERY, GN_REJECT,
       GN_ENTER, GN_RETURN, GN_ATTACH, GN_ACCEPT, GN_STILL_RETURN, GN_STOP,
       GN_PREVIEW_SIZE, GN_STILL_SIZE, GN_PREVIEW_FMT, GN_STILL_FMT, GN_CONFIG_TYPES,
       GN_GRAPH, GN_GRAPH_ERROR, GN_SUMMARY, GN_STAGE_COUNT };
typedef struct { uint32_t stage; int32_t result; uint32_t stream; uint64_t ns; } GNTrace;
typedef struct {
    uint32_t type, frame, lines, gain32, red, blue;
    uint32_t focus_position, focus_state;
    uint32_t ae_stable, awb_stable;
    uint32_t exposure_time_ns;
} GNMapping;
/* Provider -> kernel 3A settings (same field semantics as NxGn5Settings). */
typedef struct {
    int32_t ev_thirds;
    uint32_t mains_hz, x, y, max_lines, max_gain32;
    uint32_t lines, gain32, red, blue;
    uint32_t ae_lock, awb_lock;
} GN3ASettings;
enum { GN_FOCUS_START=0, GN_FOCUS_MANUAL=1, GN_FOCUS_PARK=2, GN_FOCUS_RELOCK=3, GN_FOCUS_LOCK=4 };
typedef struct { uint32_t op, x, y, code, continuous; } GNFocusCommand;
