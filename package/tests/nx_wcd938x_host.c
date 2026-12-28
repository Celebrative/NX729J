// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for the portable WCD938x headphone path module (package/Nx729jWcd938x.c).
// Uses a mock register file seeded with the vendor wcd938x-regmap.c reset defaults
// and checks the init/enable/disable register end states, ordering, hook points,
// delays, stage codes, error propagation and RX SoundWire port plan/writes.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../Nx729jWcd938x.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

#define REG_BASE 0x3000u
#define REG_SPAN 0x1000u

typedef struct {
    char kind;        /* 'W', 'D', 'E' (rx_datapath_enable), 'X' (disable) */
    uint16_t reg;
    uint8_t value;
    uint32_t us;
} Event;

typedef struct {
    uint8_t regs[REG_SPAN];
    Event log[2048];
    unsigned events;
    unsigned writes;
    unsigned reads;
    unsigned fail_write_at;   /* 1-based write number to fail, 0 = never */
    unsigned fail_read_at;    /* 1-based read number to fail, 0 = never */
    uint64_t now_us;
    int hook_enable_calls, hook_disable_calls;
    int hook_enable_result, hook_disable_result;
} Mock;

static void set_default(Mock *m, uint16_t reg, uint8_t value)
{
    CHECK(reg >= REG_BASE && reg - REG_BASE < REG_SPAN);
    m->regs[reg - REG_BASE] = value;
}

static void mock_init(Mock *m)
{
    memset(m, 0, sizeof(*m));
    /* Relevant entries from wcd938x-regmap.c wcd938x_defaults[]. */
    set_default(m, 0x3009, 0x0c); /* ANA_HPH */
    set_default(m, 0x3029, 0x55); /* BIAS_VBG_FINE_ADJ */
    set_default(m, 0x306b, 0x1a); /* MICB1_TEST_CTL_1 */
    set_default(m, 0x306e, 0x1a); /* MICB2_TEST_CTL_1 */
    set_default(m, 0x3071, 0x1a); /* MICB3_TEST_CTL_1 */
    set_default(m, 0x3074, 0x1a); /* MICB4_TEST_CTL_1 */
    set_default(m, 0x308f, 0xfb); /* TX_3_4_TEST_BLK_EN2 */
    set_default(m, 0x3098, 0x3a); /* CLASSH_MODE_2 */
    set_default(m, 0x30a5, 0x0b); /* FLYBACK_VNEG_CTRL_1 */
    set_default(m, 0x30a8, 0x7f); /* FLYBACK_VNEG_CTRL_4 */
    set_default(m, 0x30af, 0xf0); /* FLYBACK_VNEGDAC_CTRL_2 */
    set_default(m, 0x30bf, 0x82); /* RX_BIAS_HPH_LOWPOWER */
    set_default(m, 0x30c7, 0xaa); /* RX_BIAS_FLYB_BUFF */
    set_default(m, 0x30d1, 0x46); /* HPH_PA_CTL1 */
    set_default(m, 0x30d3, 0x80); /* HPH_L_EN */
    set_default(m, 0x30d6, 0x80); /* HPH_R_EN */
    set_default(m, 0x30d9, 0x99); /* HPH_RDAC_CLK_CTL1 */
    set_default(m, 0x30dd, 0x68); /* HPH_REFBUFF_UHQA_CTL */
    set_default(m, 0x30de, 0x0e); /* HPH_REFBUFF_LP_CTL */
    set_default(m, 0x30e2, 0x19); /* HPH_SURGE_HPHLR_SURGE_EN */
    set_default(m, 0x3103, 0x16); /* SLEEP_CTL */
    set_default(m, 0x312a, 0x10); /* LDORXTX_CONFIG */
    set_default(m, 0x3132, 0x40); /* HPH_NEW_INT_RDAC_GAIN_CTL */
    set_default(m, 0x3133, 0x81); /* HPH_NEW_INT_RDAC_HD2_CTL_L */
    set_default(m, 0x3136, 0x81); /* HPH_NEW_INT_RDAC_HD2_CTL_R */
    set_default(m, 0x313a, 0xfe); /* HPH_NEW_INT_HPH_TIMER1 */
    set_default(m, 0x3140, 0x90); /* HPH_NEW_INT_RDAC_HD2_CTL_L_NEW */
    set_default(m, 0x3141, 0x90); /* HPH_NEW_INT_RDAC_HD2_CTL_R_NEW */
    set_default(m, 0x31df, 0x05); /* TXFE_ICTRL_STG2MAIN_ULP */
    set_default(m, 0x31e1, 0x13); /* TXFE_ICTRL_STG2CASC_ULP */
    set_default(m, 0x3409, 0xf0); /* DIGITAL_CDC_DIG_CLK_CTL */
    set_default(m, 0x340d, 0xfc); /* RX0_CTL */
    set_default(m, 0x340e, 0xfc); /* RX1_CTL */
    set_default(m, 0x340f, 0xfc); /* RX2_CTL */
    set_default(m, 0x345b, 0x04); /* DIGITAL_CDC_DMIC_CTL */
    set_default(m, 0x34ce, 0x00); /* DIGITAL_EFUSE_REG_30 */
    for (unsigned i = 0; i < 5; ++i)
        set_default(m, (uint16_t)(0x34d0 + i), 0x88); /* TX_REQ_FB_CTL_0..4 */
}

static void log_event(Mock *m, char kind, uint16_t reg, uint8_t value, uint32_t us)
{
    CHECK(m->events < sizeof(m->log) / sizeof(m->log[0]));
    m->log[m->events++] = (Event){kind, reg, value, us};
}

static int mock_write(void *ctx, uint16_t reg, uint8_t value)
{
    Mock *m = ctx;
    ++m->writes;
    if (m->fail_write_at && m->writes == m->fail_write_at)
        return -1;
    CHECK(reg >= REG_BASE && reg - REG_BASE < REG_SPAN);
    m->regs[reg - REG_BASE] = value;
    log_event(m, 'W', reg, value, 0);
    return 0;
}

static int mock_read(void *ctx, uint16_t reg, uint8_t *value)
{
    Mock *m = ctx;
    ++m->reads;
    if (m->fail_read_at && m->reads == m->fail_read_at)
        return -1;
    CHECK(reg >= REG_BASE && reg - REG_BASE < REG_SPAN);
    *value = m->regs[reg - REG_BASE];
    return 0;
}

static void mock_delay(void *ctx, uint32_t us)
{
    Mock *m = ctx;
    m->now_us += us;
    log_event(m, 'D', 0, 0, us);
}

static int mock_hook_enable(void *ctx)
{
    Mock *m = ctx;
    ++m->hook_enable_calls;
    log_event(m, 'E', 0, 0, 0);
    return m->hook_enable_result;
}

static int mock_hook_disable(void *ctx)
{
    Mock *m = ctx;
    ++m->hook_disable_calls;
    log_event(m, 'X', 0, 0, 0);
    return m->hook_disable_result;
}

static uint8_t reg(const Mock *m, uint16_t addr)
{
    CHECK(addr >= REG_BASE && addr - REG_BASE < REG_SPAN);
    return m->regs[addr - REG_BASE];
}

static NxWcdOps make_ops(Mock *m)
{
    NxWcdOps ops = {0};
    ops.write = mock_write;
    ops.read = mock_read;
    ops.delay_us = mock_delay;
    ops.ctx = m;
    ops.rx_datapath_enable = mock_hook_enable;
    ops.rx_datapath_disable = mock_hook_disable;
    return ops;
}

/* Sum of delays in the log at/after event start, optionally only matching us. */
static unsigned count_delay(const Mock *m, unsigned start, uint32_t us)
{
    unsigned n = 0;
    for (unsigned i = start; i < m->events; ++i)
        if (m->log[i].kind == 'D' && m->log[i].us == us)
            ++n;
    return n;
}

static int find_event(const Mock *m, unsigned start, char kind, uint16_t r, uint8_t v)
{
    for (unsigned i = start; i < m->events; ++i) {
        if (m->log[i].kind != kind)
            continue;
        if (kind == 'W' && (m->log[i].reg != r || m->log[i].value != v))
            continue;
        return (int)i;
    }
    return -1;
}

static void test_init(void)
{
    Mock m;
    NxWcdOps ops;
    NxWcdStage stage;

    mock_init(&m);
    ops = make_ops(&m);
    stage = (NxWcdStage)99;
    CHECK(nx_wcd938x_init_ex(&ops, &stage) == NX_WCD_OK);
    CHECK(stage == NX_WCD_STAGE_DONE);
    CHECK(reg(&m, 0x3103) == 0xd0); /* sleep bits + cleared efuse 0x0e */
    CHECK(reg(&m, 0x312a) == 0x00);
    CHECK(reg(&m, 0x3029) == 0x85);
    CHECK(reg(&m, 0x3001) == 0x80);
    CHECK(reg(&m, 0x3132) == 0x00);
    CHECK(reg(&m, 0x3140) == 0x95);
    CHECK(reg(&m, 0x3141) == 0x95);
    CHECK(reg(&m, 0x30dd) == 0xa8);
    CHECK(reg(&m, 0x345b) == 0x06);
    CHECK(reg(&m, 0x31e1) == 0x14);
    CHECK(reg(&m, 0x31df) == 0x08);
    CHECK(reg(&m, 0x34d0) == 0x55 && reg(&m, 0x34d1) == 0x44 && reg(&m, 0x34d2) == 0x11 &&
          reg(&m, 0x34d3) == 0x00 && reg(&m, 0x34d4) == 0x00);
    CHECK(reg(&m, 0x306b) == 0xfa && reg(&m, 0x306e) == 0xfa &&
          reg(&m, 0x3071) == 0xfa && reg(&m, 0x3074) == 0xfa);
    CHECK(reg(&m, 0x308f) == 0xfa);
    CHECK(reg(&m, 0x30e2) == 0xd9);
    CHECK(count_delay(&m, 0, 1000) == 2);
    CHECK(count_delay(&m, 0, 10000) == 1);
    CHECK(m.now_us == 12000);
    CHECK(m.hook_enable_calls == 0 && m.hook_disable_calls == 0);

    /* Efuse bits 2:0 feed SLEEP_CTL[3:1]. */
    mock_init(&m);
    set_default(&m, 0x34ce, 0x05);
    ops = make_ops(&m);
    CHECK(nx_wcd938x_init(&ops) == NX_WCD_OK);
    CHECK(reg(&m, 0x3103) == 0xda); /* 0xd0 | (5 << 1) */

    /* NULL ops / callbacks. */
    CHECK(nx_wcd938x_init((const NxWcdOps *)0) == NX_WCD_ERR_ARGUMENT);
    ops.write = 0;
    CHECK(nx_wcd938x_init(&ops) == NX_WCD_ERR_ARGUMENT);
    ops = make_ops(&m);
    ops.delay_us = 0;
    CHECK(nx_wcd938x_init(&ops) == NX_WCD_ERR_ARGUMENT);
}

static void test_enable_disable(void)
{
    Mock m;
    NxWcdOps ops;
    NxWcdStage stage;

    mock_init(&m);
    ops = make_ops(&m);
    CHECK(nx_wcd938x_init(&ops) == NX_WCD_OK);

    /* Unsupported format is rejected before any register write. */
    {
        unsigned w = m.writes;
        stage = (NxWcdStage)0;
        CHECK(nx_wcd938x_hp_enable_ex(&ops, 44100, 2, &stage) == NX_WCD_ERR_UNSUPPORTED);
        CHECK(stage == NX_WCD_STAGE_HP_VALIDATE && m.writes == w);
        CHECK(nx_wcd938x_hp_enable_ex(&ops, 48000, 1, &stage) == NX_WCD_ERR_UNSUPPORTED);
        CHECK(nx_wcd938x_hp_enable_ex(&ops, 48000, 2, (NxWcdStage *)0) == NX_WCD_OK);
        CHECK(m.hook_enable_calls == 1);
    }

    /* Re-run from clean state for final register checks. */
    mock_init(&m);
    ops = make_ops(&m);
    CHECK(nx_wcd938x_init(&ops) == NX_WCD_OK);
    const unsigned start = m.events;
    stage = (NxWcdStage)99;
    CHECK(nx_wcd938x_hp_enable_ex(&ops, 48000, 2, &stage) == NX_WCD_OK);
    CHECK(stage == NX_WCD_STAGE_DONE);
    CHECK(m.hook_enable_calls == 1 && m.hook_disable_calls == 0);

    /* Hook runs after RDAC/volume setup and before the first class-H write. */
    int hook_at = find_event(&m, start, 'E', 0, 0);
    int hph_l_vol = find_event(&m, start, 'W', 0x30d3, 0xb4);
    int classh_1c = find_event(&m, start, 'W', 0x3098, 0x1c);
    CHECK(hook_at > (int)start && hph_l_vol > (int)start && classh_1c > (int)start);
    CHECK(hook_at > hph_l_vol && hook_at < classh_1c);

    /* Class-AB LOHIFI + PA/clock final state. */
    CHECK(reg(&m, 0x3009) == 0xf4); /* ANA_HPH: class mode 0x04 + both PA/PDM/PA-en bits */
    CHECK(reg(&m, 0x3008) == 0xcf); /* ANA_RX_SUPPLIES: rx clk, Class-AB mode, flyback, buck, HIFI */
    CHECK(reg(&m, 0x3098) == 0x3a);
    CHECK(reg(&m, 0x3099) == 0x02); /* CLS_AB_LOHIFI keeps CLASSH_MODE_3 bit 1 */
    CHECK(reg(&m, 0x30a8) == 0x8f);
    CHECK(reg(&m, 0x30af) == 0xf0);
    CHECK(reg(&m, 0x30a5) == 0xeb);
    CHECK(reg(&m, 0x30c7) == 0xaa);
    CHECK(reg(&m, 0x3465) == 0x03 && reg(&m, 0x3466) == 0x03);
    CHECK(reg(&m, 0x313a) == 0xfe); /* bit 1 already set in default */
    CHECK(reg(&m, 0x3409) == 0xf3);
    CHECK(reg(&m, 0x3408) == 0x03);
    CHECK(reg(&m, 0x344e) == 0x0c);
    CHECK(reg(&m, 0x30d9) == 0x19);
    CHECK(reg(&m, 0x3133) == 0x82 && reg(&m, 0x3136) == 0x82);
    CHECK(reg(&m, 0x3414) == 0x00);
    CHECK(reg(&m, 0x30d3) == 0xb4 && reg(&m, 0x30d6) == 0xb4);
    CHECK(reg(&m, 0x340d) == 0xbc && reg(&m, 0x340e) == 0xbc && reg(&m, 0x340f) == 0xbc);
    CHECK(reg(&m, 0x3128) == 0x10);
    CHECK(reg(&m, 0x30de) == 0x0e); /* Class-AB skips all LOHIFI reference buffer writes */
    CHECK(reg(&m, 0x30bf) == 0xc2 && reg(&m, 0x30d1) == 0x42 && reg(&m, 0x3138) == 0x20);

    /* Both PGA PRE_PMUs run before the coalesced ANA_HPH bits 7:6 write;
     * Class-AB mode is selected in POST after the single shared 20 ms delay. */
    int right_pre = find_event(&m, start, 'W', 0x3466, 0x03);
    int both_pa_bits = find_event(&m, start, 'W', 0x3009, 0xf4);
    int ab_mode = find_event(&m, start, 'W', 0x3008, 0xcf);
    CHECK(right_pre > 0 && both_pa_bits > right_pre && ab_mode > both_pa_bits);

    /* Required delays: class-H flyback/buck, two 100 us PRE delays and one
     * shared 20 ms PA settle (the vendor HPH_PA_DELAY bit is cleared by HPHL POST). */
    CHECK(count_delay(&m, start, 20000) == 1);
    CHECK(count_delay(&m, start, 100) == 5);
    CHECK(count_delay(&m, start, 500) == 3);

    /* Power-down returns the path registers to the vendor inactive state. */
    const unsigned dstart = m.events;
    stage = (NxWcdStage)99;
    CHECK(nx_wcd938x_hp_disable_ex(&ops, &stage) == NX_WCD_OK);
    CHECK(stage == NX_WCD_STAGE_DONE);
    CHECK(m.hook_disable_calls == 1);
    int disable_hook = find_event(&m, dstart, 'X', 0, 0);
    int last_write = -1;
    for (unsigned i = dstart; i < m.events; ++i)
        if (m.log[i].kind == 'W') last_write = (int)i;
    CHECK(disable_hook > last_write);
    CHECK(reg(&m, 0x3009) == 0x00);
    CHECK(reg(&m, 0x3008) == 0x02); /* vendor teardown leaves Class-AB regulator bit 1 */
    CHECK(reg(&m, 0x3098) == 0x3a && reg(&m, 0x3099) == 0x02);
    CHECK(reg(&m, 0x30a8) == 0x7f && reg(&m, 0x30af) == 0xf0);
    CHECK(reg(&m, 0x3465) == 0x00 && reg(&m, 0x3466) == 0x00);
    CHECK(reg(&m, 0x3136) == 0x81 && reg(&m, 0x3133) == 0x82); /* vendor R quirk */
    CHECK(reg(&m, 0x3409) == 0xf0 && reg(&m, 0x3408) == 0x00);
    CHECK(count_delay(&m, dstart, 20000) == 3);
    CHECK(count_delay(&m, dstart, 21000) == 1);

    /* Volume setter preserves bit 5 / upper bits. */
    CHECK(nx_wcd938x_set_hp_volume(&ops, 3, 7) == NX_WCD_OK);
    CHECK(reg(&m, 0x30d3) == (0xb4 & ~0x1f) + 3);
    CHECK(reg(&m, 0x30d6) == (0xb4 & ~0x1f) + 7);
    CHECK(nx_wcd938x_set_hp_volume(&ops, 21, 0) == NX_WCD_ERR_ARGUMENT);
    CHECK(nx_wcd938x_set_hp_volume(&ops, 0, 21) == NX_WCD_ERR_ARGUMENT);
    CHECK(nx_wcd938x_hp_disable((const NxWcdOps *)0) == NX_WCD_ERR_ARGUMENT);
    CHECK(nx_wcd938x_hp_enable((const NxWcdOps *)0, 48000, 2) == NX_WCD_ERR_ARGUMENT);
}

static void test_errors(void)
{
    Mock m;
    NxWcdOps ops;
    NxWcdStage stage;

    /* Every stage code is reported on I/O failure. */
    mock_init(&m);
    m.fail_write_at = 1;
    ops = make_ops(&m);
    stage = NX_WCD_STAGE_NONE;
    CHECK(nx_wcd938x_init_ex(&ops, &stage) == NX_WCD_ERR_IO);
    CHECK(stage == NX_WCD_STAGE_INIT_SLEEP_CTL);

    mock_init(&m);
    m.fail_read_at = 1;
    ops = make_ops(&m);
    CHECK(nx_wcd938x_init_ex(&ops, &stage) == NX_WCD_ERR_IO);
    CHECK(stage == NX_WCD_STAGE_INIT_SLEEP_CTL);

    mock_init(&m);
    m.fail_read_at = 26; /* read of DIGITAL_EFUSE_REG_30 */
    ops = make_ops(&m);
    CHECK(nx_wcd938x_init_ex(&ops, &stage) == NX_WCD_ERR_IO);
    CHECK(stage == NX_WCD_STAGE_INIT_EFUSE_READ);

    mock_init(&m);
    ops = make_ops(&m);
    CHECK(nx_wcd938x_init(&ops) == NX_WCD_OK);
    m.hook_enable_result = -5;
    stage = NX_WCD_STAGE_NONE;
    CHECK(nx_wcd938x_hp_enable_ex(&ops, 48000, 2, &stage) == NX_WCD_ERR_IO);
    CHECK(stage == NX_WCD_STAGE_HP_LEFT_DATAPATH);

    mock_init(&m);
    ops = make_ops(&m);
    CHECK(nx_wcd938x_init(&ops) == NX_WCD_OK);
    m.hook_enable_result = 0;
    CHECK(nx_wcd938x_hp_enable(&ops, 48000, 2) == NX_WCD_OK);
    m.hook_disable_result = 1;
    stage = NX_WCD_STAGE_NONE;
    CHECK(nx_wcd938x_hp_disable_ex(&ops, &stage) == NX_WCD_ERR_IO);
    CHECK(stage == NX_WCD_STAGE_DISABLE_DATAPATH);

    /* Failure in the last PA write reports that stage. */
    mock_init(&m);
    ops = make_ops(&m);
    CHECK(nx_wcd938x_init(&ops) == NX_WCD_OK);
    const unsigned base_writes = m.writes;
    /* Count writes for one enable to hit the final HPH timer write. */
    m.fail_write_at = 0;
    CHECK(nx_wcd938x_hp_enable(&ops, 48000, 2) == NX_WCD_OK);
    const unsigned enable_writes = m.writes - base_writes;
    mock_init(&m);
    ops = make_ops(&m);
    CHECK(nx_wcd938x_init(&ops) == NX_WCD_OK);
    m.fail_write_at = m.writes + enable_writes;
    CHECK(nx_wcd938x_hp_enable_ex(&ops, 48000, 2, &stage) == NX_WCD_ERR_IO);
    CHECK(stage == NX_WCD_STAGE_HP_RIGHT_PA_POST);
}

typedef struct {
    uint16_t reg[64];
    uint8_t value[64];
    unsigned n;
    unsigned fail_at;
} PortLog;

static int port_log_write(void *ctx, uint16_t r, uint8_t v)
{
    PortLog *p = ctx;
    if (p->fail_at && p->n + 1 == p->fail_at)
        return -1;
    CHECK(p->n < sizeof(p->reg) / sizeof(p->reg[0]));
    p->reg[p->n] = r;
    p->value[p->n] = v;
    ++p->n;
    return 0;
}

static void test_ports(void)
{
    const NxWcdRxPort *ports = nx_wcd938x_rx_ports;
    CHECK(NX_WCD938X_RX_PORT_COUNT == 2);

    /* HPH port: slave port 0, channels 0x03, master port 1 mask 0x03. */
    const NxWcdRxPort *hph = &ports[0];
    CHECK(hph->slave_port == 0 && hph->slave_ch_mask == 0x03);
    CHECK(hph->master_port == 1 && hph->master_ch_mask == 0x03);
    CHECK(hph->sample_interval == 3 && hph->offset1 == 0 && hph->offset2 == 0);
    CHECK(hph->hstart == 0xff && hph->hstop == 0xff);
    CHECK(hph->word_length == 1 && hph->block_pack_mode == 0xff &&
          hph->block_group_count == 0xff && hph->lane_ctrl == 1);
    CHECK(hph->direction == 0 && hph->stream_type == 0);

    /* CLSH port: slave port 1, channel 0x01, master port 2 mask 0x03. */
    const NxWcdRxPort *clsh = &ports[1];
    CHECK(clsh->slave_port == 1 && clsh->slave_ch_mask == 0x01);
    CHECK(clsh->master_port == 2 && clsh->master_ch_mask == 0x03);
    CHECK(clsh->sample_interval == 63 && clsh->offset1 == 0 && clsh->offset2 == 0);
    CHECK(clsh->hstart == 3 && clsh->hstop == 6);
    CHECK(clsh->word_length == 7 && clsh->block_pack_mode == 0 &&
          clsh->block_group_count == 0xff && clsh->lane_ctrl == 0);
    CHECK(clsh->direction == 0 && clsh->stream_type == 2);

    /* HPH slave data port 0 writes: both banks configured (vendor RX
     * playback omits TX-style port-control/prepare writes), channels enabled last. */
    static const struct {uint16_t r; uint8_t v;} hph_exp[] = {
        {0x122, 3}, {0x124, 0}, {0x125, 0}, {0x128, 1},
        {0x132, 3}, {0x134, 0}, {0x135, 0}, {0x138, 1},
        {0x103, 1},
        {0x120, 3}, {0x130, 3},
    };
    PortLog log = {0};
    NxWcdStage stage = NX_WCD_STAGE_NONE;
    CHECK(nx_wcd938x_rx_slave_port_enable(hph, port_log_write, &log, &stage) == NX_WCD_OK);
    CHECK(stage == NX_WCD_STAGE_DONE);
    CHECK(log.n == sizeof(hph_exp) / sizeof(hph_exp[0]));
    for (unsigned i = 0; i < log.n; ++i) {
        CHECK(log.reg[i] == hph_exp[i].r && log.value[i] == hph_exp[i].v);
    }

    /* CLSH slave data port 1 writes (register base 0x200). */
    static const struct {uint16_t r; uint8_t v;} clsh_exp[] = {
        {0x222, 63}, {0x224, 0}, {0x225, 0}, {0x226, 0x36}, {0x227, 0}, {0x228, 0},
        {0x232, 63}, {0x234, 0}, {0x235, 0}, {0x236, 0x36}, {0x237, 0}, {0x238, 0},
        {0x203, 7},
        {0x220, 1}, {0x230, 1},
    };
    memset(&log, 0, sizeof(log));
    CHECK(nx_wcd938x_rx_slave_port_enable(clsh, port_log_write, &log, &stage) == NX_WCD_OK);
    CHECK(log.n == sizeof(clsh_exp) / sizeof(clsh_exp[0]));
    for (unsigned i = 0; i < log.n; ++i) {
        CHECK(log.reg[i] == clsh_exp[i].r && log.value[i] == clsh_exp[i].v);
    }

    /* Disable clears channel enable in both banks. */
    memset(&log, 0, sizeof(log));
    CHECK(nx_wcd938x_rx_slave_port_disable(hph, port_log_write, &log, &stage) == NX_WCD_OK);
    CHECK(log.n == 2 && log.reg[0] == 0x120 && log.value[0] == 0 &&
          log.reg[1] == 0x130 && log.value[1] == 0);

    /* Error handling in the port helper. */
    memset(&log, 0, sizeof(log));
    log.fail_at = 4;
    stage = NX_WCD_STAGE_NONE;
    CHECK(nx_wcd938x_rx_slave_port_enable(hph, port_log_write, &log, &stage) == NX_WCD_ERR_IO);
    CHECK(stage == NX_WCD_STAGE_PORT_CONFIG);
    CHECK(nx_wcd938x_rx_slave_port_enable((const NxWcdRxPort *)0, port_log_write, &log, &stage) == NX_WCD_ERR_ARGUMENT);
    CHECK(nx_wcd938x_rx_slave_port_enable(hph, (NxWcdPortWrite)0, &log, &stage) == NX_WCD_ERR_ARGUMENT);

    NxWcdRxPort bad = *hph;
    bad.slave_ch_mask = 0;
    CHECK(nx_wcd938x_rx_slave_port_enable(&bad, port_log_write, &log, &stage) == NX_WCD_ERR_ARGUMENT);
    bad = *hph;
    bad.hstart = 1;
    CHECK(nx_wcd938x_rx_slave_port_enable(&bad, port_log_write, &log, &stage) == NX_WCD_ERR_ARGUMENT);
}

int main(void)
{
    test_init();
    test_enable_disable();
    test_errors();
    test_ports();
    printf("nx_wcd938x_host: %u checks passed\n", checks);
    return 0;
}
