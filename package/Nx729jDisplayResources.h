// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
struct NxDisplayPipe {uint32_t size,xy,address,stride;};
// NX can split its single DSI panel across two layer mixers/VIG fetches.
// Keep the firmware's source rectangles; qualify their bounds against GOP.
static inline uint32_t nx_display_pipe_mask(uint32_t base,uint32_t stride,
 uint32_t layer0,uint32_t layer1,const NxDisplayPipe pipes[2]) {
 uint32_t mask=0;
 if(!base||stride<1116u*4u||stride>65535)return 0;
 for(unsigned i=0;i<2;++i){
  unsigned shift=i*3;
  if(!(((layer0|layer1)>>shift)&7))continue;
  const NxDisplayPipe &p=pipes[i];
  uint32_t w=p.size&65535,h=p.size>>16,x=p.xy&65535,y=p.xy>>16;
  if(p.address!=base||(p.stride&65535)!=stride||!w||!h||x>=1116||y>=2480||w>1116-x||h>2480-y)return 0;
  mask|=1u<<i;
 }
 return mask;
}

// Vendor sde_hw_intf_setup/get_autorefresh_config: bit31 enables the
// command-mode repeat engine; low16 is the number of TE periods per fetch.
// Keep disabled/unknown layouts unchanged. Request every TE, never skip TE.
static inline uint32_t nx_display_autorefresh_every_te(uint32_t value) {
 uint32_t count=value&65535u;
 return (value&0x80000000u)&&!(value&0x7fff0000u)&&count>=2&&count<=4 ? 0x80000001u : value;
}
