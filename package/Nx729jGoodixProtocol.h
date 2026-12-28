// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J GT9916R wire layout from ztemt/NX729J, vendor_qcom_opensource,
// goodix_brl_spi.c / goodix_brl_hw.c. Byte readers avoid unaligned kernel loads.
#pragma once
#include <stdint.h>
#include <stddef.h>
struct NxGoodixInfo { uint32_t command, event, esd; uint16_t head, point; };
struct NxGoodixContacts { unsigned count; int id[10], x[10], y[10]; };
static inline uint16_t nxg16(const uint8_t *p) {return (uint16_t)(p[0] | (uint16_t)p[1]<<8);}
static inline uint32_t nxg32(const uint8_t *p) {return (uint32_t)nxg16(p) | (uint32_t)nxg16(p+2)<<16;}
static inline int nxgChecksum(const uint8_t *p, size_t n) {
    if(n<2) return -1;
    uint32_t sum=0; for(size_t i=0;i<n-2;++i) sum+=p[i];
    return (uint16_t)sum==nxg16(p+n-2)?0:-1;
}
static inline int nxgInfo(const uint8_t *p,size_t n,struct NxGoodixInfo *out) {
    if(n<34 || nxg16(p)!=n || nxgChecksum(p,n)) return -1;
    // 2-byte length, 16-byte version, 10-byte features, four channel counts.
    size_t at=32;
    for(unsigned i=0;i<5;++i) {
        if(at>=n-2) return -1;
        unsigned count=p[at++];
        if(count>16 || count*2>n-2-at) return -1;
        at+=count*2;
    }
    // misc is the vendor packed record: event address at +44, lengths +48/+50.
    if(n-2-at<114) return -1;
    out->command=nxg32(p+at);out->event=nxg32(p+at+44);
    out->head=nxg16(p+at+48);out->point=nxg16(p+at+50);
    out->esd=nxg32(p+at+110);
    return out->command && out->event && out->head==8 && out->point==8?0:-1;
}
static inline int nxgContacts(const uint8_t *p,size_t n,struct NxGoodixContacts *out) {
    if(n<8 || nxgChecksum(p,8)) return -1;
    if(!(p[0]&0x80)) return 1;
    unsigned count=p[2]&15;
    if(count>10 || (count && (n<10+8*count || nxgChecksum(p+8,8*count+2)))) return -1;
    out->count=0;
    unsigned seen=0;
    for(unsigned i=0;i<count;++i) {
        const uint8_t *q=p+8+8*i;unsigned id=q[0]>>4;
        // This board has fingers only; stylus data has a different packet size.
        if((q[0]&15)==1 || (q[0]&15)==3 || id>=10 || (seen&(1u<<id))) return -1;
        unsigned x=nxg16(q+2),y=nxg16(q+4);
        if(x>=17856 || y>=39680) return -1;
        seen|=1u<<id;out->id[i]=(int)id;
        // Original Sheng HID descriptor expects 30480 x 20320 units. Preserve its
        // descriptor/dispatch unchanged; map NX portrait raw 16x coordinates here.
        out->x[i]=(int)((uint64_t)x*30479/17855);
        out->y[i]=(int)((uint64_t)y*20319/39679);
    }
    out->count=count;return 0;
}
