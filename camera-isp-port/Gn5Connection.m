/* SPDX-License-Identifier: GPL-2.0-only */
#import "Gn5Provider.h"
#import "Gn5Features.h"
#include "Nx729jGn5Metadata.h"
#import <Accelerate/Accelerate.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <mach/mach.h>
#include <unistd.h>
#include "QcomCamIsp.h"

/* Same IOKit userspace ABI as the r73 PaganiTorch adapter. */
extern CFMutableDictionaryRef IOServiceMatching(const char *);
extern mach_port_t IOServiceGetMatchingService(mach_port_t,CFDictionaryRef);
extern kern_return_t IOServiceOpen(mach_port_t,mach_port_t,uint32_t,mach_port_t *);
extern kern_return_t IOObjectRelease(mach_port_t);
extern kern_return_t IOServiceClose(mach_port_t);
extern kern_return_t IOConnectCallStructMethod(mach_port_t,uint32_t,const void *,size_t,void *,size_t *);
extern kern_return_t IOConnectMapMemory64(mach_port_t,uint32_t,mach_port_t,uint64_t *,uint64_t *,uint32_t);
extern kern_return_t IOConnectUnmapMemory64(mach_port_t,uint32_t,mach_port_t,uint64_t);

static int call(GNConnection *c,unsigned selector,const void *in,size_t n,void *out,size_t bytes)
{
    size_t actual=bytes;
    int rc=IOConnectCallStructMethod(c->port,selector,in,n,out,&actual);
    return rc ? rc : actual==bytes ? 0 : -1;
}

static int open_port(GNConnection *c)
{
    mach_port_t service=IOServiceGetMatchingService(0,IOServiceMatching("Nx729jGn5Camera"));
    if (!service) return -1;
    int rc=IOServiceOpen(service,mach_task_self(),0,&c->port);
    IOObjectRelease(service);
    return rc;
}

#ifndef GN_HOST_TEST
#include <os/log.h>
#include <time.h>

static uint32_t graphStream;
/* r137: keep the graph channel focused on setup plus still capture. The
 * previous frame-path trace filled both the 64-entry replay ring and the
 * persistent log summary, hiding Camera exits and still-capture events. */
static int graph_wanted(unsigned point)
{
    if (point<=3 || point==12) return 1;
    if (point>=35 && point<=40) return 1;
    if (point==61) return 1;
    if (point>=63 && point<=72) return 1;
    if (point==94) return 1;
    if (point>=95 && point<=118) return 1;
    if (point>=119 && point<=123) return 1;
    if (point>=124 && point<=127) return 1;
    if (point>=145 && point<=151) return 1;
    if (point>=152 && point<=159) return 1;
    if (point>=205 && point<=210) return 1;
    return 0;
}
static unsigned hookArmed[2];
void gn_mark_hook_armed(unsigned point)
{
    if (point>=95 && point<=118)
        __atomic_fetch_or(&hookArmed[0],1u<<(point-95),__ATOMIC_RELAXED);
    else if (point>=124 && point<=127)
        __atomic_fetch_or(&hookArmed[1],1u<<(point-124),__ATOMIC_RELAXED);
}
static void emit_hook_armed(void)
{
    unsigned a=__atomic_load_n(&hookArmed[0],__ATOMIC_RELAXED);
    unsigned b=__atomic_load_n(&hookArmed[1],__ATOMIC_RELAXED);
    if (!a && !b) return;
    GNConnection idOnly={.stream=__atomic_load_n(&graphStream,__ATOMIC_RELAXED)};
    gn_trace(&idOnly,GN_GRAPH,(int)((200u<<24)|(a&0xffffffu)));
    gn_trace(&idOnly,GN_GRAPH,(int)((201u<<24)|(b&0xffffffu)));
}
void gn_graph_trace(unsigned point,unsigned value)
{
    if (!graph_wanted(point)) return;
    GNConnection idOnly={.stream=__atomic_load_n(&graphStream,__ATOMIC_RELAXED)};
    gn_trace(&idOnly,GN_GRAPH,(int)((point<<24)|(value&0xffffff)));
}

void gn_trace(GNConnection *c,uint32_t stage,int result)
{
    GNTrace event={stage,result,c ? __atomic_load_n(&c->stream,__ATOMIC_RELAXED) : 0,
                   clock_gettime_nsec_np(CLOCK_UPTIME_RAW)};
    if (stage==GN_START) __atomic_store_n(&graphStream,event.stream,__ATOMIC_RELAXED);
    // Keep graph callbacks and the replay timer independent. Never hold a
    // provider-wide lock across service matching, open, or a synchronous RPC.
    GNConnection trace={0};
    if (c && c->port) {
        call(c,GN_TRACE,&event,sizeof event,NULL,0);
        return;
    }
    int rc=open_port(&trace);
    if (rc) {
        os_log_error(OS_LOG_DEFAULT,"[gn5] stage=%u value=%d service open failed: %d",stage,result,rc);
        return;
    }
    call(&trace,GN_TRACE,&event,sizeof event,NULL,0);
    IOServiceClose(trace.port);
}

__attribute__((constructor)) static void gn_loaded(void)
{
    // Keep service matching outside the dyld initializer.
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),^{
        // Independent of the stream queue so a blocked start is visible too.
        static dispatch_source_t summary;
        summary=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,
            dispatch_get_global_queue(QOS_CLASS_UTILITY,0));
        dispatch_source_set_timer(summary,dispatch_time(DISPATCH_TIME_NOW,3*NSEC_PER_SEC),
                                  10*NSEC_PER_SEC,100*NSEC_PER_MSEC);
        __block unsigned remaining=600;
        dispatch_source_set_event_handler(summary,^{
            emit_hook_armed();
            gn_trace(NULL,GN_SUMMARY,0);
            if (!--remaining) dispatch_source_cancel(summary);
        });
        dispatch_resume(summary);
        gn_trace(NULL,GN_LOADED,0);
    });
}
#endif

int gn_connect(GNConnection *c)
{
    int rc=open_port(c);
    if (rc) return rc;
    NxCamDeviceInfo info;
    if (call(c,NX_CAM_SEL_GET_INFO,NULL,0,&info,sizeof info) ||
        info.magic!=NX_CAM_BRIDGE_MAGIC || info.version!=NX_CAM_BRIDGE_VERSION ||
        !info.sensor_count || info.max_width<8160 || info.max_height<6120 || info.ring_slots<3) {
        gn_disconnect(c);
        return -1;
    }
    return 0;
}

int gn_stop(GNConnection *c)
{
    int rc=0;
    if (c->running) {
        rc=call(c,NX_CAM_SEL_STOP_STREAM,NULL,0,NULL,0);
        if (rc) return rc;
        c->running=false;
    }
    if (c->open) {
        rc=call(c,NX_CAM_SEL_CLOSE_SESSION,NULL,0,NULL,0);
        if (!rc) c->open=false;
    }
    return rc;
}

void gn_disconnect(GNConnection *c)
{
    gn_stop(c);
    if (c->port) IOServiceClose(c->port);
    *c=(GNConnection){0};
}

int gn_start(GNConnection *c,NxCamStreamConfig config)
{
    if (!c->port || c->open) return -1;
    int rc=call(c,NX_CAM_SEL_OPEN_SESSION,NULL,0,NULL,0);
    if (rc) return rc;
    c->open=true;
    rc=call(c,NX_CAM_SEL_CONFIGURE_STREAM,&config,sizeof config,NULL,0);
    if (!rc) rc=call(c,NX_CAM_SEL_START_STREAM,NULL,0,NULL,0);
    if (rc) gn_stop(c);
    else c->running=true;
    return rc;
}

int gn_set_3a(GNConnection *c,const GN3ASettings *s)
{
    if (!c || !c->port || !s) return -1;
    return call(c,GN_SET_3A,s,sizeof *s,NULL,0);
}

int gn_focus(GNConnection *c,const GNFocusCommand *f)
{
    if (!c || !c->port || !f) return -1;
    return call(c,GN_FOCUS,f,sizeof *f,NULL,0);
}

#if GN_HARDWARE_PROBE
// One diagnostic lease. The kernel publishes a snapshot only after probe,
// DMA and metering settle. Never map or persist its pixels.
int gn_probe_frame(void)
{
    GNConnection c={0};
    NxGn5Burst plan;
    int step=1, rc=nx_gn5_plan(NX_GN5_PREVIEW,800,32,&plan);
    if (!rc) rc=gn_connect(&c);
    if (!rc) {
        step=2;
        gn_trace(&c,GN_PROBE,step<<24);
        rc=gn_start(&c,plan.stream);
    }
    unsigned frame=0;
    if (!rc) {
        gn_trace(&c,GN_PROBE,3<<24);
        step=5;
        for (unsigned i=0;i<2000;i++) {
            NxCamFrameDesc d={0};
            rc=call(&c,NX_CAM_SEL_ACQUIRE_FRAME,NULL,0,&d,sizeof d);
            if ((uint32_t)rc==0xe00002d8u) { usleep(20000); continue; }
            if (rc) { step=4; break; }
            bool good=d.buffer_id && d.frame_id && d.timestamp_ns && !d.status &&
                d.width==plan.stream.width && d.height==plan.stream.height &&
                d.stride==plan.stream.bytes_per_line && d.bytes==(uint64_t)d.stride*d.height;
            rc=call(&c,NX_CAM_SEL_RELEASE_FRAME,&d,sizeof d,NULL,0);
            step=rc ? 7 : good ? 9 : 6;
            if (step==9) frame=d.frame_id;
            break;
        }
    }
    int stop=gn_stop(&c);
    if (stop) { step=8; rc=stop; }
    gn_disconnect(&c);
    return (step<<24)|((rc ? (unsigned)rc : frame)&0xffffff);
}
#endif

void gn_probe_once(void)
{
#if GN_HARDWARE_PROBE
    static dispatch_once_t once;
    dispatch_once(&once,^{
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY,0),^{
            gn_trace(NULL,GN_PROBE,1<<24);
            int result=gn_probe_frame();
            gn_trace(NULL,GN_PROBE,result);
            (void)result;
        });
    });
#endif
}

/* Reuse IOSurface-backed preview buffers. The old per-frame CVPixelBufferCreate
 * allocated a new IOSurface for every frame, which dominated the 30/60 fps
 * budget even before RAW10 conversion. */
static pthread_mutex_t previewPoolLock=PTHREAD_MUTEX_INITIALIZER;
static unsigned previewPoolW,previewPoolH;
static OSType previewPoolFormat;
static CVPixelBufferPoolRef previewPool;

static CVPixelBufferRef previewPixel(unsigned w,unsigned h,OSType format)
{
    CVPixelBufferRef pixel=NULL;
    pthread_mutex_lock(&previewPoolLock);
    if (previewPool && (previewPoolW!=w || previewPoolH!=h || previewPoolFormat!=format)) {
        CVPixelBufferPoolRelease(previewPool);
        previewPool=NULL;
    }
    if (!previewPool) {
        NSDictionary *poolAttrs=@{(__bridge NSString *)kCVPixelBufferPoolMinimumBufferCountKey:@4};
        NSDictionary *attrs=@{(__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey:@{}};
        if (!CVPixelBufferPoolCreate(NULL,(__bridge CFDictionaryRef)poolAttrs,
                                     (__bridge CFDictionaryRef)attrs,&previewPool)) {
            previewPoolW=w; previewPoolH=h; previewPoolFormat=format;
        }
    }
    if (previewPool) CVPixelBufferPoolCreatePixelBuffer(NULL,previewPool,&pixel);
    pthread_mutex_unlock(&previewPoolLock);
    if (!pixel) {
        NSDictionary *attrs=@{(__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey:@{}};
        if (CVPixelBufferCreate(NULL,w,h,format,(__bridge CFDictionaryRef)attrs,&pixel)) return NULL;
    }
    return pixel;
}

typedef struct {
    const uint8_t *base;
    unsigned cw,ch,stride,w,h,workers;
    uint32_t yStride,uvStride;
    uint8_t *y,*uv;
    int fullRange,error;
} PreviewConvert;

static void previewRows(void *context,size_t index)
{
    PreviewConvert *j=context;
    uint32_t row0=(uint32_t)(((uint64_t)j->h*index)/j->workers);
    uint32_t row1=(uint32_t)(((uint64_t)j->h*(index+1))/j->workers);
    if (row0>=row1) return;
    int rc=qcom_cam_debayer_raw10_to_nv12_planes(j->base,j->cw,j->ch,j->stride,QCOM_CAM_BAYER_GRBG,
        j->y,j->yStride,j->uv,j->uvStride,j->w,j->h,j->fullRange,row0,row1);
    if (rc) __atomic_store_n(&j->error,rc,__ATOMIC_RELAXED);
}

/* Debayer the cropped RAW10 view directly into locked IOSurface planes with
 * independent strides. Rows are independent, so 8 workers split the frame at
 * 1080p60; the output remains bit-identical to the former packed converter. */
static int preview(const NxGn5Raw *raw,NxCamStreamConfig cfg,GNSize size,CVPixelBufferRef *out)
{
    unsigned w=size.width,h=size.height;
    size_t bytes=qcom_cam_nv12_bytes(w,h);
    if (!bytes || w>cfg.width || h>cfg.height) return -1;
    unsigned cw=cfg.width,ch=cfg.height;
    if (cw*h>ch*w) cw=(ch*w/h)&~3u;
    else ch=(cw*h/w)&~1u;
    if (size.zoom>1 && size.zoom<=2) {
        cw=(unsigned)(cw/size.zoom)&~3u;
        ch=(unsigned)(ch/size.zoom)&~1u;
    }
    if (cw<4 || ch<4) return -1;
    unsigned x=((cfg.width-cw)/2)&~3u,y=((cfg.height-ch)/2)&~1u;
    const uint8_t *base=raw->raw+(size_t)y*raw->stride+x/4*5;
    CVPixelBufferRef pixel=previewPixel(w,h,size.format);
    if (!pixel) return -1;
    int rc=CVPixelBufferLockBaseAddress(pixel,0);
    if (!rc) {
        PreviewConvert job={
            .base=base,.cw=cw,.ch=ch,.stride=raw->stride,.w=w,.h=h,
            .workers=h>=240 ? 8 : 1,
            .yStride=(uint32_t)CVPixelBufferGetBytesPerRowOfPlane(pixel,0),
            .uvStride=(uint32_t)CVPixelBufferGetBytesPerRowOfPlane(pixel,1),
            .y=CVPixelBufferGetBaseAddressOfPlane(pixel,0),
            .uv=CVPixelBufferGetBaseAddressOfPlane(pixel,1),
            .fullRange=size.format!=kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
            .error=0};
        if (!job.y || !job.uv) rc=-1;
        else if (job.workers>1) dispatch_apply_f(job.workers,
            dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE,0),&job,previewRows);
        else previewRows(&job,0);
        if (!rc) rc=job.error;
        int unlock=CVPixelBufferUnlockBaseAddress(pixel,0);
        if (!rc) rc=unlock;
    }
    if (rc) { CVPixelBufferRelease(pixel); return rc; }
    CVBufferSetAttachment(pixel,kCVImageBufferColorPrimariesKey,
                          kCVImageBufferColorPrimaries_ITU_R_709_2,kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(pixel,kCVImageBufferTransferFunctionKey,
                          kCVImageBufferTransferFunction_ITU_R_709_2,kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(pixel,kCVImageBufferYCbCrMatrixKey,kCVImageBufferYCbCrMatrix_ITU_R_601_4,
                          kCVAttachmentMode_ShouldPropagate);
    *out=pixel;
    return 0;
}

// Scale the two planes separately so chroma pairs stay aligned. Never
// resample the Bayer mosaic or change the negotiated output dimensions.
static CVPixelBufferRef zoomStill(CVPixelBufferRef src,GNSize photo,double zoom)
{
    if (!(zoom>1 && zoom<=2)) return CVPixelBufferRetain(src);
    CVPixelBufferRef dst=NULL;
    NSDictionary *attrs=@{(__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey:@{}};
    if (CVPixelBufferCreate(NULL,photo.width,photo.height,photo.format,
                            (__bridge CFDictionaryRef)attrs,&dst)) return NULL;
    if (CVPixelBufferLockBaseAddress(src,kCVPixelBufferLock_ReadOnly)) { CVPixelBufferRelease(dst); return NULL; }
    int rc=CVPixelBufferLockBaseAddress(dst,0);
    if (!rc) {
        unsigned w=(unsigned)(photo.width/zoom)&~1u,h=(unsigned)(photo.height/zoom)&~1u;
        unsigned x=((photo.width-w)/2)&~1u,y=((photo.height-h)/2)&~1u;
        for (unsigned i=0;i<2 && !rc;i++) {
            size_t stride=CVPixelBufferGetBytesPerRowOfPlane(src,i);
            uint8_t *base=CVPixelBufferGetBaseAddressOfPlane(src,i);
            vImage_Buffer in={base+(y>>i)*stride+x,h>>i,w>>i,stride};
            vImage_Buffer out={CVPixelBufferGetBaseAddressOfPlane(dst,i),photo.height>>i,
                               photo.width>>i,CVPixelBufferGetBytesPerRowOfPlane(dst,i)};
            rc=i ? vImageScale_CbCr8(&in,&out,NULL,kvImageHighQualityResampling) :
                   vImageScale_Planar8(&in,&out,NULL,kvImageHighQualityResampling);
        }
        CVPixelBufferUnlockBaseAddress(dst,0);
    }
    CVPixelBufferUnlockBaseAddress(src,kCVPixelBufferLock_ReadOnly);
    if (rc) { CVPixelBufferRelease(dst); return NULL; }
    CVBufferPropagateAttachments(src,dst);
    return dst;
}

int gn_pull(GNConnection *c,NxCamStreamConfig cfg,uint64_t *last,GNSize size,GNSize photo,GNFrame handler)
{
    NxCamFrameDesc d;
    int rc=call(c,NX_CAM_SEL_ACQUIRE_FRAME,NULL,0,&d,sizeof d);
    if ((uint32_t)rc==0xe00002d8u) return 0; /* kIOReturnNotReady */
    if (rc) return rc;
    if (!handler) return call(c,NX_CAM_SEL_RELEASE_FRAME,&d,sizeof d,NULL,0);
    GNMapping m;
    uint64_t addr=0, mappedBytes=0;
    CVPixelBufferRef pixel=NULL;
    CVPixelBufferRef __block still=NULL;
    CMTime pts=CMTimeMake((int64_t)d.timestamp_ns,1000000000);
    rc=-1;
    if (d.buffer_id && d.frame_id && !d.status && d.timestamp_ns>*last && d.timestamp_ns<=INT64_MAX &&
        d.width==cfg.width && d.height==cfg.height && d.stride==cfg.bytes_per_line &&
        d.bytes==(uint64_t)d.stride*d.height &&
        !call(c,GN_GET_MAPPING,&d,sizeof d,&m,sizeof m) && m.frame==d.frame_id &&
        !IOConnectMapMemory64(c->port,m.type,mach_task_self(),&addr,&mappedBytes,0x1001 /* anywhere | read-only */)) {
        if (addr && mappedBytes>=d.bytes) {
            NxGn5Raw raw={.raw=(const uint8_t *)addr,.size=d.bytes,.stride=d.stride};
            NxGn5PhotoFrame meta={.frame_id=m.frame,.lines=m.lines,.gain32=m.gain32,
                                   .red=m.red,.blue=m.blue,.settled=true};
            rc=preview(&raw,cfg,size,&pixel);
            if (!rc) {
                NxGn5Metadata metaInfo;
                nx_gn5_metadata_init(&metaInfo,&cfg,size.width,size.height,size.zoom,
                                     d.frame_id,false);
                metaInfo.lines=m.lines;
                metaInfo.gain32=m.gain32;
                metaInfo.exposure_time_ns=m.exposure_time_ns;
                metaInfo.ae_stable=m.ae_stable;
                metaInfo.awb_stable=m.awb_stable;
                metaInfo.focus_state=m.focus_state;
                metaInfo.focus_position=m.focus_state ? m.focus_position : 512;
                metaInfo.af_stable=(m.focus_state==1 || m.focus_state==5 || m.focus_state==6);
                metaInfo.af_status=(m.focus_state>=2 && m.focus_state<=4) ? 2u : 4u;
                metaInfo.focusing_method=1;
                metaInfo.focus_command_id=c->focus_command_id;
                nx_gn5_attach_metadata(pixel,&metaInfo);
            }
            if (!rc && photo.width) {
                if (!photo.height || photo.width>d.width || photo.height>d.height ||
                    (photo.width%4) || (photo.height%2) ||
                    photo.format!=kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) rc=-1;
                else {
                    // Preserve RAW10 packing and the GRBG phase at the crop origin.
                    unsigned x=((d.width-photo.width)/2)&~3u;
                    unsigned y=((d.height-photo.height)/2)&~1u;
                    size_t offset=(size_t)y*d.stride+x/4*5;
                    raw.raw+=offset;
                    raw.size-=offset;
                    rc=nx_gn5_deliver_photo(&raw,&meta,1,photo.width,photo.height,pts,
                        ^(CVPixelBufferRef buffer,CMTime time){ still=zoomStill(buffer,photo,size.zoom); });
                    if (!still) rc=-1;
                    if (still) {
                        NxGn5Metadata stillMeta;
                        nx_gn5_metadata_init(&stillMeta,&cfg,photo.width,photo.height,size.zoom,
                                             d.frame_id,true);
                        stillMeta.lines=m.lines;
                        stillMeta.gain32=m.gain32;
                        stillMeta.exposure_time_ns=m.exposure_time_ns;
                        stillMeta.ae_stable=m.ae_stable;
                        stillMeta.awb_stable=m.awb_stable;
                        stillMeta.focus_state=m.focus_state;
                        stillMeta.focus_position=m.focus_state ? m.focus_position : 512;
                        stillMeta.af_stable=(m.focus_state==1 || m.focus_state==5 || m.focus_state==6);
                        stillMeta.af_status=(m.focus_state>=2 && m.focus_state<=4) ? 2u : 4u;
                        stillMeta.focusing_method=1;
                        stillMeta.focus_command_id=c->focus_command_id;
                        nx_gn5_attach_metadata(still,&stillMeta);
                    }
                }
            }
        }
        if (IOConnectUnmapMemory64(c->port,m.type,mach_task_self(),addr)) {
            /* Closing the connection must revoke mappings before DMA reuse. */
            IOServiceClose(c->port);
            *c=(GNConnection){0};
            if (pixel) CVPixelBufferRelease(pixel);
            if (still) CVPixelBufferRelease(still);
            return -1;
        }
    }
    if (call(c,NX_CAM_SEL_RELEASE_FRAME,&d,sizeof d,NULL,0)) rc=-1;
    if (!rc && pixel) {
        bool first=!*last;
        *last=d.timestamp_ns;
        handler(pixel,still,pts); /* safe to stop or relinquish from the callback */
        if (first) gn_trace(c,GN_DELIVERED,d.frame_id);
    }
    if (pixel) CVPixelBufferRelease(pixel);
    if (still) CVPixelBufferRelease(still);
    return rc;
}
