/* SPDX-License-Identifier: GPL-2.0-only */
#import <Foundation/Foundation.h>
#import "Nx729jGn5Output.h"
#include <assert.h>
#include <errno.h>

typedef struct { unsigned writes, held, fail, shutter, gain, vts; } Sensor;
static int write_sensor(void *ctx,uint8_t sid,const uint8_t *p,size_t n)
{
    Sensor *s=ctx;
    assert(sid==0x2d && n==4);
    unsigned reg=p[0]*256+p[1], value=p[2]*256+p[3];
    ++s->writes;
    if (reg==0x104) {
        assert(value==(s->held ? 0 : 256));
        s->held=!s->held;
    } else {
        assert(s->held);
        if (reg==s->fail) return -1;
        if (reg==0x202) s->shutter=value;
        else if (reg==0x204) s->gain=value;
        else if (reg==0x20e) assert(value==256);
        else { assert(reg==0x340 && (value==7128 || value==6484 || value==4376 || value==6504)); s->vts=value; }
    }
    return 0;
}
static int read_sensor(void *ctx,uint8_t sid,const uint8_t *a,size_t n,uint8_t *p,size_t size)
{ abort(); }

static void pack(uint8_t *p,unsigned a,unsigned b)
{
    p[0]=p[2]=a>>2;
    p[1]=p[3]=b>>2;
    p[4]=((a&3)|((b&3)<<2))*17;
}
static void scene(uint8_t *raw,const NxCamFrameDesc *d,unsigned r,unsigned g,unsigned b)
{
    for (unsigned x=0;x<d->width;x+=4) {
        pack(raw+x/4*5,g+64,r+64);
        pack(raw+d->stride+x/4*5,b+64,g+64);
    }
    for (unsigned y=2;y<d->height;y+=2) memcpy(raw+y*d->stride,raw,2*d->stride);
}
static NxGn5PhotoFrame sample(NxGn5Photo *p,NxCamFrameDesc *d,uint8_t *raw)
{
    NxGn5PhotoFrame out;
    unsigned n=0;
    do {
        d->timestamp_ns+=33333333;
        ++d->frame_id;
        assert(!nx_gn5_photo_frame(p,NULL,d,raw,d->bytes,&out));
        assert(++n<=9);
    } while (!out.settled);
    return out;
}

static void output_test(NxGn5PhotoFrame meta)
{
    uint8_t raw[80*48];
    NxCamFrameDesc d={.width=64,.height=48,.stride=80};
    scene(raw,&d,144,180,72);
    NxGn5Raw view={.raw=raw,.stride=80,.size=sizeof raw};
    __block int error=0, calls=0;
    NxGn5Output cb=^(CVPixelBufferRef pixel,CMTime time) {
        assert(CVPixelBufferGetIOSurface(pixel) && !CVPixelBufferLockBaseAddress(pixel,kCVPixelBufferLock_ReadOnly));
        const uint8_t *uv=CVPixelBufferGetBaseAddressOfPlane(pixel,1);
        uv+=12*CVPixelBufferGetBytesPerRowOfPlane(pixel,1)+32;
        error=abs(uv[0]-128)+abs(uv[1]-128);
        ++calls;
        CVPixelBufferUnlockBaseAddress(pixel,kCVPixelBufferLock_ReadOnly);
    };
    assert(!nx_gn5_deliver_photo(&view,&meta,1,64,48,kCMTimeZero,cb));
    int corrected=error;
    meta.red=2153; meta.blue=1662;
    assert(!nx_gn5_deliver_photo(&view,&meta,1,64,48,kCMTimeZero,cb));
    assert(corrected<error && corrected<10);
    meta.settled=false;
    assert(nx_gn5_deliver_photo(&view,&meta,1,64,48,kCMTimeZero,cb)<0 && calls==2);
}

static void highlight_test(unsigned r,unsigned g,unsigned b)
{
    uint8_t raw[80*48];
    NxCamFrameDesc d={.width=64,.height=48,.stride=80};
    scene(raw,&d,r,g,b);
    NxGn5Raw view={.raw=raw,.stride=80,.size=sizeof raw};
    NxGn5PhotoFrame meta={.frame_id=1,.lines=800,.gain32=32,
                          .red=2153,.blue=1662,.settled=true};
    __block int max_chroma=0,min_luma=255,calls=0;
    NxGn5Output cb=^(CVPixelBufferRef pixel,CMTime time){
        assert(CVPixelBufferGetIOSurface(pixel) && !CVPixelBufferLockBaseAddress(pixel,kCVPixelBufferLock_ReadOnly));
        const uint8_t *y=CVPixelBufferGetBaseAddressOfPlane(pixel,0);
        const uint8_t *uv=CVPixelBufferGetBaseAddressOfPlane(pixel,1);
        size_t ys=CVPixelBufferGetBytesPerRowOfPlane(pixel,0);
        size_t cs=CVPixelBufferGetBytesPerRowOfPlane(pixel,1);
        for (unsigned row=12;row<36;row+=2) {
            for (unsigned col=16;col<48;col+=2) {
                int chroma=abs((int)uv[(row/2)*cs+col]-128)+
                           abs((int)uv[(row/2)*cs+col+1]-128);
                if (chroma>max_chroma) max_chroma=chroma;
                int l=y[row*ys+col];
                if (l<min_luma) min_luma=l;
            }
        }
        ++calls;
        CVPixelBufferUnlockBaseAddress(pixel,kCVPixelBufferLock_ReadOnly);
    };
    assert(!nx_gn5_deliver_photo(&view,&meta,1,64,48,kCMTimeZero,cb));
    assert(calls==1 && max_chroma<=4 && min_luma>=170);
}

void test_photo(void)
{
    @autoreleasepool {
        Sensor sensor={0};
        NxGn5Bus bus={&sensor,write_sensor,read_sensor,NULL};
        NxGn5Photo p;
        NxGn5Settings s={.x=500,.y=500,.mains_hz=50};
        NxCamFrameDesc d={.width=4080,.height=3060,.stride=5104,.bytes=5104*3060};
        uint8_t *image=calloc(1,d.bytes);
        assert(image && !nx_gn5_photo_open(&p,bus,1,30,2,&s));
        assert(sensor.shutter==800 && sensor.gain==32 && !sensor.held);
        scene(image,&d,12,24,16);
        NxGn5PhotoFrame m=sample(&p,&d,image);
        assert(d.frame_id==3 && m.lines==800 && sensor.shutter==1600 && m.level==24);
        assert(nx_gn5_photo_frame(&p,NULL,&d,image,d.bytes,&m)==-ESTALE);
        assert(nx_gn5_photo_frame(&p,NULL,&d,image,d.bytes-1,&m)==-EINVAL);
        sample(&p,&d,image);
        assert(abs((int)sensor.shutter*10000-7128*3001)<=10000 && sensor.gain>32);
        s.mains_hz=60;
        assert(!nx_gn5_photo_settings(&p,&s));
        sample(&p,&d,image);
        assert(abs((int)sensor.shutter*12000-3*7128*3001)<=12000);
        scene(image,&d,959,959,959);
        unsigned prev=p.lines*p.gain32;
        m=sample(&p,&d,image);
        assert(m.clipped_per_mille==1000 && p.lines*p.gain32<prev);
        s=(NxGn5Settings){.lines=1200,.gain32=64};
        assert(!nx_gn5_photo_settings(&p,&s));
        scene(image,&d,144,180,72);
        for (unsigned i=0;i<18;++i) m=sample(&p,&d,image);
        assert(m.neutrals==3072 && abs((int)m.red-1280)<48 && abs((int)m.blue-2560)<48);
        output_test(m);
        /* Neutral highlights where raw green clips while red/blue have not,
         * and where every raw channel is clipped, must stay white rather
         * than turn magenta. */
        highlight_test(619,959,802);
        highlight_test(959,959,959);
        s=(NxGn5Settings){.ae_lock=true,.awb_lock=true};
        assert(!nx_gn5_photo_settings(&p,&s));
        scene(image,&d,60,180,168);
        unsigned writes=sensor.writes;
        NxGn5PhotoFrame locked=sample(&p,&d,image);
        assert(locked.red==m.red && locked.blue==m.blue && sensor.writes==writes);
        assert(!nx_gn5_photo_begin(&p,NX_GN5_ENHANCED));
        assert(nx_gn5_photo_settings(&p,&s)==-EBUSY && nx_gn5_photo_next(&p)==-EBUSY);
        unsigned expected[]={600,600,600,1200,2400};
        for (unsigned i=0;i<5;++i) {
            if (i) assert(!nx_gn5_photo_next(&p));
            m=sample(&p,&d,image);
            assert(m.lines==expected[i] && m.gain32==64 && m.red==locked.red && m.blue==locked.blue);
        }
        assert(!nx_gn5_photo_end(&p) && sensor.shutter==1200);
        s.ev_thirds=3;
        unsigned locked_product=p.lines*p.gain32;
        writes=sensor.writes;
        assert(!nx_gn5_photo_settings(&p,&s));
        assert(sensor.writes>writes &&
               p.lines*p.gain32>locked_product*19/10 &&
               p.lines*p.gain32<locked_product*21/10);
        writes=sensor.writes;
        scene(image,&d,20,40,20);
        m=sample(&p,&d,image);
        assert(sensor.writes==writes && m.lines==p.lines && m.gain32==p.gain32);
        s=(NxGn5Settings){.x=500,.y=500,.max_gain32=64,.max_lines=1200};
        assert(!nx_gn5_photo_settings(&p,&s));
        memset(image,0,d.bytes);
        sample(&p,&d,image);
        assert(p.limited && p.lines==1200 && p.gain32==64);
        s.lines=501; s.gain32=32;
        assert(nx_gn5_photo_settings(&p,&s)==-EINVAL);
        s.lines=500;
        sensor.fail=0x204;
        assert(nx_gn5_photo_settings(&p,&s)<0 && !sensor.held && p.fault);
        sensor.fail=0;
        s=(NxGn5Settings){.x=500,.y=500,.ev_thirds=3};
        assert(!nx_gn5_photo_open(&p,bus,1,30,1,&s));
        scene(image,&d,80,173,100);
        sample(&p,&d,image);
        assert(sensor.shutter==1600);
        /* Drive a closed loop with a linear scene, then start a focus sweep
         * under a changed light. Scanning must not change shutter or WB. */
        s.ev_thirds=0;
        assert(!nx_gn5_photo_settings(&p,&s));
        for (unsigned i=0;i<8;++i) {
            unsigned green=sensor.shutter*sensor.gain/1024;
            scene(image,&d,green/2,green,green*2/3);
            m=sample(&p,&d,image);
        }
        assert(m.level>=163 && m.level<=184 && !p.pending);
        NxGn5Focus af={.state=NX_AF_COARSE,.infinity=256,.macro=800,.position=256,
                       .first=256,.last=800,.bus=bus,.settle_us=12000};
        scene(image,&d,320,600,170);
        writes=sensor.writes;
        unsigned red=p.red, blue=p.blue;
        ++d.frame_id; d.timestamp_ns+=33333333;
        assert(!nx_gn5_photo_frame(&p,&af,&d,image,d.bytes,&m));
        assert(af.samples==1 && sensor.writes==writes && m.red==red && m.blue==blue);
        sample(&p,&d,image);
        assert(sensor.writes>writes && sensor.shutter<m.lines);
        assert(!nx_gn5_photo_open(&p,bus,0,24,1,&s));
        assert(nx_gn5_photo_frame(&p,NULL,&d,image,d.bytes,&m)==-EINVAL);
        free(image);
        d=(NxCamFrameDesc){.width=8160,.height=6120,.stride=10208,.bytes=10208*6120};
        image=calloc(1,d.bytes);
        assert(image);
        scene(image,&d,85,173,100);
        m=sample(&p,&d,image);
        assert(m.level==173 && m.lines==800 && m.neutrals==3072);
        assert(!nx_gn5_photo_begin(&p,NX_GN5_FULL));
        assert(sample(&p,&d,image).lines==800 && !nx_gn5_photo_end(&p));
        free(image);
        d=(NxCamFrameDesc){.width=1920,.height=1080,.stride=2400,.bytes=2400*1080};
        image=calloc(1,d.bytes);
        assert(image);
        s=(NxGn5Settings){.x=500,.y=500};
        assert(!nx_gn5_photo_open(&p,bus,4,60,1,&s));
        assert(sensor.vts==6504);
        scene(image,&d,85,173,100);
        m=sample(&p,&d,image);
        assert(m.level==173 && m.lines==800 && m.neutrals==3072);
        assert(!nx_gn5_photo_begin(&p,NX_GN5_STANDARD));
        assert(sample(&p,&d,image).lines==800 && !nx_gn5_photo_end(&p));
        assert(sensor.vts==6504);
        free(image);
        puts("PASS photo: both modes plus 1080p60, AE convergence, EV, 50/60 Hz, WB to IOSurface, AF hold, HDR restore and group rollback");
    }
}
