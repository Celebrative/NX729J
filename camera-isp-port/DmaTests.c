/* SPDX-License-Identifier: GPL-2.0-only */
#include "Nx729jGn5Focus.h"
void test_focus(void);
void test_photo(void);
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t regs[0x100000/4];
static _Alignas(4096) uint64_t tables[272][512];
static unsigned used, wired, acquired, returned, installed, locked, refuse, ignore;
static unsigned granule;
static NxGn5Dma dma;
static NxGn5Session session;
static NxCamBridge bridge;
#define REG(x) regs[(x)/4]
#define CB 0x81000
#define BASE 0x10000000ull
static int lock(void *c) { assert(!locked); locked = 1; return 0; }
static void unlock(void *c) { assert(locked); locked = 0; }
static int handler(void *c, unsigned bank, bool on)
{
    assert(locked && bank == 1 && installed != on && !(REG(CB)&1));
    installed = on;
    return 0;
}
static uint32_t read32(void *c, uint32_t off) { assert(locked); return REG(off); }
static void write32(void *c, uint32_t off, uint32_t v)
{
    assert(locked);
    if (off == ignore) return;
    if ((off == 0x800 || off == 0x804) && v)
        assert(installed && (REG(CB)&1) && dma.mmu.count && REG(CB+4)==1);
    REG(off) = off == CB+0x58 ? REG(off) & ~v : v;
}
static int r32(void *c, size_t x, uint32_t *v) { *v = read32(c,x); return 0; }
static int w32(void *c, size_t x, uint32_t v) { write32(c,x,v); return 0; }
static int r64(void *c, size_t x, uint64_t *v) { memcpy(v,&REG(x),8); return 0; }
static int w64(void *c, size_t x, uint64_t v) { memcpy(&REG(x),&v,8); return 0; }
static int barrier(void *c) { return 0; }
static void *alloc(void *c, size_t n) { return malloc(n); }
static void drop(void *c, void *p, size_t n) { free(p); }
static int page(void *c, uint64_t *pa, volatile uint64_t **va)
{
    if ((refuse && used == refuse) || used == 272) return 1;
    *pa = BASE + 4096 * used;
    memset(tables[used],0,4096);
    *va = tables[used++];
    return 0;
}
static volatile uint64_t *find(void *c, uint64_t pa)
{
    return pa >= BASE && pa < BASE + used*4096 ? tables[(pa-BASE)/4096] : NULL;
}
static int overlap(void *c, uint64_t pa, uint64_t n)
{ return pa < BASE + used*4096 && pa+n > BASE; }
static int publish(void *c, volatile uint64_t *page, size_t n) { assert(n==4096); return 0; }
static void *frames[8];
static int wire(void *c, size_t n, void **handle, void **address)
{
    assert(!locked && !(n%16384));
    *handle = *address = frames[wired++] = malloc(n);
    assert(*handle);
    return 0;
}
static void unwire(void *c, void *handle)
{
    assert(!locked && !installed && !(REG(CB)&1) && wired);
    --wired;
    free(handle);
}
static uint64_t segment(void *c, void *handle, size_t off, size_t *n)
{
    unsigned i = 0;
    while (i < wired && frames[i] != handle) ++i;
    assert(i < wired);
    *n = granule;
    return 0x120000000ull + 0x10000000ull*i + off*2;
}
static void sync_buffer(void *c, void *address, size_t n, bool cpu)
{
    assert(n == dma.rounded);
    if (cpu) ++acquired; else ++returned;
}
static const NxGn5DmaOps ops = {
    NULL, lock, unlock, handler,
    {NULL,sizeof regs,r32,r64,w32,w64,barrier}, {NULL,read32,write32},
    {NULL,alloc,drop}, {NULL,page,find,overlap}, {NULL,publish},
    wire,unwire,segment,sync_buffer
};
static uint64_t walk(uint64_t va)
{
    uint64_t pa = dma.mmu.state.tables.root_physical;
    for (unsigned shift=30; shift>=12; shift-=9) {
        volatile uint64_t *t = find(NULL,pa);
        assert(t);
        uint64_t entry = t[(va>>shift)&511];
        if (!(entry&1)) return 0;
        assert((entry&3)==3);
        pa = entry & 0x0000fffffffff000ull;
    }
    return pa;
}
static unsigned wm;
static uint64_t now(void *ctx) { return 1000000; }
static uint32_t csid[1024];
static uint32_t rd(void *ctx,uint64_t reg)
{
    if (reg==0xac64574) return wm;
    return reg>=0xacb7000 ? csid[(reg-0xacb7000)/4] : 0;
}
static void wr(void *ctx,uint64_t reg,uint32_t v)
{
    if (reg>=0xacb7000) {
        unsigned off = reg-0xacb7000;
        csid[off/4]=v;
        if (off==0x84 || off==0x94 || off==0xa4 || off==0xf4) csid[(off-8)/4]&=~v;
    }
    if (reg==0xac64504 && !wm) wm=v;
}
static void capture(NxGn5Intent intent)
{
    NxGn5Burst plan;
    assert(!nx_gn5_plan(intent,100,32,&plan));
    session.mode=plan.mode;
    session.bridge=&bridge;
    nx_cam_bridge_init(&bridge);
    assert(!nx_cam_bridge_open(&bridge,&plan.stream) && !nx_cam_bridge_start(&bridge));
    used=acquired=returned=wm=0;
    assert(!nx_gn5_dma_open(&dma,&session,&ops));
    assert(REG(0x800)==0x80000800 && REG(0x804)==0x80000820 && returned==session.count);
    for (unsigned i=0;i<session.count;++i) {
        uint64_t va=session.pool[i].iova;
        for (size_t off=0;off<dma.rounded;off+=4096) {
            size_t n;
            uint64_t pa=segment(NULL,frames[i],off-off%granule,&n);
            assert(walk(va+off)==pa+off%granule);
        }
    }
    assert(!walk(session.pool[session.count-1].iova+dma.rounded));
    NxGn5Mmio io={NULL,rd,wr};
    assert(!nx_gn5_rdi_reset(&session.rdi,io,&bridge));
    csid[0x7c/4]=1;
    assert(nx_gn5_rdi_service(&session.rdi,0)==1);
    assert(!nx_gn5_rdi_stream(&session.rdi,plan.mode,session.pool,session.count));
    assert(wm==(session.pool[0].iova>>8));
    csid[0x8c/4]=1u<<14;
    assert(nx_gn5_rdi_service(&session.rdi,11)==2);
    NxCamFrameDesc frame;
    const void *pixels;
    assert(!nx_gn5_dma_acquire(&dma,&frame,&pixels) && pixels==frames[0] && acquired==1);
    nx_gn5_rdi_stop(&session.rdi);
    assert(nx_gn5_dma_close(&dma)==-EBUSY);
    assert(!nx_gn5_dma_release(&dma,&frame) && returned==session.count+1);
    assert(nx_gn5_dma_release(&dma,&frame)==-EINVAL && returned==session.count+1);
    assert(!nx_cam_bridge_submit_frame(&bridge,session.pool[1].iova,dma.bytes,12,NULL));
    session.ops.now_ns=now;
    NxGn5Focus f={.state=NX_AF_MANUAL};
    assert(!nx_gn5_focus_dispatch(&f,&dma) && acquired==2 && returned==session.count+2);
    assert(!nx_cam_bridge_submit_frame(&bridge,session.pool[1].iova,dma.bytes,13,NULL));
    dma.fault_status=2;
    assert(nx_gn5_dma_acquire(&dma,&frame,&pixels)==-EIO && !pixels && acquired==2);
    assert(!nx_cam_bridge_stop(&bridge));
    session.needs_idle=1;
    assert(nx_gn5_dma_close(&dma)==-EBUSY);
    session.needs_idle=0;
    assert(!nx_gn5_dma_close(&dma) && !wired && !installed && !REG(0x800) && !REG(0x804));
    assert(!nx_cam_bridge_start(&bridge));
    assert(REG(CB+4)==0x20 && !session.count);
    printf("PASS %ux%u, %u-byte physical runs, %u table pages, frame lease and bank reuse\n",
           plan.stream.width,plan.stream.height,granule,used);
}
int main(void)
{
    test_focus();
    test_photo();
    REG(0)=1<<10; REG(0x20)=0x48000040; REG(0x24)=0x60000050; REG(0x28)=0x1555;
    REG(CB+4)=0x20;
    granule=4096;
    capture(NX_GN5_STANDARD);
    granule=16384;
    capture(NX_GN5_FULL);
    for (unsigned i=0;i<100;++i) {
        used=0;
        assert(!nx_gn5_dma_open(&dma,&session,&ops) && dma.domain.bank==1);
        assert(!nx_gn5_dma_close(&dma) && !wired && !installed && !locked);
    }
    puts("PASS 100 full-size translated DMA reopen cycles");
    REG(0x800)=0x80200800;
    assert(nx_gn5_dma_open(&dma,&session,&ops)==-EBUSY && !wired && REG(0x800)==0x80200800);
    REG(0x800)=0;
    used=0; refuse=3;
    assert(nx_gn5_dma_open(&dma,&session,&ops)<0 && !wired && !installed && !REG(0x800));
    used=refuse=0; ignore=0x804;
    assert(nx_gn5_dma_open(&dma,&session,&ops)<0 && !wired && !installed && !REG(0x800));
    used=ignore=0;
    assert(!nx_gn5_dma_open(&dma,&session,&ops));
    ignore=0x804;
    assert(nx_gn5_dma_close(&dma)==-EIO && installed && wired && REG(CB)&1);
    ignore=0;
    REG(0x804)=0; /* model delayed completion of the invalidation */
    assert(!nx_gn5_dma_close(&dma) && !wired);
    puts("PASS masked SID conflict, allocation failure, partial route rollback, failed unroute retention");
}
