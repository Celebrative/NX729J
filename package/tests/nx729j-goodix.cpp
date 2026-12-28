#include <cassert>
#include <cstring>
#include "Nx729jGoodixProtocol.h"
#include "Nx729jTouchBoard.h"
static void sum(uint8_t *p,size_t n){unsigned s=0;for(size_t i=0;i<n-2;++i)s+=p[i];p[n-2]=s;p[n-1]=s>>8;}
static void u16(uint8_t *p,unsigned v){p[0]=v;p[1]=v>>8;}
static void u32(uint8_t *p,unsigned v){u16(p,v);u16(p+2,v>>16);}
int main(){
 // Fixed addresses from vendor pinctrl-kalama PINGROUP + the NX DT window.
 assert(TB_TLMM_BASE+tb_tlmm_ctl(24)==0x0f118000ULL);
 assert(TB_TLMM_BASE+tb_tlmm_io(25)==0x0f119004ULL);
 assert(TB_TLMM_BASE+tb_tlmm_ctl(44)==0x0f12c000ULL);
 assert(TB_TLMM_BASE+tb_tlmm_io(59)==0x0f13b004ULL);
 uint8_t p[90]={};NxGoodixContacts c={};p[0]=0x80;p[2]=2;sum(p,8);
 p[8]=0x20;u16(p+10,17855);u16(p+12,39679);p[16]=0x50;sum(p+8,18);
 assert(!nxgContacts(p,sizeof p,&c)&&c.count==2&&c.id[0]==2&&c.x[0]==30479&&c.y[0]==20319&&c.x[1]==0);
 p[16]=0x20;sum(p+8,18);assert(nxgContacts(p,sizeof p,&c)<0);
 p[16]=0x50;u16(p+12,39680);sum(p+8,18);assert(nxgContacts(p,sizeof p,&c)<0);
 p[2]=0;sum(p,8);assert(!nxgContacts(p,8,&c)&&c.count==0);
 p[6]++;assert(nxgContacts(p,sizeof p,&c)<0);
 uint8_t info[177]={};u16(info,177);info[32]=12;size_t misc=61;
 u32(info+misc,0x10174);u32(info+misc+44,0x10308);u16(info+misc+48,8);u16(info+misc+50,8);u32(info+misc+110,0x10170);sum(info,sizeof info);
 NxGoodixInfo out={};assert(!nxgInfo(info,sizeof info,&out)&&out.event==0x10308&&out.esd==0x10170);
 info[32]=255;sum(info,sizeof info);assert(nxgInfo(info,sizeof info,&out)<0);
 for(size_t n=0;n<177;++n)assert(nxgInfo(info,n,&out)<0);
}
