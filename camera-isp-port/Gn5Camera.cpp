// SPDX-License-Identifier: GPL-2.0-only
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <mach/kmod.h>
#include <sys/errno.h>
#include "Gn5Mapping.h"
#include "Nx729jGn5Photo.h"
#include "Nx729jGn5Irq.h"

extern "C" {
void proc_selfname(char *, int);
void nx_gn5_commit(int);
extern kmod_info_t g_kernel_kmod_info;
void gn5_init_classes(void) __asm__("__GLOBAL__sub_I_Gn5Camera.cpp");
}

class Nx729jGn5Camera : public IOService {
    OSDeclareDefaultStructors(Nx729jGn5Camera)
};
OSDefineMetaClassAndStructors(Nx729jGn5Camera, IOService)

namespace {
// One physical CCI/PHY/IFE route. Only the worker touches the live bridge.
struct Capture {
    IOLock *lock;
    IOUserClient *owner;
    NxCamBridge bridge;
    NxGn5Session session;
    NxGn5XnuPool *pool;
    NxGn5Photo photo;
    NxGn5Focus focus;
    NxGn5LensCci lens;
    GN3ASettings pending3a;
    GNFocusCommand pendingFocus;
    IOBufferMemoryDescriptor *image;
    IOBufferMemoryDescriptor *freeImages[2];
    unsigned freeImageCount;
    NxCamFrameDesc frame;
    GNMapping mapping;
    uint32_t token;
    bool active, stop, leased, failed, pinned, sawDma;
    bool have3a, haveFocus, focusTried, focusReady;
} cam;

// Keep the last camera checkpoints across client teardown. The r79 message
// buffer held just 6.5 seconds when the capture daemon was active.
struct Diagnostics {
    GNTrace history[64], graph[256], graphError;
    unsigned events, session;
    uint32_t calls, sensor, vote, frames, lastSelector, lastFailure;
    uint32_t irqTop, irqRx, irqPath, irqDone, ifeFault, busIrq, consumed;
    uint32_t csid[12];
    int boardResult, cleanup, fault;
    int voteStage, voteError, voteStep;
} diag;

struct Guard {
    Guard() { IOLockLock(cam.lock); }
    ~Guard() { IOLockUnlock(cam.lock); }
};

void discard()
{
    if (cam.image) {
        if (cam.freeImageCount<2) cam.freeImages[cam.freeImageCount++]=cam.image;
        else cam.image->release();
    }
    cam.image=nullptr;
    cam.leased=false;
}

void releaseImageCache()
{
    while (cam.freeImageCount) cam.freeImages[--cam.freeImageCount]->release();
}

int openPool(void);
int openFocus(void);

static NxGn5Settings photoSettings(const GN3ASettings &g)
{
    NxGn5Settings s={};
    s.ev_thirds=g.ev_thirds;
    s.mains_hz=g.mains_hz;
    s.x=g.x; s.y=g.y;
    s.max_lines=g.max_lines; s.max_gain32=g.max_gain32;
    s.lines=g.lines; s.gain32=g.gain32;
    s.red=g.red; s.blue=g.blue;
    s.ae_lock=g.ae_lock!=0; s.awb_lock=g.awb_lock!=0;
    return s;
}

int pump(void *, NxCamBridge *)
{
    {
        Guard lock;
        if (cam.stop) return 1;
    }
    // The session has completed its board votes by the first dispatch.
    // Accessing SMMU MMIO before that faults on an unpowered block.
    int ready=openPool();
    if (ready) return ready;
    if (!cam.photo.ready) {
        GN3ASettings initial={}; bool haveInitial=false;
        { Guard lock; initial=cam.pending3a; haveInitial=cam.have3a; }
        NxGn5Settings settings=haveInitial ? photoSettings(initial) : NxGn5Settings{};
        if (!haveInitial) settings.x=settings.y=500;
        int rc=nx_gn5_photo_open(&cam.photo,cam.session.ops.bus,cam.session.mode,
                                  cam.session.bridge->config.fps,2,&settings);
        if (rc) return rc;
    }
    if (!cam.focusTried) (void)openFocus();
    GN3ASettings gs={}; bool apply3a=false;
    { Guard lock; gs=cam.pending3a; apply3a=cam.have3a; if (apply3a) cam.have3a=false; }
    if (apply3a) {
        NxGn5Settings settings=photoSettings(gs);
        int rc=nx_gn5_photo_settings(&cam.photo,&settings);
        IOLog("[gn5] 3a ev=%d xy=%u,%u lines=%u gain=%u lock=%u/%u rc=%d\n",
              gs.ev_thirds,gs.x,gs.y,gs.lines,gs.gain32,gs.ae_lock,gs.awb_lock,rc);
    }
    GNFocusCommand fc={}; bool applyFocus=false;
    { Guard lock; fc=cam.pendingFocus; applyFocus=cam.haveFocus; if (applyFocus) cam.haveFocus=false; }
    if (applyFocus) {
        int rc=-EINVAL;
        if (cam.focusReady) {
            if (fc.op==GN_FOCUS_START || fc.op==GN_FOCUS_RELOCK) {
                uint64_t now=cam.focus.timestamp;
                rc=nx_gn5_focus_start(&cam.focus,fc.x,fc.y,fc.continuous!=0,now);
            } else if (fc.op==GN_FOCUS_MANUAL) {
                rc=nx_gn5_focus_manual(&cam.focus,fc.code);
            } else if (fc.op==GN_FOCUS_PARK) {
                rc=nx_gn5_focus_park(&cam.focus);
            } else if (fc.op==GN_FOCUS_LOCK) {
                if (cam.focus.state!=NX_AF_OFF && cam.focus.state!=NX_AF_ERROR &&
                    cam.focus.state!=NX_AF_MANUAL) {
                    cam.focus.continuous=0;
                    cam.focus.state=NX_AF_LOCKED;
                    rc=0;
                } else if (cam.focus.state==NX_AF_MANUAL) {
                    cam.focus.continuous=0;
                    rc=0;
                }
            }
        }
        IOLog("[gn5] focus cmd op=%u xy=%u,%u code=%u cont=%u rc=%d pos=%u state=%u\n",
              fc.op,fc.x,fc.y,fc.code,fc.continuous,rc,
              (unsigned)cam.focus.position,(unsigned)cam.focus.state);
    }
    auto *dma=nx_gn5_xnu_dma(cam.pool);
    NxCamFrameDesc d={};
    const void *raw=nullptr;
    int rc=nx_gn5_dma_acquire(dma,&d,&raw);
    if (rc) return rc==-EAGAIN ? 0 : rc;
    { Guard lock; ++diag.frames; }
    if (!cam.sawDma) {
        cam.sawDma=true;
        IOLog("[gn5] first DMA frame=%u bytes=%u\n",d.frame_id,(unsigned)d.bytes);
    }
    NxGn5PhotoFrame meta={};
    rc=nx_gn5_photo_frame(&cam.photo,cam.focusReady ? &cam.focus : nullptr,
                          &d,raw,d.bytes,&meta);
    bool wanted;
    {
        Guard lock;
        wanted=!cam.image && !cam.stop && !rc && meta.settled;
    }
    // Never map the DMA pool. A mapping surviving client death can only
    // retain this frame, including a zeroed final partial 16 KiB page.
    if (wanted) {
        size_t size=(d.bytes+16383u)&~16383u;
        IOBufferMemoryDescriptor *m=nullptr;
        {
            Guard lock;
            if (cam.freeImageCount) m=cam.freeImages[--cam.freeImageCount];
        }
        if (m && m->getLength()!=(IOByteCount)size) { m->release(); m=nullptr; }
        if (!m) m=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
            (IOOptionBits)kIODirectionOut | (IOOptionBits)kIOMemoryPageable,size,16384);
        if (!m || !m->getBytesNoCopy()) {
            if (m) m->release();
            rc=-ENOMEM;
        } else {
            auto *dst=static_cast<uint8_t *>(m->getBytesNoCopy());
            memcpy(dst,raw,d.bytes);
            bzero(dst+d.bytes,size-d.bytes);
            Guard lock;
            if (cam.image || cam.stop) {
                if (cam.freeImageCount<2) cam.freeImages[cam.freeImageCount++]=m;
                else m->release();
            } else {
                cam.image=m;
                if (!++cam.token) ++cam.token;
                cam.frame=d;
                cam.frame.buffer_id=cam.token;
                uint32_t vts=nx_gn5_frame_lines(cam.photo.mode,cam.photo.fps);
                uint32_t fps=cam.photo.fps;
                uint32_t exp_ns=(vts && fps) ?
                    (uint32_t)(((uint64_t)meta.lines*1000000000ULL)/((uint64_t)vts*fps)) : 0;
                uint32_t fpos=cam.focusReady ? cam.focus.position : 0;
                uint32_t fstate=cam.focusReady ? (uint32_t)cam.focus.state : 0;
                uint32_t stable=cam.photo.pending==0;
                cam.mapping={cam.token,d.frame_id,meta.lines,meta.gain32,meta.red,meta.blue,
                             fpos,fstate,stable,stable,exp_ns};
                if (cam.token==1) IOLog("[gn5] first settled RAW10 %ux%u\n",d.width,d.height);
            }
        }
    }
    int release=nx_gn5_dma_release(dma,&d);
    return release ? release : rc;
}
}

#include "Gn5Board.inc"

namespace {
void worker(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(),"nx729j-camera");
    auto &s=cam.session;
    int rc=runBoard(s);
    int focus_park=-1;
    if (cam.focusReady && cam.focus.state!=NX_AF_OFF && cam.focus.state!=NX_AF_ERROR)
        focus_park=nx_gn5_focus_park(&cam.focus);
    if (s.votes) (void)nx_gn5_irq_close(&s);
    int cleanup=s.votes ? -EBUSY : nx_cam_bridge_stop(&cam.bridge);
    if (!cleanup && cam.pool) cleanup=nx_gn5_xnu_pool_close(&cam.pool);
    if (!cleanup) cleanup=releaseBoard();
    IOLog("[gn5] exit=%d cleanup=%d votes=%u fault=%d top=%x rx=%x path=%x bus=%x eot=%u focuspark=%d focus=%u\n",
          rc,cleanup,s.votes,s.last_fault,s.rdi.irq_top,s.rdi.irq_rx,s.rdi.irq_path,s.rdi.bus_irq,s.rdi.eot_errors,
          focus_park,(unsigned)cam.focus.state);
    Guard lock;
    diag.boardResult=rc;
    diag.cleanup=cleanup;
    diag.fault=s.last_fault;
    diag.irqTop=s.rdi.irq_top; diag.irqRx=s.rdi.irq_rx; diag.irqPath=s.rdi.irq_path;
    diag.irqDone=s.rdi.irq_done; diag.ifeFault=s.rdi.ife_fault; diag.busIrq=s.rdi.bus_irq;
    diag.consumed=s.rdi.consumed;
    for (unsigned i=0;i<12;++i) diag.csid[i]=s.rdi.dbg[i];
    cam.pinned=cleanup!=0;
    cam.failed=rc || cleanup;
    cam.active=false;
    IOLockWakeup(cam.lock,&cam.active,false);
}

void stopLocked()
{
    cam.stop=true;
    nx_gn5_irq_kick();
    while (cam.active) IOLockSleep(cam.lock,&cam.active,THREAD_UNINT);
    discard();
    releaseImageCache();
}

IOReturn command(uint32_t sel, IOExternalMethodArguments *a, IOUserClient *client)
{
    if (!a || a->scalarInputCount || a->scalarOutputCount || a->structureInputDescriptor ||
        a->structureOutputDescriptor) return kIOReturnBadArgument;
    unsigned in=sel==GN_TRACE ? sizeof(GNTrace) :
        sel==GN_SET_3A ? sizeof(GN3ASettings) :
        sel==GN_FOCUS ? sizeof(GNFocusCommand) :
        sel==NX_CAM_SEL_CONFIGURE_STREAM ? sizeof(NxCamStreamConfig) :
        sel==GN_GET_MAPPING || sel==NX_CAM_SEL_RELEASE_FRAME ? sizeof(NxCamFrameDesc) : 0;
    unsigned out=sel==NX_CAM_SEL_GET_INFO ? sizeof(NxCamDeviceInfo) :
        sel==GN_GET_MAPPING ? sizeof(GNMapping) :
        sel==NX_CAM_SEL_ACQUIRE_FRAME ? sizeof(NxCamFrameDesc) : 0;
    if (a->structureInputSize!=in || a->structureOutputSize!=out ||
        (in && !a->structureInput) || (out && !a->structureOutput)) return kIOReturnBadArgument;
    auto *b=&cam.bridge;
    if (sel==GN_TRACE) {
        static const char *const names[]={"loaded","factory","created","control","handler","start","delivered","error",
            "config","enable","trigger","photo","device-init","ports","port-result","probe","query","reject",
            "enter","return","attach","accepted","still-return","stop","preview-size","still-size",
            "preview-fmt","still-fmt","config-types","graph","graph-error","summary"};
        static_assert(sizeof(names)/sizeof(*names)==GN_STAGE_COUNT);
        GNTrace event;
        memcpy(&event,a->structureInput,sizeof event);
        if (event.stage>=GN_STAGE_COUNT) return kIOReturnBadArgument;
        if (event.stage==GN_SUMMARY) {
            for (const auto &g:diag.graph) if (g.ns)
                IOLog("[gn5] graph-snapshot stream=%u ns=%llu graph value=%d\n",g.stream,g.ns,g.result);
            if (diag.graphError.ns)
                IOLog("[gn5] graph-snapshot stream=%u ns=%llu graph-error value=%d\n",
                      diag.graphError.stream,diag.graphError.ns,diag.graphError.result);
            IOLog("[gn5] hardware=%u calls=%x failure=%u:%x active=%d vote=%x voteFail=%d:%d:%d sensor=%x dma=%u token=%u exit=%d cleanup=%d fault=%d\n",
                diag.session,diag.calls,diag.lastSelector,diag.lastFailure,cam.active,diag.vote,diag.voteStage,diag.voteStep,diag.voteError,
                diag.sensor,diag.frames,cam.token,diag.boardResult,diag.cleanup,diag.fault);
            IOLog("[gn5] rdi top=%x rx=%x path=%x done=%x ife=%x bus=%x consumed=%x\n",
                diag.irqTop,diag.irqRx,diag.irqPath,diag.irqDone,diag.ifeFault,diag.busIrq,diag.consumed);
            IOLog("[gn5] csid cap=%x unmap0=%x unmap1=%x short0=%x short1=%x long0=%x long1=%x ftr=%x cphy=%x pkts=%x ecc=%x crc=%x\n",
                diag.csid[0],diag.csid[1],diag.csid[2],diag.csid[3],diag.csid[4],diag.csid[5],
                diag.csid[6],diag.csid[7],diag.csid[8],diag.csid[9],diag.csid[10],diag.csid[11]);
            for (unsigned i=diag.events>48 ? diag.events-48 : 0;i<diag.events;i++) {
                const auto &h=diag.history[i%64];
                IOLog("[gn5] replay #%u stream=%u ns=%llu %s value=%d\n",i,h.stream,h.ns,names[h.stage],h.result);
            }
            return kIOReturnSuccess;
        }
        if (event.stage==GN_GRAPH && ((unsigned)event.result>>24)<sizeof(diag.graph)/sizeof(diag.graph[0]))
            diag.graph[(unsigned)event.result>>24]=event;
        if (event.stage==GN_GRAPH_ERROR && !diag.graphError.ns) diag.graphError=event;
        IOLog("[gn5] provider #%u stream=%u ns=%llu %s value=%d\n",diag.events,event.stream,event.ns,names[event.stage],event.result);
        diag.history[diag.events++%64]=event;
        return kIOReturnSuccess;
    }
    if (sel==NX_CAM_SEL_GET_INFO) {
        NxCamDeviceInfo info={};
        nx_cam_bridge_info(&info);
        info.sensor_count=1;
        info.max_width=8160;
        info.max_height=6120;
        memcpy(a->structureOutput,&info,sizeof info);
        return kIOReturnSuccess;
    }
    if (sel==NX_CAM_SEL_OPEN_SESSION) {
        if (cam.owner || cam.pinned) return kIOReturnBusy;
        if (nx_cam_bridge_open(b,nullptr)) return kIOReturnError;
        ++diag.session;
        diag.calls=diag.sensor=diag.vote=diag.frames=diag.lastSelector=diag.lastFailure=0;
        diag.irqTop=diag.irqRx=diag.irqPath=diag.irqDone=diag.ifeFault=diag.busIrq=diag.consumed=0;
        bzero(diag.csid,sizeof diag.csid);
        diag.boardResult=diag.cleanup=diag.fault=diag.voteStage=diag.voteStep=diag.voteError=0;
        cam.owner=client;
        cam.failed=false;
        return kIOReturnSuccess;
    }
    if (cam.owner!=client) return kIOReturnNotOpen;
    switch (sel) {
    case NX_CAM_SEL_CONFIGURE_STREAM: {
        NxCamStreamConfig c;
        memcpy(&c,a->structureInput,sizeof c);
        NxGn5Burst plan={};
        int mode=nx_gn5_stream_mode(c.width,c.height,c.fps);
        if (cam.active || cam.pinned || mode<0 ||
            nx_gn5_plan_stream((unsigned)mode,c.fps,mode==0?NX_GN5_FULL:NX_GN5_PREVIEW,800,32,&plan) ||
            memcmp(&c,&plan.stream,sizeof c) || nx_cam_bridge_configure(b,&c)) return kIOReturnBadArgument;
        return kIOReturnSuccess;
    }
    case NX_CAM_SEL_START_STREAM: {
        int mode=nx_gn5_stream_mode(b->config.width,b->config.height,b->config.fps);
        if (cam.active || cam.pinned || cam.image || mode<0 || nx_cam_bridge_start(b)) return kIOReturnBusy;
        cam.sawDma=false;
        cam.session={};
        cam.photo={};
        cam.focus={};
        cam.lens={};
        cam.haveFocus=false;
        cam.focusTried=false;
        cam.focusReady=false;
        cam.session.mode=(unsigned)mode;
        cam.session.bridge=b;
        cam.stop=cam.failed=false;
        cam.active=true;
        thread_t t=nullptr;
        if (kernel_thread_start(worker,nullptr,&t)!=KERN_SUCCESS) {
            cam.active=false;
            nx_cam_bridge_stop(b);
            return kIOReturnNoResources;
        }
        thread_deallocate(t);
        return kIOReturnSuccess;
    }
    case NX_CAM_SEL_ACQUIRE_FRAME:
        if (cam.failed) return kIOReturnIOError;
        if (!cam.image || cam.leased || cam.stop) return kIOReturnNotReady;
        cam.leased=true;
        memcpy(a->structureOutput,&cam.frame,out);
        return kIOReturnSuccess;
    case GN_GET_MAPPING:
    case NX_CAM_SEL_RELEASE_FRAME:
        if (!cam.leased || memcmp(a->structureInput,&cam.frame,in)) return kIOReturnBadArgument;
        if (sel==GN_GET_MAPPING) memcpy(a->structureOutput,&cam.mapping,out);
        else discard();
        return kIOReturnSuccess;
    case GN_SET_3A: {
        GN3ASettings s;
        if (a->structureInputSize < sizeof s) return kIOReturnBadArgument;
        memcpy(&s,a->structureInput,sizeof s);
        cam.pending3a=s;
        cam.have3a=true;
        nx_gn5_irq_kick();
        return kIOReturnSuccess;
    }
    case GN_FOCUS: {
        GNFocusCommand f;
        if (a->structureInputSize < sizeof f) return kIOReturnBadArgument;
        memcpy(&f,a->structureInput,sizeof f);
        cam.pendingFocus=f;
        cam.haveFocus=true;
        nx_gn5_irq_kick();
        return kIOReturnSuccess;
    }
    case NX_CAM_SEL_STOP_STREAM:
    case NX_CAM_SEL_CLOSE_SESSION:
        stopLocked();
        if (sel==NX_CAM_SEL_CLOSE_SESSION) {
            if (!cam.pinned) nx_cam_bridge_close(b);
            cam.owner=nullptr;
        }
        return cam.pinned ? kIOReturnIOError : kIOReturnSuccess;
    default: return kIOReturnUnsupported;
    }
}
}

class Nx729jGn5Client : public IOUserClient {
    OSDeclareDefaultStructors(Nx729jGn5Client)
    bool disconnected, busy;
public:
    bool initWithTask(task_t t, void *security, UInt32 type, OSDictionary *props) override {
        char name[17]={};
        proc_selfname(name,sizeof name);
        if (type || t!=current_task() || !task_get_platform_binary(t) || strcmp(name,"cameracaptured")) {
            IOLog("[gn5] client rejected type=%u current=%d platform=%d name=%s\n",
                  type,t==current_task(),task_get_platform_binary(t),name);
            return false;
        }
        disconnected=busy=false;
        IOLog("[gn5] capture host open\n");
        return IOUserClient::initWithTask(t,security,type,props);
    }
    IOReturn externalMethod(uint32_t sel,IOExternalMethodArguments *a,IOExternalMethodDispatch *,
                            OSObject *,void *) override {
        Guard lock;
        if (disconnected || busy) return kIOReturnBusy;
        busy=true;
        IOReturn result=command(sel,a,this);
        if (sel<GN_TRACE) {
            diag.calls|=1u<<sel;
            if (result && result!=kIOReturnNotReady && !diag.lastFailure) {
                diag.lastSelector=sel;
                diag.lastFailure=result;
            }
        }
        if (sel<=NX_CAM_SEL_STOP_STREAM || (result && result!=kIOReturnNotReady))
            IOLog("[gn5] selector=%u rc=%x\n",sel,result);
        busy=false;
        IOLockWakeup(cam.lock,&busy,false);
        return result;
    }
    IOReturn clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory) override {
        Guard lock;
        if (disconnected || cam.owner!=this || !cam.leased || type!=cam.mapping.type) return kIOReturnNotReady;
        cam.image->retain();
        *memory=cam.image;
        *options=kIOMapReadOnly;
        return kIOReturnSuccess;
    }
    IOReturn clientClose() override {
        {
            Guard lock;
            disconnected=true;
            while (busy) IOLockSleep(cam.lock,&busy,THREAD_UNINT);
            if (cam.owner==this) {
                stopLocked();
                if (!cam.pinned) nx_cam_bridge_close(&cam.bridge);
                cam.owner=nullptr;
            }
        }
        terminate();
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(Nx729jGn5Client, IOUserClient)

extern "C" void nx_gn5_commit(int mediacapture_visible)
{
    static volatile uint32_t committed;
    if (__atomic_exchange_n(&committed, 1u, __ATOMIC_ACQ_REL)) return;
    // Camera publication belongs to the provider mount, not to flashlight
    // readiness. PaganiTorch still has its own independent driver check.
    IOLog("[gn5] register request mediacapture=%d\n",mediacapture_visible ? 1 : 0);
    if (!mediacapture_visible)
        IOLog("[gn5] mediacapture overlay not visible; registering camera for diagnostics\n");
    void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        IOLog("[gn5] register failed: preModLoad\n");
        return;
    }
    gn5_init_classes();
    IOReturn loaded=OSMetaClass::postModLoad(handle);
    if (loaded!=kIOReturnSuccess) {
        IOLog("[gn5] register failed: postModLoad=%x\n",(unsigned)loaded);
        return;
    }
    cam.lock=IOLockAlloc();
    if (!cam.lock) {
        IOLog("[gn5] register failed: IOLockAlloc\n");
        return;
    }
    nx_cam_bridge_init(&cam.bridge);
    auto *home=IOService::getResourceService();
    if (!home) {
        IOLog("[gn5] register failed: no resource service\n");
        return;
    }
    auto *s=OSTypeAlloc(Nx729jGn5Camera);
    if (!s) {
        IOLog("[gn5] register failed: camera allocation\n");
        return;
    }
    if (!s->init()) {
        IOLog("[gn5] register failed: camera init\n");
        s->release();
        return;
    }
    if (!s->attach(home)) {
        IOLog("[gn5] register failed: attach\n");
        s->release();
        return;
    }
    bool props=s->setProperty("IOUserClientClass","Nx729jGn5Client") &&
               s->setProperty("NativeSandboxGrantProcess","cameracaptured");
    if (!props || !s->start(home)) {
        IOLog("[gn5] register failed: publish props/start\n");
        s->detach(home);
        s->release();
        return;
    }
    s->registerService();
    s->release();
    IOLog("[gn5] Nx729jGn5Camera published\n");
}
