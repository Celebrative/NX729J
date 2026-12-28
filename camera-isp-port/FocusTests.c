/* SPDX-License-Identifier: GPL-2.0-only */
#include "Nx729jGn5Focus.h"
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t words[6], count, status, fifo, rx, writes, reads, pos;
    unsigned fail, timeout, delay;
} Lens;

static uint32_t read_cci(void *ctx, uint64_t reg)
{
    Lens *m=ctx;
    switch (reg-0xac15000) {
    case 0x504: case 0x604: return 0;
    case 0xc0c: return m->status;
    case 0x21c: return m->fifo;
    case 0x218: assert(m->fifo); m->fifo=0; return m->rx;
    default: abort();
    }
}

static void write_cci(void *ctx, uint64_t reg, uint32_t val)
{
    Lens *m=ctx;
    switch (reg-0xac15000) {
    case 0xc08: m->status&=~val; break;
    case 0xc00: assert(val==1); break;
    case 0x510: case 0x610: assert(m->count<6); m->words[m->count++]=val; break;
    case 0x500: case 0x600: assert(val==m->count); break;
    case 8: {
        assert(m->words[1]==6 && m->words[m->count-2]==7);
        assert((m->words[m->count-1]&~0xf0u)==0x308);
        uint32_t cmd=m->words[2];
        if (val==8) {
            assert(m->count==6 && m->words[0]==0x501 && m->words[3]==0x2a);
            assert(cmd==(m->reads==0 ? 0x1a002b : 0x1c002b));
            m->rx=m->reads++ ? 0x200350 : 0x000150;
            m->fifo=1;
            m->status|=0x101000;
        } else {
            assert(val==4 && m->count==5 && m->words[0]==0xc1);
            const uint32_t init[]={0x020229,0x400629,0x7a0729};
            if (m->writes<3) assert(cmd==init[m->writes]);
            else {
                assert((cmd&0xffff)==0x0339);
                m->pos=((cmd>>16)&255)*256+(cmd>>24);
                assert(m->pos>=256 && m->pos<=800);
            }
            ++m->writes;
            if (!m->timeout) m->status|=m->fail ? 0x20000000 : 0x10000;
        }
        m->count=0;
        break;
    }
    default: abort();
    }
}
static void delay(void *ctx, unsigned us) { ((Lens *)ctx)->delay+=us; }
static void bus_delay(void *ctx, unsigned us)
{
    NxGn5LensCci *cci=ctx;
    delay(cci->io.ctx,us);
}

/* Two textured patches with distinct best-focus distances, plus a flat
 * background. Blur is modeled as loss of contrast in the fine stripes. */
static void patch(uint8_t *raw, const NxCamFrameDesc *d, unsigned x, unsigned pos, int target)
{
    int amplitude=200-abs((int)pos-target);
    if (amplitude<0) amplitude=0;
    for (unsigned y=1280;y<1780;++y) {
        uint8_t *g=raw+y*d->stride+(x-256)/4*5;
        for (unsigned i=0;i<128;++i,g+=5) {
            unsigned a=480+amplitude,b=480-amplitude;
            g[0]=g[1]=(uint8_t)(a>>2);
            g[2]=g[3]=(uint8_t)(b>>2);
            g[4]=(uint8_t)((a&3)*5+(b&3)*80);
        }
    }
}
static void scan(NxGn5Focus *f, NxCamFrameDesc *d, uint8_t *raw, unsigned x, int target)
{
    assert(!nx_gn5_focus_start(f,x,500,true,d->timestamp_ns));
    for (unsigned i=0;i<40 && f->state!=NX_AF_LOCKED && f->state!=NX_AF_NO_DETAIL;++i) {
        patch(raw,d,1020,f->position,379);
        patch(raw,d,3060,f->position,681);
        ++d->frame_id;
        d->timestamp_ns+=33333333;
        assert(!nx_gn5_focus_frame(f,d,raw,d->bytes));
        assert(nx_gn5_focus_frame(f,d,raw,d->bytes)==-ESTALE);
    }
    if (target) assert(f->state==NX_AF_LOCKED && abs((int)f->position-target)<=10);
    else assert(f->state==NX_AF_NO_DETAIL && f->position==f->previous);
}

void test_focus(void)
{
    Lens m={0};
    NxGn5LensCci cci={.io={&m,read_cci,write_cci},.delay_us=delay};
    NxGn5Bus bus={&cci,nx_gn5_lens_write,NULL,bus_delay};
    NxGn5Focus f={0};
    uint8_t bytes[4];
    assert(!nx_gn5_lens_eeprom(&cci,bytes) && !memcmp(bytes,"\x01\x00\x03\x20",4));
    assert(nx_gn5_focus_open(&f,bus,256,1024,12000)==-EINVAL && !m.writes);
    assert(!nx_gn5_focus_open(&f,bus,256,800,12000) && m.writes==4 && m.pos==256);
    assert(nx_gn5_focus_manual(&f,801)==-ERANGE && m.writes==4);
    assert(!nx_gn5_focus_manual(&f,501) && m.pos==501);
    NxCamFrameDesc d={.width=4080,.height=3060,.stride=5104,.bytes=5104*3060,.frame_id=1,.timestamp_ns=1};
    uint8_t *raw=calloc(1,d.bytes);
    assert(raw && nx_gn5_focus_frame(&f,&d,raw,d.bytes-1)==-EINVAL);
    scan(&f,&d,raw,250,379);
    memset(raw,0,d.bytes);
    for (unsigned i=0;i<4;++i) {
        ++d.frame_id; d.timestamp_ns+=33333333;
        assert(!nx_gn5_focus_frame(&f,&d,raw,d.bytes));
    }
    assert(f.state==NX_AF_COARSE);
    scan(&f,&d,raw,750,681);
    scan(&f,&d,raw,500,0);
    assert(!nx_gn5_focus_park(&f) && m.pos==256);
    m=(Lens){0};
    assert(!nx_gn5_focus_open(&f,bus,800,256,12000));
    scan(&f,&d,raw,750,681);
    m.fail=1;
    assert(nx_gn5_focus_manual(&f,611)==-EIO && f.state==NX_AF_ERROR && cci.fault);
    unsigned writes=m.writes;
    assert(nx_gn5_focus_manual(&f,612)<0 && m.writes==writes);
    m=(Lens){.timeout=1}; cci.fault=0; f=(NxGn5Focus){0};
    assert(nx_gn5_focus_open(&f,bus,256,800,12000)==-ETIMEDOUT && m.delay==7000);
    free(raw);
    puts("PASS DW9800: CCI commands, EEPROM reads, focus bounds, two RAW10 targets, reverse travel, low detail, refocus, park, NACK and timeout");
}
