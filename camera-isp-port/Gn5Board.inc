// SPDX-License-Identifier: GPL-2.0-only
// Reuse the board's probe up to (but excluding) its standalone test thread.
#include "Gn5ProbeCore.inc"
#include "QcomCamHw.h"
#include "Nx729jCameraResources.h"
#include "AppsSmmuLock.h"

namespace {
constexpr uint64_t phy2=NX729J_CAM_CSIPHY_BASE+2*NX729J_CAM_CSIPHY_STRIDE;
struct Window { uint64_t base; uint32_t size; Region mapping; };
struct Board {
    ProbeCtx sensor;
    Region smmu,cc,gcc,rsc,db,cpas;
    Window windows[4]={
        {phy2,NX729J_CAM_CSIPHY_SIZE,{}},
        {NX729J_CAM_CSID_TOP_BASE,NX729J_CAM_CSID_TOP_SIZE,{}},
        {NX729J_CAM_CSID_BASE,NX729J_CAM_CSID_SIZE,{}},
        {NX729J_CAM_IFE_BASE,NX729J_CAM_IFE_SIZE,{}}
    };
    struct Gate { uintptr_t base; uint32_t offset; } gates[32];
    unsigned count=0;
    uint32_t rails[2]={};
    bool titan=false,ife=false,pll0=false,pll3=false,online=false;
};
Board *hw;
int openPool();

uintptr_t address(uint64_t a)
{
    for (auto &w:hw->windows)
        if (!(a&3) && a>=w.base && a-w.base<=w.size-4) return w.mapping.va+(a-w.base);
    return 0;
}

uintptr_t baseFor(unsigned region)
{
    return region==QCOM_CAM_REG_GCC ? hw->gcc.va :
           region==QCOM_CAM_REG_APPS_RSC ? hw->rsc.va : hw->cc.va;
}
const QcomCamOps ops={
    nullptr,
    [](void *,uint32_t r,uint32_t off){ return rd32(baseFor(r),off); },
    [](void *,uint32_t r,uint32_t off,uint32_t v){ wr32(baseFor(r),off,v); },
    [](void *,uint32_t us){ IODelay(us); },
    [](void *,uint32_t ms){ IOSleep(ms); },
    nullptr,nullptr,
    [](void *){ return sm8550_apps_smmu_lock() ? 1 : 0; },
    [](void *){ sm8550_apps_smmu_unlock(); }
};

int rpmh(bool on,bool csi)
{
    auto send=[](uint32_t addr,uint32_t data){ return qcom_cam_rpmh_send_tcs(&ops,2,addr,data); };
    if (!on) {
        for (auto &r:hw->rails) if (r) {
            if (!send(r+4,0) || !send(r+8,0)) return -EIO;
            r=0;
        }
        return 0;
    }
    constexpr unsigned size=0x20000;
    auto *db=static_cast<uint8_t *>(IOMallocData(size));
    if (!db) return -ENOMEM;
    for (unsigned i=0;i<size;i+=4) {
        uint32_t word=rd32(hw->db.va,i);
        memcpy(db+i,&word,4);
    }
    // QcomCamHw.c shared fabric votes. Never apply Sheng's JN1/OV rail list
    // to NX729J: in particular ldom1 is GN5 DVDD at 920 mV.
    const char *names[]={"xo.lvl","mxc.lvl","mmcx.lvl","CN0","MM0","MM1","ldoe1","ldoe3"};
    // UniXNU/QcomCamera e84684d, QcomCamHw.c: CN0/MM1 are enable masks.
    const uint32_t bcm[][2]={{1,1},{0x200,0x200},{0,1}};
    int rc=0;
    for (unsigned i=csi?6:0;i<(csi?8u:6u);++i) {
        QcomCamRpmhRes r={};
        if (!qcom_cam_cmd_db_find(db,size,names[i],&r)) { rc=-ENODEV; break; }
        if (i<6) {
            uint32_t v=i<3 ? qcom_cam_arc_hlvl(&r,i?256:128) :
                (1u<<30)|(1u<<29)|(bcm[i-3][0]<<14)|bcm[i-3][1];
            if (!send(r.addr,v)) { rc=-EIO; break; }
        } else {
            hw->rails[i-6]=r.addr;
            if (!send(r.addr+8,7) || !send(r.addr,i==6?880:1200) || !send(r.addr+4,1)) {
                rc=-EIO;
                break;
            }
        }
    }
    IOFreeData(db,size);
    IOSleep(10);
    return rc;
}

bool gate(uint32_t off,bool gcc=false)
{
    uintptr_t base=gcc ? hw->gcc.va : hw->cc.va;
    if (!(rd32(base,off)&1)) {
        if (hw->count>=32) return false;
        hw->gates[hw->count++]={base,off};
    }
    if (!gcc) return branchOn(base,off);
    auto v=qcom_cam_enable_cbcr_hwcg(&ops,QCOM_CAM_REG_GCC,off);
    // QcomCamHw qcom_cam_hw_power_up only requires the enable bit on GCC
    // AHB; SM8550 HF_AXI/XO status bits may remain hardware-controlled.
    return (v&1)!=0;
}

bool waitBits(uintptr_t base,uint32_t off,uint32_t mask,uint32_t expected)
{
    for (unsigned i=0;i<2000;++i) {
        if ((rd32(base,off)&mask)==expected) return true;
        IODelay(5);
    }
    return false;
}

// cam_cpastop_v780_100.h: QACCEPTN and QDENY. The vendor erratum
// requires ICP clocks for this handshake, even with no ICP firmware.
bool channel(bool on)
{
    wr32(hw->cpas.va,0x5c,on?1:0);
    if (!waitBits(hw->cpas.va,0x60,3,on?1:0)) return false;
    hw->online=on;
    return true;
}

int clocks()
{
    uintptr_t cc=hw->cc.va;
    uintptr_t pll=cc+0x3000;
    uint32_t pll3=rd32(pll,0);
    hw->pll0=!(rd32(cc,0)&1);
    if (!(qcom_cam_enable_pll0_lucid_ole(&ops)>>31)) return -ETIMEDOUT;
    // IFE0 uses PLL3 EVEN, not Sheng's IFE_LITE PLL0 clock. Same Lucid
    // OLE sequence, SM8550 cam_cc_pll3_config (932 MHz / 2).
    if (!(pll3&1)) {
        wr32(pll,CAMCC_PLL_OPMODE,0);
        wr32(pll,CAMCC_PLL_L_VAL,0x44440030);
        wr32(pll,CAMCC_PLL_ALPHA_VAL,0x8aaa);
        wr32(pll,CAMCC_PLL_USER_CTL,0x400);
        wr32(pll,CAMCC_PLL_USER_CTL_U,5);
        wr32(pll,CAMCC_PLL_CONFIG_CTL,0x20485699);
        wr32(pll,CAMCC_PLL_CONFIG_CTL_U,0x00182261);
        wr32(pll,CAMCC_PLL_CONFIG_CTL_U1,0x82aa299c);
        wr32(pll,CAMCC_PLL_TEST_CTL_U,3);
        wr32(pll,CAMCC_PLL_TEST_CTL_U1,0x9000);
        wr32(pll,CAMCC_PLL_TEST_CTL_U2,0x34);
        wr32(pll,0,rd32(pll,0)|4);
        IODelay(10);
        wr32(pll,CAMCC_PLL_OPMODE,1);
        if (!waitBits(pll,0,1u<<31,1u<<31)) return -ETIMEDOUT;
        wr32(pll,CAMCC_PLL_USER_CTL,0x403);
        wr32(pll,0,rd32(pll,0)|1);
    } else if (!(pll3&(1u<<31))) return -ETIMEDOUT;
    if ((rd32(pll,CAMCC_PLL_L_VAL)&0xffff)!=0x30 ||
        (rd32(pll,CAMCC_PLL_ALPHA_VAL)&0xffff)!=0x8aaa) return -EBUSY;
    hw->pll3=true;
    const uint32_t roots[][3]={
        {CAMCC_XO_RCGR,0,1},{CAMCC_SLOW_AHB_RCGR,2,14},{CAMCC_FAST_AHB_RCGR,2,3},
        {CAMCC_CAMNOC_AXI_RCGR,2,3},{CAMCC_CPHY_RX_RCGR,1,5},{CAMCC_CSID_RCGR,1,5},
        {0x15bec,2,2},{0x137c4,3,1},{0x11018,6,1}
    };
    for (auto &r:roots) {
        if (!(rd32(cc,r[0])&1) && (rd32(cc,r[0]+4)&0x371f)==((r[1]<<8)|r[2])) continue;
        qcom_cam_rcg2_set(&ops,r[0],r[1],r[2],0,0);
        if ((rd32(cc,r[0])&1) || (rd32(cc,r[0]+4)&0x371f)!=((r[1]<<8)|r[2])) return -ETIMEDOUT;
    }
    const uint32_t shared[]={CAMCC_CORE_AHB_CBCR,CAMCC_CPAS_AHB_CBCR,CAMCC_CPAS_FAST_AHB_CBCR,
        CAMCC_CAMNOC_XO_CBCR,CAMCC_CAMNOC_DCD_XO_CBCR,CAMCC_CAMNOC_AXI_CBCR,0x138fc,0x138f0};
    for (auto off:shared) if (!gate(off)) return -ETIMEDOUT;
    hw->ife=true;
    if (!(rd32(cc,0x11008)&(1u<<16))) {
        wr32(cc,0x11004,rd32(cc,0x11004)&~1u);
        if (!waitBits(cc,0x11008,1u<<16,1u<<16)) return -ETIMEDOUT;
    }
    const uint32_t branches[]={0x1128c,0x11144,0x11150,CAMCC_CSID_CBCR,
                               CAMCC_CSID_CSIPHY_RX_CBCR,0x15d18,0x15d1c};
    for (auto off:branches) if (!gate(off)) return -ETIMEDOUT;
    return channel(true) ? 0 : -ETIMEDOUT;
}

int vote(void *,const Nx729jCamSessionPlan *,NxGn5Vote stage,int enable)
{
    if (enable && (unsigned)stage<32) { Guard lock; diag.vote|=1u<<(unsigned)stage; }
    if (!enable) {
        // QcomCamHw qcom_cam_hw_power_down_safe: on SM8550 never gate
        // GCC_CAM_HF_AXI/XO, collapse TITAN_TOP_GDSC or park active PLLs;
        // that can trigger a NoC reset. Keep the clock set for reuse.
        return 0;
    }
    int rc=0;
    auto fail=[&](int err,int step)->int {
        if (enable) { Guard lock; diag.voteStage=(int)stage+1; diag.voteStep=step; diag.voteError=err; }
        IOLog("[gn5] vote=%u step=%u rc=%d\n",(unsigned)stage,(unsigned)step,err);
        return err;
    };
    if (stage==NX_GN5_CPAS) {
        if ((rc=rpmh(true,false))) return fail(rc,1);
        uintptr_t gcc=hw->gcc.va,cc=hw->cc.va;
        if (rd32(gcc,SM8550_GCC_CAM_BCR)&1) {
            wr32(gcc,SM8550_GCC_CAM_BCR,rd32(gcc,SM8550_GCC_CAM_BCR)&~1u);
            IODelay(10);
        }
        const uint32_t gates[]={SM8550_GCC_CAM_AHB_CBCR,SM8550_GCC_CAM_XO_CBCR,
            SM8550_GCC_CAM_NRT_AHB_CBCR,SM8550_GCC_CAM_RT_AHB_CBCR,
            SM8550_GCC_CAM_HF_AXI_CBCR,SM8550_GCC_CAM_SF_AXI_CBCR};
        for (unsigned i=0;i<sizeof(gates)/sizeof(*gates);++i) if (!gate(gates[i],true)) return fail(-EIO,2+i);
        if (!gate(kCbcCriticalGdscClk)) return fail(-EIO,10);
        if (!gate(kCbcCriticalSleepClk)) return fail(-EIO,11);
        // Keep a warm-reset/previous-session GDSC and clock branches
        // reusable; clocks() detects the complete saved state and skips
        // reprogramming it.
        hw->titan=!(rd32(cc,kGdscTitanTop+4)&(1u<<16));
        if (!gdscOn(cc)) return fail(-ETIMEDOUT,15);
        if (enable && !(rc=openPool())) return 0;
        if (rc) return fail(rc,16);
    } else if (stage==NX_GN5_CSI_RAILS) { if ((rc=rpmh(true,true))) return fail(rc,1); }
    else if (stage==NX_GN5_CLOCKS) { if ((rc=clocks())) return fail(rc,1); }
    else {
        auto &p=hw->sensor;
        rc=powerUp(p,true);
        if (!rc) rc=cciStart(p);
        uint16_t id=0;
        if (!rc) rc=nx_gn5_probe(&cam.session.ops.bus,&id);
        { Guard lock; diag.sensor=id; }
        IOLog("[gn5] sensor=%04x cci=%08x rc=%d\n",id,p.cciState.version,rc);
        if (rc) { powerDown(p,10); return fail(rc,1); }
    }
    if (enable && rc) return fail(rc,1);
    IOLog("[gn5] vote=%u rc=0\n",(unsigned)stage);
    return 0;
}

int quiesce(void *)
{
    // RDI and WM are stopped by session drain. Reset the CSID780 path
    // and its downstream bus before accepting CAMNOC idle.
    uintptr_t csid=address(NX729J_CAM_CSID_BASE);
    wr32(csid,0x84,1);
    wr32(csid,0x14,1);
    if (!waitBits(csid,0x7c,1,0)) return -ETIMEDOUT;
    wr32(csid,0x0c,0x11);
    wr32(csid,0x10,5);
    if (!waitBits(csid,0x7c,1,1)) return -ETIMEDOUT;
    wr32(csid,0x84,1);
    wr32(csid,0x14,1);
    if (!channel(false)) return -EBUSY;
    return channel(true) ? 0 : -ETIMEDOUT;
}

int releaseBoard()
{
    if (!hw) return 0;
    auto &p=hw->sensor;
    if (p.clocks) {
        pinDrive(p.tlmmReset,pinCfg(0,kDrive6mA)|kCfgOutputEnable,false);
        IOSleep(1);
        if (!p.mclkWasOn) branchOff(p.camcc.va,kBranchMclk2);
    }
    // QcomCamHw qcom_cam_hw_power_down_safe: leave SM8550 camera GCC/NoC
    // clocks, PLLs and TITAN_TOP_GDSC alone. Gating HF_AXI/XO or collapsing
    // the GDSC here can cause a live MMNOC/NoC reset and system-wide stalls.
    hw->~Board();
    IOFreeType(hw,Board);
    hw=nullptr;
    return 0;
}

int openPool()
{
    if (cam.pool) return 0;
    // reachable only after the CPAS vote enabled the camera power/clocks.
    // Clear the session-run validation placeholder before dma_open.
    cam.session.count=0;
    int rc=nx_gn5_xnu_pool_open(&cam.pool,&cam.session,reinterpret_cast<void *>(hw->smmu.va));
    IOLog("[gn5] DMA mode=%u buffers=%u rc=%d\n",cam.session.mode,cam.session.count,rc);
    return rc ? rc : nx_gn5_xnu_pool_activate(cam.pool);
}

uint32_t lensRead(void *, uint64_t a)
{
    if (!hw || (a&3) || a<NX729J_CAM_CCI_BASE ||
        a-NX729J_CAM_CCI_BASE>=NX729J_CAM_CCI_SIZE-3) return ~0u;
    return rd32(hw->sensor.cci.va,(uint32_t)(a-NX729J_CAM_CCI_BASE));
}

void lensWrite(void *, uint64_t a, uint32_t v)
{
    if (!hw || (a&3) || a<NX729J_CAM_CCI_BASE ||
        a-NX729J_CAM_CCI_BASE>=NX729J_CAM_CCI_SIZE-3) return;
    wr32(hw->sensor.cci.va,(uint32_t)(a-NX729J_CAM_CCI_BASE),v);
}

void lensDelay(void *, uint32_t us)
{
    if (us>=1000) IOSleep((us+999)/1000);
    else IODelay(us);
}

int openFocus()
{
    cam.focusTried=true;
    cam.focusReady=false;
    cam.focus={};
    cam.lens={};
    if (!hw || !hw->sensor.cci.va) {
        IOLog("[gn5] focus init rc=-1 no CCI\n");
        return -EIO;
    }
    auto prepare=[&]() {
        cam.lens=(NxGn5LensCci){};
        cam.lens.io={nullptr,lensRead,lensWrite};
        cam.lens.delay_us=lensDelay;
        cam.lens.report[0]=hw->sensor.cciState.report_id[0]&15u;
        cam.lens.report[1]=hw->sensor.cciState.report_id[1]&15u;
        cam.focus.bus={&cam.lens,nx_gn5_lens_write,nullptr,lensDelay};
    };
    prepare();
    uint8_t ee[4]={0};
    int erc=nx_gn5_lens_eeprom(&cam.lens,ee);
    unsigned infinity=256,macro=800;
    if (!erc) {
        unsigned a=((unsigned)ee[0]<<8)|ee[1];
        unsigned b=((unsigned)ee[2]<<8)|ee[3];
        if (a<=1023 && b<=1023 && (a>b ? a-b : b-a)>=16) {infinity=a; macro=b;}
    }
    /* A failed EEPROM read leaves the lens transport faulted; retry the
     * actuator with the known GN5 endpoints only on a fresh CCI context. */
    if (erc) prepare();
    int rc=nx_gn5_focus_open(&cam.focus,cam.focus.bus,infinity,macro,12000);
    cam.focusReady=!rc;
    if (rc) cam.focus.state=NX_AF_OFF;
    IOLog("[gn5] focus init rc=%d eeprom=%d bytes=%02x%02x%02x%02x end=%u,%u state=%u pos=%u\n",
          rc,erc,ee[0],ee[1],ee[2],ee[3],infinity,macro,
          (unsigned)cam.focus.state,(unsigned)cam.focus.position);
    return rc;
}

int runBoard(NxGn5Session &s)
{
    auto *storage=IOMallocType(Board);
    if (!storage) return -ENOMEM;
    hw=new (storage) Board{};
    if (!mapRegion(SM8550_APPS_SMMU_BASE,SM8550_APPS_SMMU_SIZE,hw->smmu) ||
        !mapRegion(kCamccBase,kCamccSize,hw->cc) ||
        !mapRegion(SM8550_CAM_PA_GCC,SM8550_CAM_SZ_GCC,hw->gcc) ||
        !mapRegion(0x17a20000,0x10000,hw->rsc) || !mapRegion(0x81c60000,0x20000,hw->db) ||
        !mapRegion(NX729J_CAM_CPAS_BASE,NX729J_CAM_CPAS_SIZE,hw->cpas)) return -ENOMEM;
    for (auto &w:hw->windows) if (!mapRegion(w.base,w.size,w.mapping)) return -ENOMEM;
    s.ops.io={hw,[](void *,uint64_t a){ auto p=address(a); return p ? rd32(p,0) : ~0u; },
        [](void *,uint64_t a,uint32_t v){ auto p=address(a); if (p) wr32(p,0,v); }};
    s.ops.bus={&hw->sensor,busWrite,busRead,busDelay};
    s.ops.delay_us=busDelay;
    s.ops.vote=vote;
    s.ops.quiesce=quiesce;
    s.ops.dispatch=pump;
    // The generic session validates its pool count before the board votes;
    // the pool itself is opened during CPAS power-up, after clocks are live.
    s.count=s.bridge->config.buffer_count;
    return nx_gn5_irq_run(&s);
}
}
