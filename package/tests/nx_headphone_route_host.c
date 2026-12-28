// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for the NX729J headphone route plan (package/Nx729jHeadphoneRoute.h):
//   - RX SoundWire v2 master port register/value plans for HPH and CLSH in both banks;
//   - SoundWire frame-shape/bank-switch broadcast values and command packing;
//   - LPASS RX macro register read-modify-write sequence for AIF1 -> RX0/RX1 -> HPHL/HPHR.
// Values are checked against the vendor kalama/rx-macro layouts used by the kernel probe.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../Nx729jHeadphoneRoute.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

typedef struct { uint16_t reg; uint32_t value; } Write;

static unsigned port_plan(const NxWcdRxPort *p, uint8_t bank, bool enable, Write out[8]) {
    uint16_t regs[8];
    uint32_t vals[8];
    unsigned n = nx_swr_master_port_plan(p, bank, enable, regs, vals);
    CHECK(n > 0 && n <= 8);
    for (unsigned i = 0; i < n; ++i) out[i] = (Write){regs[i], vals[i]};
    return n;
}

static void expect_writes(const Write *got, unsigned n, const Write *want, unsigned wn, unsigned line) {
    if (n != wn) {fprintf(stderr, "line %u: %u writes, expected %u\n", line, n, wn); exit(1);}
    for (unsigned i = 0; i < n; ++i)
        if (got[i].reg != want[i].reg || got[i].value != want[i].value) {
            fprintf(stderr, "line %u: write %u got reg %x val %x, expected reg %x val %x\n", line, i,
                    got[i].reg, got[i].value, want[i].reg, want[i].value);
            exit(1);
        }
    ++checks;
}

static void test_soundwire(void) {
    const NxWcdRxPort *hph = &nx_wcd938x_rx_ports[0];
    const NxWcdRxPort *clsh = &nx_wcd938x_rx_ports[1];
    Write got[8];

    // HPH/EAR master port 1: 48 kHz stereo SI=3, off1/off2=0, lane 1, word length 1, 0xf0 HCTRL, no PCM stream.
    {
        const Write want0[5] = {
            {0x1124, 0x03000003}, {0x113C, 0}, {0x1128, 1}, {0x112C, 1}, {0x1134, 0xF0},
        };
        expect_writes(got, port_plan(hph, 0, true, got), want0, 5, __LINE__);
        const Write want1[5] = {
            {0x1164, 0x03000003}, {0x117C, 0}, {0x1168, 1}, {0x112C, 1}, {0x1174, 0xF0},
        };
        expect_writes(got, port_plan(hph, 1, true, got), want1, 5, __LINE__);
        const Write want_off[5] = {
            {0x1124, 0x00000003}, {0x113C, 0}, {0x1128, 1}, {0x112C, 1}, {0x1134, 0xF0},
        };
        expect_writes(got, port_plan(hph, 0, false, got), want_off, 5, __LINE__);
    }
    // HPH_CLH master port 2: SI=63, hstart=3/hstop=6 -> 0x63, lane 0, word length 7, block pack 0, PCM OUT 2 enabled.
    {
        const Write want0[7] = {
            {0x1224, 0x0300003F}, {0x123C, 0}, {0x1228, 0}, {0x122C, 7}, {0x1234, 0x63}, {0x1238, 0}, {0x1254, 3},
        };
        expect_writes(got, port_plan(clsh, 0, true, got), want0, 7, __LINE__);
        const Write want1[7] = {
            {0x1264, 0x0300003F}, {0x127C, 0}, {0x1268, 0}, {0x122C, 7}, {0x1274, 0x63}, {0x1278, 0}, {0x1254, 3},
        };
        expect_writes(got, port_plan(clsh, 1, true, got), want1, 7, __LINE__);
        const Write want_off[7] = {
            {0x1224, 0x0000003F}, {0x123C, 0}, {0x1228, 0}, {0x122C, 7}, {0x1234, 0x63}, {0x1238, 0}, {0x1254, 0},
        };
        expect_writes(got, port_plan(clsh, 0, false, got), want_off, 7, __LINE__);
    }

    // SoundWire v2 frame shape and bank select (vendor swrm_slvdev_datapath_control at 9.6 MHz).
    CHECK(nx_swr_frame_ctrl(true) == 0x0005000Fu);
    CHECK(nx_swr_frame_ctrl(false) == 0x002F0008u);
    CHECK((nx_swr_frame_ctrl(true) & 0xffu) == 0x0F);
    CHECK((nx_swr_frame_ctrl(false) & 0xffu) == 0x08);
    CHECK(NX_SWR_MCP_FRAME_CTRL_BANK(0) == 0x101Cu && NX_SWR_MCP_FRAME_CTRL_BANK(1) == 0x105Cu);
    CHECK(NX_SWR_SCP_FRAME_CTRL_BANK(0) == 0x0060u && NX_SWR_SCP_FRAME_CTRL_BANK(1) == 0x0070u);
    CHECK(NX_SWR_SCP_HOST_CLK_DIV2_CTL_BANK(0) == 0x00E0u && NX_SWR_SCP_HOST_CLK_DIV2_CTL_BANK(1) == 0x00F0u);
    CHECK(nx_swr_inactive_bank(1) == 0 && nx_swr_inactive_bank(0) == 1 && nx_swr_inactive_bank(0x2081) == 0);

    // Command FIFO word: register | id << 16 | device << 20 | data << 24 (swrPack).
    CHECK(nx_swr_pack(0x5a, 0x0f, 0x0f, 0x0060) == ((0x5au << 24) | (0x0fu << 20) | (0x0fu << 16) | 0x0060u));
    CHECK(nx_swr_pack(0xc0, 1, 7, 0x0122) == ((0xc0u << 24) | (1u << 20) | (7u << 16) | 0x0122u));
}

typedef struct { uint8_t regs[0x2000]; unsigned writes; } MacroRegs;

static void macro_rmw(MacroRegs *m, uint32_t reg, uint8_t mask, uint8_t value) {
    CHECK(reg < sizeof m->regs);
    m->regs[reg] = (uint8_t)((m->regs[reg] & (uint8_t)~mask) | (value & mask));
    ++m->writes;
}

/* Mirrors the sequence in Nx729jHeadphoneProbe.cpp.inc nxRxMacroPathConfigure(). */
static void apply_macro_path(MacroRegs *m) {
    for (unsigned n = 0; n < sizeof nx_rx_macro_common_ops / sizeof nx_rx_macro_common_ops[0]; ++n)
        macro_rmw(m, nx_rx_macro_common_ops[n].offset, nx_rx_macro_common_ops[n].mask, nx_rx_macro_common_ops[n].value);
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t base = NX_RX_MACRO_RX0_BASE + i * NX_RX_MACRO_RX_PATH_STRIDE;
        for (unsigned n = 0; n < sizeof nx_rx_macro_path_ops / sizeof nx_rx_macro_path_ops[0]; ++n)
            macro_rmw(m, base + nx_rx_macro_path_ops[n].offset, nx_rx_macro_path_ops[n].mask, nx_rx_macro_path_ops[n].value);
    }
    m->regs[NX_RX_MACRO_INT0_CFG0] = 0x05;
    m->regs[NX_RX_MACRO_INT0_CFG1] = 0x00;
    m->regs[NX_RX_MACRO_INT1_CFG0] = 0x06;
    m->regs[NX_RX_MACRO_INT1_CFG1] = 0x00;
    m->writes += 4;
}

static void test_rx_macro(void) {
    MacroRegs m;
    memset(&m, 0, sizeof m);
    // Seed vendor regmap defaults / sentinel bits to prove the masks preserve unrelated fields.
    m.regs[NX_RX_MACRO_TOP_HPHL_COMP_LUT] = 0x05;   // bit7 clear, bits2:0 must survive
    m.regs[NX_RX_MACRO_TOP_HPHR_COMP_LUT] = 0x0A;
    m.regs[NX_RX_MACRO_COMPANDER0_CTL7] = 0x20;     // LOHIFI clears 0x20
    m.regs[NX_RX_MACRO_COMPANDER1_CTL7] = 0x20;
    m.regs[NX_RX_MACRO_CLSH_CRC] = 0xFE;            // enable bit0
    m.regs[NX_RX_MACRO_CLSH_K1_MSB] = 0xAA;         // mask 0x0f -> 0, upper nibble survives
    m.regs[NX_RX_MACRO_CLSH_K1_LSB] = 0x11;         // full byte -> 0xc0
    m.regs[NX_RX_MACRO_CLSH_HPH_VPA] = 0x00;        // mask 0x3f -> 0x1c
    m.regs[NX_RX_MACRO_CLSH_DECAY] = 0xF8;          // mask 7 -> 0, upper bits survive
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t b = NX_RX_MACRO_RX0_BASE + i * NX_RX_MACRO_RX_PATH_STRIDE;
        m.regs[b + NX_RX_MACRO_PATH_CTL] = 0x04;    // vendor default rate field 48 kHz
        m.regs[b + NX_RX_MACRO_PATH_CFG0] = 0x00;
        m.regs[b + NX_RX_MACRO_PATH_CFG1] = 0x64;   // vendor default
        m.regs[b + NX_RX_MACRO_PATH_CFG2] = 0x8F;   // vendor default
        m.regs[b + NX_RX_MACRO_PATH_CFG3] = 0x00;   // mask 3 -> 3
        m.regs[b + NX_RX_MACRO_VOL_CTL] = 0x11;     // 0 dB (0x00)
        m.regs[b + NX_RX_MACRO_MIX_CTL] = 0x04;     // vendor default + mute bit
        m.regs[b + NX_RX_MACRO_PATH_SEC7] = 0x00;
        m.regs[b + NX_RX_MACRO_DSM_CTL] = 0x08;     // default 0x08, enable bit0 -> 0x09
    }
    m.regs[NX_RX_MACRO_INT0_CFG0] = 0xAA;
    m.regs[NX_RX_MACRO_INT1_CFG1] = 0x55;

    apply_macro_path(&m);

    CHECK(m.regs[NX_RX_MACRO_TOP_HPHL_COMP_LUT] == 0x85);
    CHECK(m.regs[NX_RX_MACRO_TOP_HPHR_COMP_LUT] == 0x8A);
    CHECK(m.regs[NX_RX_MACRO_COMPANDER0_CTL7] == 0x00);
    CHECK(m.regs[NX_RX_MACRO_COMPANDER1_CTL7] == 0x00);
    CHECK(m.regs[NX_RX_MACRO_CLSH_CRC] == 0xFF);
    CHECK(m.regs[NX_RX_MACRO_CLSH_K1_MSB] == 0xA0);
    CHECK(m.regs[NX_RX_MACRO_CLSH_K1_LSB] == 0xC0);
    CHECK(m.regs[NX_RX_MACRO_CLSH_HPH_VPA] == 0x1C);
    CHECK(m.regs[NX_RX_MACRO_CLSH_DECAY] == 0xF8);
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t b = NX_RX_MACRO_RX0_BASE + i * NX_RX_MACRO_RX_PATH_STRIDE;
        CHECK(m.regs[b + NX_RX_MACRO_PATH_CTL] == 0x34);   // 48 kHz, muted, clock on
        CHECK(m.regs[b + NX_RX_MACRO_PATH_CFG0] == 0x48);  // look-ahead delay + class-H path
        CHECK(m.regs[b + NX_RX_MACRO_PATH_CFG1] == 0x65);  // CLSH_DSM_OUT DEM (vendor plain-headphones path; mix2 clock bit4 stays clear)
        CHECK(m.regs[b + NX_RX_MACRO_PATH_CFG2] == 0x8F);  // interpolator clock (already set in default)
        CHECK(m.regs[b + NX_RX_MACRO_PATH_CFG3] == 0x03);  // droop for 48 kHz
        CHECK(m.regs[b + NX_RX_MACRO_VOL_CTL] == 0x00);
        CHECK(m.regs[b + NX_RX_MACRO_MIX_CTL] == 0x14);
        CHECK(m.regs[b + NX_RX_MACRO_PATH_SEC7] == 0x02);
        CHECK(m.regs[b + NX_RX_MACRO_DSM_CTL] == 0x09);
    }
    CHECK(m.regs[NX_RX_MACRO_INT0_CFG0] == 0x05 && m.regs[NX_RX_MACRO_INT0_CFG1] == 0x00);
    CHECK(m.regs[NX_RX_MACRO_INT1_CFG0] == 0x06 && m.regs[NX_RX_MACRO_INT1_CFG1] == 0x00);

    // Unmute clears bit 4 of PATH_CTL and MIX_CTL while leaving clocks/rate intact (vendor RX_MUTE event).
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t b = NX_RX_MACRO_RX0_BASE + i * NX_RX_MACRO_RX_PATH_STRIDE;
        m.regs[b + NX_RX_MACRO_PATH_CTL] &= (uint8_t)~0x10u;
        m.regs[b + NX_RX_MACRO_MIX_CTL] &= (uint8_t)~0x10u;
        CHECK(m.regs[b + NX_RX_MACRO_PATH_CTL] == 0x24);
        CHECK(m.regs[b + NX_RX_MACRO_MIX_CTL] == 0x04);
    }

    // The two interpolators have independent 0xc0-byte blocks: touching RX1 must not alias RX0.
    CHECK(m.regs[NX_RX_MACRO_RX0_BASE + NX_RX_MACRO_PATH_CFG0] == 0x48);
    CHECK(m.regs[NX_RX_MACRO_RX0_BASE + NX_RX_MACRO_RX_PATH_STRIDE + NX_RX_MACRO_PATH_CFG0] == 0x48);
    CHECK(NX_RX_MACRO_RX0_BASE + NX_RX_MACRO_RX_PATH_STRIDE + NX_RX_MACRO_DSM_CTL < sizeof m.regs);
}

int main(void) {
    test_soundwire();
    test_rx_macro();
    printf("nx_headphone_route_host: %u checks passed\n", checks);
    return 0;
}
