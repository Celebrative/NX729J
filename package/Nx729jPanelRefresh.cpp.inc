// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX RM692H0 mode switch, using vendor DCS/PHY tables and live GOP handoff.
// Included before the brightness service starts: the command FIFO has one owner.
#include "Nx729jPanelModes.h"
#include "Nx729jDisplayResources.h"
extern "C" {volatile uint32_t native_nx_panel_mode[32];}
namespace {
unsigned nxPanelHz=60;
static int nxPanelSend(const NxPanelPacket *packets,unsigned count) {
 // Vendor reset_cmd_fifo: boot firmware may leave a previously used TPG FIFO.
 wr(0x15c,0);wr(0x1ec,1);IODelay(1);wr(0x1ec,0);
 for(unsigned i=0;i<count;++i) {
  uint32_t dma=rd(0x3c),trigger=rd(0x84),masks=rd(0x110)&0xaaaaaaaaU;
  wr(0x110,masks|1u);wr(0x84,(trigger&~7u)|4u);wr(0x15c,0x00030006u);
  for(unsigned n=0;n<packets[i].words;++n)wr(0x17c,packets[i].data[n]);
  // Vendor dsi_ctrl_hw_cmn_kickoff_fifo_command: the FIFO needs one extra
  // zero DWORD when the command buffer has an odd number of DWORDs.
  if(packets[i].words&1u)wr(0x17c,0);
  wr(0x3c,(dma&~((1u<<31)|(1u<<30)))|(1u<<28)|(1u<<26));
  wr(0x4c,packets[i].words*4);wr(0x90,1);
  // Vendor dsi_kickoff_msg_tx: reset the TPG FIFO right after the trigger,
  // before waiting up to DSI_CTRL_TX_TO_MS (200 ms) for CMD_DONE.
  wr(0x15c,0);wr(0x1ec,1);IODelay(1);wr(0x1ec,0);
  bool done=false;
  for(unsigned us=0;us<200000;us+=10){if(rd(0x110)&1u){done=true;break;}IODelay(10);}
  wr(0x110,masks|1u);wr(0x3c,dma);wr(0x84,trigger);
  if(!done)return -110;
  native_nx_panel_mode[5]=native_nx_panel_mode[5]+1;
  if(packets[i].delay)IOSleep(packets[i].delay);
 }
 return 0;
}
static uint32_t nxPanelRate(volatile uint32_t *intf,unsigned ms) {
 uint32_t first=intf[0xac/4];uint64_t began=mach_absolute_time();IOSleep(ms);
 uint32_t frames=intf[0xac/4]-first;uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-began,&ns);
 return ns?uint32_t(uint64_t(frames)*1000000000ULL/ns):0;
}
static bool nxPanelIs120(uint32_t hz) {
 return hz>=110&&hz<=130;
}
static void nxPanelConfigure() {
 unsigned requested=0;PE_parse_boot_argn("nx-panel-hz",&requested,sizeof requested);
 if(requested!=120)return;
 native_nx_panel_mode[0]=1;
 IODeviceMemory *im=IODeviceMemory::withRange(0xae36000,0x1000),*pm=IODeviceMemory::withRange(0xae95000,0x1000);
 IOMemoryMap *ii=im?im->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr,*pp=pm?pm->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
 OSSafeReleaseNULL(im);OSSafeReleaseNULL(pm);
 if(!ii||!pp){native_nx_panel_mode[1]=12;OSSafeReleaseNULL(ii);OSSafeReleaseNULL(pp);return;}
 auto *intf=reinterpret_cast<volatile uint32_t *>(ii->getVirtualAddress());auto *phy=reinterpret_cast<volatile uint32_t *>(pp->getVirtualAddress());
 const uint32_t autoOld=intf[0x2b4/4],tearOld=intf[0x288/4];
 uint32_t saved[14],phyMismatch=~0u;unsigned variant=0;bool phy60=false;
 for(unsigned i=0;i<14;++i){saved[i]=phy[(0xb4+i*4)/4];native_nx_panel_mode[12+i]=saved[i];}
 // NX vendor has two RM692H0 nodes whose 60/120 switch commands are identical
 // and whose PHY tables differ only in clk_post (0x0c vs 0x0d). Match the full
 // 14-word live baseline to one vendor table and select the matching 120Hz
 // table, so a single-byte variant difference cannot block the safe handoff.
 for(unsigned v=0;v<NX_PANEL_PHY_VARIANTS;++v){
  uint32_t mismatch=0;
  for(unsigned i=0;i<14;++i)if((saved[i]&255)!=nx_panel_phy_60[v][i])mismatch|=1u<<i;
  if(!mismatch){phy60=true;variant=v;phyMismatch=0;break;}
  if(__builtin_popcount(mismatch)<__builtin_popcount(phyMismatch)){phyMismatch=mismatch;variant=v;}
 }
 native_nx_panel_mode[11]=phyMismatch;native_nx_panel_mode[26]=phy60?variant:0xffffffffu;
 native_nx_panel_mode[6]=tearOld;native_nx_panel_mode[8]=autoOld;
 // The firmware hands over a running command-mode interface. No power/reset,
 // GOP geometry, DSC PPS, PLL or lane mapping changes are made here.
 if((rd(4)&5)!=5||intf[0x284/4]!=1||!(autoOld&0x80000000u)||(autoOld&65535u)<1||(autoOld&65535u)>4){native_nx_panel_mode[1]=19;goto finish;}
 if (&boot_log_checkpoint) boot_log_checkpoint("nx-oled: rate sample enter");
 native_nx_panel_mode[2]=nxPanelRate(intf,200)*(autoOld&65535u);
 if (&boot_log_checkpoint) boot_log_checkpoint("nx-oled: rate sample done");
 if(nxPanelIs120(native_nx_panel_mode[2])){
  intf[0x2b4/4]=nx_display_autorefresh_every_te(autoOld);
  __asm__ volatile("dsb sy":::"memory");
  nxPanelHz=120;native_nx_panel_mode[0]=4;goto finish;
 }
 if(native_nx_panel_mode[2]<50||native_nx_panel_mode[2]>70||!phy60){native_nx_panel_mode[1]=22;goto finish;}
 native_nx_panel_mode[0]=2;
 intf[0x2b4/4]=0;__asm__ volatile("dsb sy":::"memory");
 for(unsigned us=0;us<20000&&(rd(0x8)&4u);us+=20)IODelay(20);
 if(rd(0x8)&4u){native_nx_panel_mode[1]=16;intf[0x2b4/4]=autoOld;goto finish;}
 {
  if (&boot_log_checkpoint) boot_log_checkpoint("nx-oled: send 120 enter");
  int rc=nxPanelSend(nx_panel_120,sizeof(nx_panel_120)/sizeof(nx_panel_120[0]));
  if (&boot_log_checkpoint) boot_log_checkpoint("nx-oled: send 120 done");
  if(!rc){
   // Vendor dsi_phy_hw_v5_0 timing registers; identical transfer duration and
   // compressed active geometry retain the live link PLL at both rates.
   for(unsigned i=0;i<14;++i)phy[(0xb4+i*4)/4]=nx_panel_phy_120[variant][i];
   uint32_t count=tearOld&0x7ffffu;
   intf[0x288/4]=tearOld&~(1u<<19);__asm__ volatile("dsb sy":::"memory");
   intf[0x288/4]=(tearOld&~0x7ffffu)|(count/2u);
   intf[0x2b4/4]=0x80000001u;__asm__ volatile("dsb sy":::"memory");
    native_nx_panel_mode[0]=3;
    // Let the panel and autorefresh settle after the command-mode transition.
    // A borderline first sample merits a longer measurement, not another switch.
    IOSleep(50);
    uint32_t rate=nxPanelRate(intf,250);
    native_nx_panel_mode[27]=rate;
    if(!nxPanelIs120(rate))rate=nxPanelRate(intf,500);
    native_nx_panel_mode[3]=rate;
    if(nxPanelIs120(rate)){nxPanelHz=120;native_nx_panel_mode[0]=4;}
   else rc=-34;
  }
  if(rc){
   native_nx_panel_mode[1]=uint32_t(-rc);intf[0x2b4/4]=0;__asm__ volatile("dsb sy":::"memory");
   for(unsigned us=0;us<20000&&(rd(8)&4u);us+=20)IODelay(20);
   int rollback=nxPanelSend(nx_panel_60,sizeof(nx_panel_60)/sizeof(nx_panel_60[0]));
   for(unsigned i=0;i<14;++i)phy[(0xb4+i*4)/4]=saved[i];
    intf[0x288/4]=tearOld;intf[0x2b4/4]=autoOld;native_nx_panel_mode[0]=5;native_nx_panel_mode[10]=uint32_t(-rollback);
    __asm__ volatile("dsb sy":::"memory");
    const uint32_t everyTe=nx_display_autorefresh_every_te(autoOld);
    if(!rollback&&everyTe!=autoOld){
     intf[0x2b4/4]=everyTe;
     __asm__ volatile("dsb sy":::"memory");
     IOSleep(50);
     const uint32_t fallbackHz=nxPanelRate(intf,250);
     native_nx_panel_mode[28]=fallbackHz;
     if(fallbackHz<50||fallbackHz>70){
      intf[0x2b4/4]=autoOld;
      __asm__ volatile("dsb sy":::"memory");
     }
    }
  }
 }
finish:
 native_nx_panel_mode[4]=nxPanelHz;native_nx_panel_mode[7]=intf[0x288/4];native_nx_panel_mode[9]=intf[0x2b4/4];
 OSSafeReleaseNULL(ii);OSSafeReleaseNULL(pp);
}
}
// Original GopFramebuffer explicitly allows a board-specific physical mode.
extern "C" unsigned native_legacy_refresh_hz(void){return nxPanelHz;}
