#!/usr/bin/env python3
"""Bind original Sheng direct-display implementation to NX firmware-owned VIGs.

The resolved-tree copy retains the original fence/slot/latch implementation.
The shared GopFramebuffer checkout is never edited.
"""
from pathlib import Path
import hashlib,json,shutil,os
root=Path(__file__).resolve().parents[1]
link=root/'drivers/GopFramebuffer'
source=link.resolve()
out=root/'build/nx729j/GopFramebuffer'
if source==out.resolve():raise SystemExit('Resolve the original component tree before preparing NX display')
if out.exists():shutil.rmtree(out)
shutil.copytree(source,out,ignore=shutil.ignore_patterns('.git','build','__pycache__'))
p=out/'NativeLegacyDisplay.cpp';text=p.read_text();before=hashlib.sha256(text.encode()).hexdigest()
old='static constexpr uint32_t kVig[2]={0x4000,0x6000},kCtlFlush=0x15018,kBootIova=0xb8000000U,kBootStride=0x2fa0;'
new='static constexpr uint32_t kVig[2]={0x4000,0x6000},kCtlFlush=0x15018;\n    uint32_t kBootIova=0,kBootStride=0,nxPipeMask=0;'
assert text.count(old)==1;text=text.replace(old,new)
text='#include "Nx729jDisplayResources.h"\nextern "C" {volatile uint32_t native_nx_display[32];}\n'+text
device=Path(os.environ['UNIXNU_DEVICE'])
shutil.copyfile(device/'package/Nx729jDisplayResources.h',out/'Nx729jDisplayResources.h')
anchor="        if(memory)memory->release();\n"
insert="""        PE_Video nxVideo={};
        volatile uint32_t *nxMdp=mdpMap?reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress()):nullptr;
        native_nx_display[0]=1;
        if(!nxMdp||PE_current_console(&nxVideo)||nxVideo.v_width!=1116||nxVideo.v_height!=2480||nxVideo.v_depth!=32||nxVideo.v_rotate||
           uint64_t(nxVideo.v_baseAddr)>0xffffffffULL||nxVideo.v_baseAddr!=bootMapping->getPhysicalAddress()) {
            native_nx_display[0]=2;OSSafeReleaseNULL(mdpMap);return;
        }
        kBootIova=uint32_t(nxVideo.v_baseAddr);kBootStride=nxVideo.v_rowBytes;
        native_nx_display[2]=kBootIova;native_nx_display[3]=kBootStride;
        NxDisplayPipe nxPipes[2]={};
        for(unsigned i=0;i<2;++i) {
            uint32_t v=kVig[i];nxPipes[i]={nxMdp[v/4],nxMdp[(v+8)/4],nxMdp[(v+0x14)/4],nxMdp[(v+0x24)/4]};
            native_nx_display[4+i*4]=nxPipes[i].size;native_nx_display[5+i*4]=nxPipes[i].xy;
            native_nx_display[6+i*4]=nxPipes[i].address;native_nx_display[7+i*4]=nxPipes[i].stride;
        }
        native_nx_display[12]=nxMdp[0x15000/4];native_nx_display[13]=nxMdp[0x15004/4];
        nxPipeMask=nx_display_pipe_mask(kBootIova,kBootStride,native_nx_display[12],native_nx_display[13],nxPipes);
        native_nx_display[1]=nxPipeMask;
        if(!nxPipeMask){native_nx_display[0]=3;OSSafeReleaseNULL(mdpMap);return;}
        native_nx_display[0]=4;
        // NX's one DSI command interface: original logical MDP +0x35000.
        // Match the vendor autorefresh register ABI; leave PHY/PLL/DSC and
        // panel mode untouched. A repeat count >1 deliberately skips TEs.
        const uint32_t nxIntf=0x35000;
        native_nx_display[16]=nxMdp[(nxIntf+0x288)/4];
        native_nx_display[17]=nxMdp[(nxIntf+0x28c)/4];
        native_nx_display[18]=nxMdp[(nxIntf+0x298)/4];
        native_nx_display[19]=nxMdp[(nxIntf+0xac)/4];
        native_nx_display[20]=nxMdp[(nxIntf+0x2b4)/4];
        native_nx_display[23]=nxMdp[(nxIntf+0x284)/4];
        uint32_t nxRefresh=nx_display_autorefresh_every_te(native_nx_display[20]);
        unsigned nxHz=native_legacy_refresh_hz();
        if(nxHz>=60 && native_nx_display[23]==1 && nxRefresh!=native_nx_display[20]) {
            nxMdp[(nxIntf+0x2b4)/4]=nxRefresh;__asm__ volatile("dsb sy" ::: "memory");
            native_nx_display[22]=1;
        }
        native_nx_display[21]=nxMdp[(nxIntf+0x2b4)/4];
        if(native_nx_display[22] && native_nx_display[21]!=nxRefresh) {
            nxMdp[(nxIntf+0x2b4)/4]=native_nx_display[20];__asm__ volatile("dsb sy" ::: "memory");
            native_nx_display[22]=2;
        }
"""
assert text.count(anchor)==1;text=text.replace(anchor,anchor+insert)
oldloop='for(uint32_t vig:kVig){mdp[(vig+0x14)/4]=iova;mdp[(vig+0x24)/4]=effStride&0xffff;}'
newloop='for(unsigned i=0;i<2;++i)if(nxPipeMask&(1u<<i)){uint32_t vig=kVig[i];mdp[(vig+0x14)/4]=iova;mdp[(vig+0x24)/4]=effStride&0xffff;}'
assert text.count(oldloop)==1;text=text.replace(oldloop,newloop)
assert text.count('mdp[kCtlFlush/4]=0x3;')==1;text=text.replace('mdp[kCtlFlush/4]=0x3;','mdp[kCtlFlush/4]=nxPipeMask;')
assert text.count('pending=(flush&0x3)!=0;')==1;text=text.replace('pending=(flush&0x3)!=0;','pending=(flush&nxPipeMask)!=0;')

needle='        shownSlot=pendingSlot;pendingSlot=-1;'
assert text.count(needle)==1
text=text.replace(needle,needle+'\n        native_nx_display[24]=mdp[(0x35000+0x298)/4];\n        native_nx_display[25]=mdp[(0x35000+0xac)/4];\n        native_nx_display[26]=mdp[(0x35000+0x2b4)/4];')
p.write_text(text)
if not link.is_symlink():raise SystemExit('Refuse replacing a real shared component directory')
link.unlink();link.symlink_to(out)
report={'source':str(source),'source_sha256':before,'nx_source_sha256':hashlib.sha256(text.encode()).hexdigest(),
 'resources':{'vig':[0x4000,0x6000],'ctl_flush':0x15018,'pipe_flush_mask':'qualified active VIG0/1 mask','boot_address_stride':'firmware GOP, validated at runtime'},
 'unchanged':'Original GPU fence wait, slot ownership, mapping lifetime, latch/retire and ABI implementation'}
(root/'build/nx729j/display-resources.json').write_text(json.dumps(report,indent=2)+'\n')
print('NX firmware pipe resources bound to original direct-scanout implementation; runtime layout checks/fallback retained')
