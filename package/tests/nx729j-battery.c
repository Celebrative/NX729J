// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "ShengBattmgr.h"
static unsigned rd(const unsigned char *p){return p[0]|(unsigned)p[1]<<8|(unsigned)p[2]<<16|(unsigned)p[3]<<24;}
static void wr(unsigned char *p,unsigned n){p[0]=n;p[1]=n>>8;p[2]=n>>16;p[3]=n>>24;}
int main(void){
 ShengBattmgr b;sheng_battmgr_init(&b);sheng_battmgr_refresh(&b,1);
 unsigned char q[24],a[24];unsigned reads=0,gotTemp=0,gotFull=0;
 while(sheng_battmgr_next(&b,q)){
  unsigned op=rd(q+8),prop=rd(q+16);assert(op==0x30||op==0x32);unsigned value=0;
  if(op==0x30){
   switch(prop){case 0:value=1;break;case 2:value=1;break;case 4:value=5700;break;case 7:value=8300000;break;
    case 9:value=(unsigned)-450000;break;case 12:value=3240;gotTemp++;break;
    case 14:value=3000000;break;case 15:value=275;break;case 16:value=6000000;break;case 17:value=5414000;gotFull++;break;
    case 19:value=600;break;case 20:value=3600;break;case 3:value=2;break;case 10:value=0;break;default:assert(0);}
  }else{switch(prop){case 0:value=1;break;case 1:value=5000000;break;case 3:value=450000;break;
    case 4:value=900000;break;case 5:value=500000;break;case 6:case 7:case 11:value=1;break;default:assert(0);}}
  memcpy(a,q,12);wr(a+12,prop);wr(a+16,value);wr(a+20,0);
  sheng_battmgr_receive(&b,a,sizeof a);assert(++reads<32);
 }
 ShengBatterySnapshot s;sheng_battmgr_snapshot(&b,&s);
 assert(gotTemp==1&&gotFull==1&&s.percent==57&&s.temperature==3240&&s.voltage_mv==8300&&s.current_ma==450);
 assert(s.charging&&s.external&&s.full_mah==5414&&s.design_mah==6000&&s.cycles==275);
 assert(!b.limit_due&&!b.limit_sets&&!b.limit_in_flight);
}
