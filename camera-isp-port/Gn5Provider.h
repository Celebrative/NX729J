/* SPDX-License-Identifier: GPL-2.0-only */
#import "Nx729jGn5Output.h"

/* 24A446 CoreMedia class ABI. Use Clang's field qualifiers so dyld initializes
 * the same address-diverse data and callback fields as the stock provider. */
#if __has_feature(ptrauth_calls) && !defined(GN_HOST_TEST)
#include <ptrauth.h>
#define GN_DATA(tag) __ptrauth(ptrauth_key_asda,1,tag)
#define GN_FN(tag) __ptrauth(ptrauth_key_asia,1,tag)
#else
#define GN_DATA(tag)
#define GN_FN(tag)
#endif

/* 24A446 H16ISP.mediacapture: device table 275eaa5c0, stream 275eaa7e0.
 * The first word is reserved, followed by base and derived classes. */
#if defined(GN_HOST_TEST) && defined(__x86_64__)
/* Intel CoreMedia uses 4-byte packing (CMDerivedObjectCreate reads
 * derivedStorageSize at +4). The arm64e H16 table has it at +8. */
#pragma pack(push,4)
#endif
typedef struct {
    uint32_t version;
    uintptr_t size;
    void *reserved;
    OSStatus (* GN_FN(0x3af8) invalidate)(CFTypeRef);
    void (* GN_FN(0x5680) finalize)(CFTypeRef);
    void *debug;
    OSStatus (* GN_FN(0x9725) get)(CFTypeRef,CFStringRef,CFAllocatorRef,CFTypeRef *);
    OSStatus (* GN_FN(0x2724) set)(CFTypeRef,CFStringRef,CFTypeRef);
    void *unused[4];
} GNBase;
typedef OSStatus (*GNControl)(CFTypeRef,CFArrayRef,CFDictionaryRef);
typedef struct {
    uint32_t version;
    OSStatus (* GN_FN(0x14b9) processing)(CFTypeRef,CFAllocatorRef,CFDictionaryRef,CFTypeRef *);
    GNControl GN_FN(0x0d64) request;
    GNControl GN_FN(0x8abf) relinquish;
    void *calibration, *unused[3];
} GNDevice;
typedef struct {
    uint32_t version;
    OSStatus (* GN_FN(0x0d9f) start)(CFTypeRef);
    OSStatus (* GN_FN(0x82f5) stop)(CFTypeRef);
    OSStatus (* GN_FN(0xd980) attach)(CFTypeRef,CMSampleBufferRef,CFDictionaryRef);
    void *unused[2];
} GNStream;
#if defined(GN_HOST_TEST) && defined(__x86_64__)
#pragma pack(pop)
_Static_assert(offsetof(GNBase,size)==4,"Intel CoreMedia");
#else
_Static_assert(offsetof(GNBase,size)==8 && sizeof(GNBase)==96,"24A446 base layout");
_Static_assert(offsetof(GNBase,invalidate)==24 && offsetof(GNBase,finalize)==32 &&
               offsetof(GNBase,get)==48 && offsetof(GNBase,set)==56,"24A446 property callbacks");
_Static_assert(offsetof(GNDevice,request)==16 && offsetof(GNDevice,relinquish)==24 &&
               offsetof(GNStream,start)==8 && offsetof(GNStream,stop)==16 &&
               offsetof(GNStream,attach)==24,"24A446 capture callbacks");
#endif
typedef struct {
    uintptr_t reserved;
    const GNBase * GN_DATA(0xb911) base;
    union {
        const GNDevice * GN_DATA(0xe0cc) device;
        const GNStream * GN_DATA(0x49c6) stream;
    };
} GNTable;
#undef GN_FN
#undef GN_DATA
_Static_assert(sizeof(GNTable)==24,"24A446 table layout");
__attribute__((visibility("default")))
OSStatus H6ISPCaptureDeviceCreate(CFAllocatorRef,CFTypeRef,CFTypeRef *);

/* Bridge v2 extension: GET_MAPPING takes the acquired descriptor. The
 * memory type is scoped to the connection/lease, never a physical address.
 * Only settled, cache-synchronized frames may be returned. */
#include "Gn5Mapping.h"
typedef struct { mach_port_t port; bool open, running; uint32_t stream;
                 uint32_t focus_command_id; } GNConnection;
#ifdef GN_HOST_TEST
#define gn_trace(c,stage,result) ((void)0)
#else
void gn_trace(GNConnection *,uint32_t,int);
#endif
int gn_connect(GNConnection *);
int gn_start(GNConnection *, NxCamStreamConfig);
int gn_stop(GNConnection *);
void gn_disconnect(GNConnection *);
int gn_set_3a(GNConnection *, const GN3ASettings *);
int gn_focus(GNConnection *, const GNFocusCommand *);
typedef struct { uint32_t width,height,format; double zoom; } GNSize;
typedef void (^GNFrame)(CVPixelBufferRef preview,CVPixelBufferRef still,CMTime);
int gn_pull(GNConnection *, NxCamStreamConfig, uint64_t *, GNSize, GNSize, GNFrame);
