/* SPDX-License-Identifier: GPL-2.0-only */
#include "Nx729jGn5Focus.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

/* NX729J module symbol 4, children 15561..15585. The module supplies
 * initialization and the DAC register, not a phase-detection algorithm. */
static int send(NxGn5Focus *f, const uint8_t *p, size_t n)
{
    int rc=f->bus.write(f->bus.ctx,0x18>>1,p,n);
    if (rc) f->state=NX_AF_ERROR;
    return rc;
}

static int move(NxGn5Focus *f, unsigned code)
{
    if (code>1023 || (code<f->infinity && code<f->macro) ||
        (code>f->infinity && code>f->macro)) return -ERANGE;
    if (code==f->position) return 0;
    const uint8_t data[]={3,(uint8_t)(code>>8),(uint8_t)code};
    int rc=send(f,data,sizeof data);
    if (!rc) f->position=(uint16_t)code;
    return rc;
}

int nx_gn5_focus_open(NxGn5Focus *f, NxGn5Bus bus, unsigned infinity, unsigned macro,
                      unsigned settle_us)
{
    if (!f || f->state!=NX_AF_OFF || !bus.write || !bus.delay_us || infinity>1023 ||
        macro>1023 || (macro>infinity ? macro-infinity : infinity-macro)<16 ||
        settle_us<1000 || settle_us>100000) return -EINVAL;
    *f=(NxGn5Focus){.bus=bus,.infinity=(uint16_t)infinity,.macro=(uint16_t)macro,
                    .position=UINT16_MAX,.settle_us=settle_us};
    static const uint8_t init[][2]={{2,2},{6,0x40},{7,0x7a}};
    bus.delay_us(bus.ctx,2000);
    for (unsigned i=0;i<3;++i) {
        int rc=send(f,init[i],2);
        if (rc) return rc;
    }
    f->state=NX_AF_MANUAL;
    return move(f,infinity);
}

int nx_gn5_focus_manual(NxGn5Focus *f, unsigned code)
{
    if (!f || f->state==NX_AF_OFF || f->state==NX_AF_ERROR) return -EINVAL;
    int rc=move(f,code);
    if (!rc) { f->continuous=0; f->state=NX_AF_MANUAL; }
    return rc;
}

int nx_gn5_focus_park(NxGn5Focus *f)
{
    if (!f || f->state==NX_AF_ERROR) return -EINVAL;
    if (f->state==NX_AF_OFF) return 0;
    /* No park table in this module. Return gradually to calibrated infinity
     * before the board drops VAF; do not assume DAC zero is a valid stop. */
    while (f->position!=f->infinity) {
        int delta=(int)f->infinity-f->position;
        int step=delta>64 ? 64 : delta < -64 ? -64 : delta;
        int rc=move(f,(unsigned)(f->position+step));
        if (rc) return rc;
        f->bus.delay_us(f->bus.ctx,1000);
    }
    f->bus.delay_us(f->bus.ctx,f->settle_us);
    f->state=NX_AF_OFF;
    return 0;
}

static int schedule(NxGn5Focus *f, unsigned code, uint64_t now)
{
    int rc=move(f,code);
    if (rc) return rc;
    f->after=now+(uint64_t)f->settle_us*1000;
    f->samples=0;
    return 0;
}

int nx_gn5_focus_start(NxGn5Focus *f, unsigned x, unsigned y, bool continuous, uint64_t now)
{
    if (!f || f->state==NX_AF_OFF || f->state==NX_AF_ERROR || x>1000 || y>1000 ||
        now<f->timestamp) return -EINVAL;
    f->x=x;
    f->y=y;
    f->continuous=continuous;
    f->previous=f->position;
    f->first=f->infinity;
    f->last=f->macro;
    f->state=NX_AF_COARSE;
    f->index=f->peak=f->weak=f->low_detail=0;
    f->floor=UINT32_MAX;
    f->best=f->position;
    return schedule(f,f->first,now);
}

static unsigned pixel(const uint8_t *row, unsigned x)
{
    const uint8_t *g=row+(x/4)*5;
    return ((unsigned)g[x&3]<<2)|((g[4]>>(2*(x&3)))&3);
}

/* Sample same-color green neighbors on the GRBG lattice. Normalize by
 * local brightness and suppress small differences and clipped pixels. */
static unsigned contrast(const NxGn5Focus *f, const NxCamFrameDesc *d, const uint8_t *p)
{
    unsigned cx=d->width*f->x/1000, cy=d->height*f->y/1000;
    unsigned half=d->width/16;
    if (cx<half) cx=half;
    if (cy<half) cy=half;
    if (cx>d->width-half) cx=d->width-half;
    if (cy>d->height-half) cy=d->height-half;
    unsigned total=0, valid=0;
    for (unsigned j=0;j<64;++j) {
        unsigned y=cy-half+j*(2*half-4)/64;
        const uint8_t *row=p+(size_t)y*d->stride;
        for (unsigned i=0;i<64;++i) {
            unsigned x=cx-half+i*(2*half-4)/64;
            x+=(x^y)&1;
            int a=(int)pixel(row,x), b=(int)pixel(row,x+2);
            int c=(int)pixel(row+2*d->stride,x);
            if (a<70 || b<70 || c<70 || a>1000 || b>1000 || c>1000) continue;
            int dx=a>b ? a-b : b-a, dy=a>c ? a-c : c-a;
            unsigned edge=(unsigned)((dx>8 ? dx-8 : 0)+(dy>8 ? dy-8 : 0));
            total+=edge*1024u/(unsigned)(a+b+c);
            ++valid;
        }
    }
    return valid<512 ? 0 : total/valid;
}

int nx_gn5_focus_frame(NxGn5Focus *f, const NxCamFrameDesc *d, const void *raw, size_t size)
{
    if (!f || !d || !raw || !d->frame_id || f->state==NX_AF_OFF || f->state==NX_AF_ERROR ||
        !((d->width==1920 && d->height==1080) ||
          (d->width==4080 && d->height==3060) || (d->width==8160 && d->height==6120)) ||
        d->stride<d->width*5/4 || (uint64_t)d->stride*d->height!=d->bytes || size<d->bytes)
        return -EINVAL;
    if (d->timestamp_ns<=f->timestamp || (f->last_frame &&
        (uint32_t)(d->frame_id-f->last_frame)>=0x80000000u) || d->frame_id==f->last_frame)
        return -ESTALE;
    f->timestamp=d->timestamp_ns;
    f->last_frame=d->frame_id;
    if (f->state==NX_AF_MANUAL || f->timestamp<f->after) return 0;
    if (f->state==NX_AF_LOCKED || f->state==NX_AF_NO_DETAIL) {
        if (!f->continuous) return 0;
        unsigned score=contrast(f,d,raw);
        bool lost=f->state==NX_AF_NO_DETAIL ? score>=12 : score*5<f->baseline*3;
        f->weak=lost ? f->weak+1 : 0;
        if (f->weak>=4) return nx_gn5_focus_start(f,f->x,f->y,true,f->timestamp);
        return 0;
    }
    /* Discard one in-flight frame after each move, even if the worker woke
     * late. Frame timestamps are completion times, not exposure starts. */
    if (!f->samples++) return 0;
    unsigned score=contrast(f,d,raw);
    if (f->state==NX_AF_SETTLING) {
        f->baseline=score;
        f->state=(f->low_detail || score<8 || score*2<f->peak) ? NX_AF_NO_DETAIL : NX_AF_LOCKED;
        return 0;
    }
    if (score>f->peak) { f->peak=score; f->best=f->position; }
    if (score<f->floor) f->floor=score;
    if (++f->index>8) {
        if (f->state==NX_AF_COARSE && f->peak>=8 && f->peak*5>f->floor*6) {
            unsigned lo=f->macro<f->infinity ? f->macro : f->infinity;
            unsigned hi=f->macro>f->infinity ? f->macro : f->infinity;
            unsigned radius=(hi-lo+7)/8;
            f->first=f->best-lo>radius ? f->best-radius : lo;
            f->last=hi-f->best>radius ? f->best+radius : hi;
            f->index=0;
            f->state=NX_AF_FINE;
        } else {
            f->low_detail=f->state==NX_AF_COARSE;
            f->state=NX_AF_SETTLING;
            return schedule(f,f->low_detail ? f->previous : f->best,f->timestamp);
        }
    }
    unsigned code=(f->first*(8-f->index)+f->last*f->index+4)/8;
    return schedule(f,code,f->timestamp);
}

int nx_gn5_focus_dispatch(NxGn5Focus *f, NxGn5Dma *dma)
{
    if (!f || !dma || !dma->session || !dma->session->ops.now_ns) return -EINVAL;
    NxCamFrameDesc frame;
    const void *pixels;
    int rc=nx_gn5_dma_acquire(dma,&frame,&pixels);
    if (rc) return rc==-EAGAIN ? 0 : rc;
    unsigned before=f->position;
    rc=nx_gn5_focus_frame(f,&frame,pixels,frame.bytes);
    if (before!=f->position) {
        NxGn5Platform *ops=&dma->session->ops;
        f->after=ops->now_ns(ops->io.ctx)+(uint64_t)f->settle_us*1000;
    }
    int release=nx_gn5_dma_release(dma,&frame);
    return release ? release : rc;
}
