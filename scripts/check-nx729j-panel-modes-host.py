#!/usr/bin/env python3
"""Host ASan/UBSan fixture for the NX729j RM692H0 60/120Hz mode switch.

Executes the actual production package/Nx729jPanelRefresh.cpp.inc body with
only the architecture barrier replaced, against a register model. Verifies that
both vendor PHY variants (0x0c live-observed and 0x0d magic) select their
matching 120Hz PHY table, and that unsafe/unknown baselines remain rejected with
the 60Hz fallback. No hardware access.
"""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
REFRESH = ROOT / 'package/Nx729jPanelRefresh.cpp.inc'
MODES = ROOT / 'package/Nx729jPanelModes.h'
PREPARE = ROOT / 'scripts/prepare-nx729j-panel-modes.py'

HARNESS = r'''
#include <cassert>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include "Nx729jPanelModes.h"
static uint32_t dsi[1024],intf[1024],phy[1024];
static uint64_t ticks;static unsigned actualHz=60;static bool mapFail=false,failNext=false,deny120=false;
static bool shortSampleDropsFrames=false, slowFallback=false;
static uint32_t payload[10];static unsigned payloadCount=0;
static uint32_t fifo[16];static unsigned fifoCount=0,oddPackets=0;static bool dmaPending=false;
struct IOMemoryMap {void *ptr;uintptr_t getVirtualAddress(){return reinterpret_cast<uintptr_t>(ptr);}};
struct IODeviceMemory {uint64_t address;static IODeviceMemory *withRange(uint64_t a,unsigned){return new IODeviceMemory{a};} IOMemoryMap*map(unsigned){return mapFail?nullptr:new IOMemoryMap{address==0xae36000?intf:phy};}};
#define OSSafeReleaseNULL(p) do {delete (p);(p)=nullptr;}while(0)
constexpr unsigned kIOMapAnywhere=0,kIOMapInhibitCache=0;
static void IOSleep(unsigned ms){
 ticks+=uint64_t(ms)*1000000;
 const uint32_t config=intf[0x2b4/4];
 if(!(config&0x80000000u))return;
 unsigned frames=actualHz*ms/1000/(config&65535u);
 if(shortSampleDropsFrames&&actualHz==120&&ms==250)frames-=3;
 if(slowFallback&&actualHz==60&&config==0x80000001u)frames/=2;
 intf[0xac/4]+=frames;
}
static void IODelay(unsigned us){ticks+=uint64_t(us)*1000;}
static uint64_t mach_absolute_time(){return ticks;}
static void absolutetime_to_nanoseconds(uint64_t a,uint64_t*b){*b=a;}
static bool PE_parse_boot_argn(const char*,unsigned*v,unsigned){*v=120;return true;}
static uint32_t rd(uint32_t at){if(at==0x110)assert(!dmaPending);return dsi[at/4];}
static void wr(uint32_t at,uint32_t v){
 if(at==0x110){dsi[at/4]=0;return;}
 dsi[at/4]=v;
 if(at==0x15c&&v==0x00030006u)fifoCount=0;
 if(at==0x17c){if(fifoCount<16)fifo[fifoCount]=v;++fifoCount;}
 if(at==0x4c){
  assert(v%4u==0u);const unsigned words=v/4u;assert(words>=1u&&words<=9u);
  // Vendor kickoff_fifo_command: odd command buffers carry one trailing zero DWORD.
  assert(fifoCount==words+(words&1u));
  if(words&1u){assert(fifo[fifoCount-1u]==0u);++oddPackets;}
 }
 if(at==0x17c&&payloadCount<10)payload[payloadCount++]=v;
 if(at==0x90){
  if(failNext){failNext=false;return;}
  dmaPending=true;
  if(payloadCount>=2){if((payload[1]&0xffff)==0x05bd&&!deny120)actualHz=120;if((payload[1]&0xffff)==0x00bd)actualHz=60;}
 }
 if(at==0x1ec&&v){
  if(dmaPending){dmaPending=false;dsi[0x110/4]=1;}
  fifoCount=0;payloadCount=0;
 }
}
extern "C" void boot_log_checkpoint(const char*) {}
#include "panel-host.inc"
static void reset(unsigned variant){
 memset(dsi,0,sizeof dsi);memset(intf,0,sizeof intf);memset(phy,0,sizeof phy);
 memset((void*)native_nx_panel_mode,0,sizeof native_nx_panel_mode);
 ticks=0;actualHz=60;nxPanelHz=60;mapFail=failNext=deny120=false;payloadCount=0;
 memset(fifo,0,sizeof fifo);fifoCount=0;oddPackets=0;dmaPending=false;
 shortSampleDropsFrames=slowFallback=false;
 dsi[1]=5;intf[0x284/4]=1;intf[0x2b4/4]=0x80000002;intf[0x288/4]=0x180081;
 for(unsigned i=0;i<14;++i)phy[(0xb4+i*4)/4]=nx_panel_phy_60[variant][i];
}
static void expect120(unsigned variant){
 reset(variant);nxPanelConfigure();
 assert(native_nx_panel_mode[0]==4&&native_legacy_refresh_hz()==120&&actualHz==120);
 assert(native_nx_panel_mode[1]==0&&native_nx_panel_mode[11]==0&&native_nx_panel_mode[26]==variant);
 assert(intf[0x2b4/4]==0x80000001);assert((intf[0x288/4]&0x7ffff)==64);
 assert(native_nx_panel_mode[5]==38); // exact 120Hz vendor packet count
 assert(oddPackets==11); // odd-DWORD packets each got one trailing zero pad DWORD
 for(unsigned i=0;i<14;++i)assert(phy[(0xb4+i*4)/4]==nx_panel_phy_120[variant][i]);
}
int main(){
 // Variant 0 is the ENTRY-106 live baseline (clk_post 0x0c) and variant 1 is
 // the magic node table (0x0d); both must program their own matching 120Hz PHY.
 expect120(0);
 expect120(1);
 // A stale firmware TPG_EN/FIFO state is reset instead of refusing the switch.
 reset(0);dsi[0x15c/4]=0x2;nxPanelConfigure();
 assert(native_nx_panel_mode[0]==4&&native_nx_panel_mode[1]==0&&native_nx_panel_mode[5]==38);
 // A low short-window estimate retries the measurement, not the DCS switch.
 reset(0);shortSampleDropsFrames=true;nxPanelConfigure();
 assert(native_nx_panel_mode[27]==108&&native_nx_panel_mode[3]==120);
 assert(native_nx_panel_mode[0]==4&&native_nx_panel_mode[5]==38&&native_legacy_refresh_hz()==120);
 // Already at 120Hz: no commands sent, refresh advertised as 120.
 reset(0);actualHz=120;payloadCount=0;nxPanelConfigure();
 assert(native_nx_panel_mode[0]==4&&native_nx_panel_mode[1]==0&&native_legacy_refresh_hz()==120);
 assert(native_nx_panel_mode[5]==0&&payloadCount==0);
 assert(intf[0x2b4/4]==0x80000001);
 // Unknown 60Hz baseline is rejected without touching PHY or sending packets.
 for(unsigned variant=0;variant<2;++variant){
  reset(variant);phy[0xb8/4]^=1;nxPanelConfigure();
  assert(native_nx_panel_mode[0]==1&&native_nx_panel_mode[1]==22);
  assert(native_legacy_refresh_hz()==60&&native_nx_panel_mode[5]==0);
  assert(native_nx_panel_mode[11]==2&&native_nx_panel_mode[26]==0xffffffffu);
  assert(phy[0xb8/4]==(nx_panel_phy_60[variant][1]^1));
 }
 // DMA timeout rolls the panel back to the original 60Hz commands and PHY table.
 for(unsigned variant=0;variant<2;++variant){
  reset(variant);failNext=true;nxPanelConfigure();
  assert(native_nx_panel_mode[0]==5&&native_nx_panel_mode[1]==110&&native_legacy_refresh_hz()==60&&actualHz==60);
   assert(intf[0x288/4]==0x180081&&intf[0x2b4/4]==0x80000001);
   assert(native_nx_panel_mode[28]==60);
  for(unsigned i=0;i<14;++i)assert(phy[(0xb4+i*4)/4]==nx_panel_phy_60[variant][i]);
 }
 // Cadence failure after a successful 120Hz command rolls back similarly.
 for(unsigned variant=0;variant<2;++variant){
  reset(variant);deny120=true;nxPanelConfigure();
   assert(native_nx_panel_mode[0]==5&&native_nx_panel_mode[1]==34&&native_legacy_refresh_hz()==60);
   assert(native_nx_panel_mode[28]==60&&intf[0x2b4/4]==0x80000001);
  for(unsigned i=0;i<14;++i)assert(phy[(0xb4+i*4)/4]==nx_panel_phy_60[variant][i]);
 }
 // Keep the original firmware divider if the full-rate fallback cannot qualify.
 reset(0);deny120=slowFallback=true;nxPanelConfigure();
 assert(native_nx_panel_mode[28]==28&&intf[0x2b4/4]==0x80000002);
 // Missing interface/PHY mapping keeps the safe fallback.
 reset(0);mapFail=true;nxPanelConfigure();
 assert(native_nx_panel_mode[1]==12&&native_legacy_refresh_hz()==60);
 puts("PASS: production NX panel mode switch, both vendor PHY variants (0x0c/0x0d), 120Hz qualification, rollback and fallback");
}
'''


def main():
    subprocess.run(['python3', str(PREPARE), '--check'], check=True)
    source = REFRESH.read_text()
    barrier = '__asm__ volatile("dsb sy":::"memory");'
    assert source.count(barrier) > 0
    replaced = source.replace(barrier, 'std::atomic_thread_fence(std::memory_order_seq_cst);')
    assert 'dsb sy' not in replaced
    for needle in ('NX_PANEL_PHY_VARIANTS', 'nx_panel_phy_60[v]', 'nx_panel_phy_120[variant][i]', 'native_nx_panel_mode[26]=', 'nxPanelSend(nx_panel_120', 'nxPanelSend(nx_panel_60', 'if(packets[i].words&1u)wr(0x17c,0);'):
        assert needle in source, needle
    trigger = source.index('wr(0x90,1);')
    reset = source.index('wr(0x15c,0);wr(0x1ec,1);IODelay(1);wr(0x1ec,0);', trigger)
    poll = source.index('rd(0x110)&1u', trigger)
    assert trigger < reset < poll
    assert 'for(unsigned us=0;us<200000;us+=10)' in source
    with tempfile.TemporaryDirectory(prefix='nx-panel-host-') as td:
        temp = Path(td)
        (temp / 'panel-host.inc').write_text('#include <atomic>\n' + replaced)
        (temp / 'Nx729jPanelModes.h').write_text(MODES.read_text())
        (temp / 'test.cpp').write_text(HARNESS)
        exe = temp / 'panel-mode'
        subprocess.run(['xcrun', 'clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1',
                        '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                        '-I', str(temp), '-I', str(REFRESH.parent),
                        str(temp / 'test.cpp'), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    main()
