/* SPDX-License-Identifier: GPL-2.0-only */
#include "Nx729jGn5Focus.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

/* GN5 probe's master-1 packet layout, with a one-byte DW9800 register
 * address. Vendor cam_cci_hwreg.h: only acknowledge our own queue bits. */
enum { START=8, CLEAR=0xc08, STATUS=0xc0c, ACK=0xc00, ERRORS=0x60ee6000,
       REPORT0=1<<16, REPORT1=1<<20, READ_DONE=1<<12 };
static uint32_t rd(NxGn5LensCci *c, unsigned off)
{ return c->io.read(c->io.ctx, NX729J_CAM_CCI_BASE+off); }
static void wr(NxGn5LensCci *c, unsigned off, uint32_t value)
{ c->io.write(c->io.ctx, NX729J_CAM_CCI_BASE+off, value); }

static int transaction(NxGn5LensCci *c, uint32_t *words, unsigned n, unsigned q)
{
    if (!c || !c->io.read || !c->io.write || !c->delay_us) return -EINVAL;
    if (c->fault) return -EIO;
    unsigned base=0x500+q*0x100, done=q ? REPORT1|READ_DONE : REPORT0;
    if (rd(c,0x504) || rd(c,0x604) || (q && rd(c,0x21c))) return -EBUSY;
    if (rd(c,STATUS)&ERRORS) { c->fault=1; return -EIO; }
    wr(c,CLEAR,done);
    wr(c,ACK,1);
    if (rd(c,STATUS)&done) { c->fault=1; return -EIO; }
    words[n-1]=0x308|((c->report[q]++&15u)<<4);
    for (unsigned i=0;i<n;++i) wr(c,base+0x10,words[i]);
    wr(c,base,n);
    wr(c,START,4u<<q);
    for (unsigned i=0;i<500;++i) {
        uint32_t status=rd(c,STATUS);
        if (status&ERRORS) { c->fault=status; return -EIO; }
        if ((status&done)==done) {
            wr(c,CLEAR,done);
            wr(c,ACK,1);
            return 0;
        }
        c->delay_us(c->io.ctx,10);
    }
    c->fault=1;
    return -ETIMEDOUT;
}

int nx_gn5_lens_write(void *ctx, uint8_t sid, const uint8_t *p, size_t n)
{
    if (!p || sid!=0x0c || !((n==2 && (p[0]==2 || p[0]==6 || p[0]==7)) ||
                             (n==3 && p[0]==3 && p[1]<4))) return -EINVAL;
    uint32_t packet=9u|((unsigned)n<<4);
    for (unsigned i=0;i<n;++i) packet|=(uint32_t)p[i]<<(8+8*i);
    uint32_t words[]={1u|((unsigned)sid<<4),6,packet,7,0};
    return transaction(ctx,words,5,0);
}

int nx_gn5_lens_eeprom(NxGn5LensCci *c, uint8_t raw[4])
{
    if (!raw) return -EINVAL;
    /* EEPROMDriverData: slave 0xa0, AF entries at 0x1a and 0x1c.
     * Read two bytes per transfer, as in the sensor ID probe. */
    uint8_t tmp[4];
    for (unsigned i=0;i<4;i+=2) {
        uint32_t words[]={0x501,6,0x2b|((0x1au+i)<<16),0x2a,7,0};
        int rc=transaction(c,words,6,1);
        if (rc) return rc;
        if (rd(c,0x21c)!=1) { c->fault=1; return -EIO; }
        uint32_t value=rd(c,0x218);
        tmp[i]=(uint8_t)(value>>8);
        tmp[i+1]=(uint8_t)(value>>16);
    }
    for (unsigned i=0;i<4;++i) raw[i]=tmp[i];
    return 0;
}
