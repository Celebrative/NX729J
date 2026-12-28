/* Host tests of the NX729J SM8550 IPA v5.5 configuration/GSI/QMI foundation.
 * Synthetic register/memory fixtures; expected values come from the pinned
 * mainline IPA v5.5 rules and the generated Nx729jIpaV55.h table. */
#include <stdio.h>
#include <string.h>
#include "Nx729jIpaCore.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
#define GROUP(name, body) do { const int before = failures; body; if (failures == before) printf("PASS %s\n", name); } while (0)

#define IPA_IMG_SIZE 0x20000u
#define GSI_IMG_SIZE 0x40000u
#define SHARED_IMG_SIZE 0x5000u

static uint8_t ipa_img[IPA_IMG_SIZE];
static uint8_t gsi_img[GSI_IMG_SIZE];
static uint8_t shared_img[SHARED_IMG_SIZE];
static uint8_t ring_img[0x10000];
static uint8_t dma_img[0x4000] __attribute__((aligned(128)));
static uint8_t zero_img[NX_IPA_MEM_MAX] __attribute__((aligned(128)));

struct fixture {
    struct Nx729jGsi *gsi;
    int bad_offset;
    uint32_t delay_calls, delay_us_total;
    int retention_calls, retention_enabled;
    int auto_complete_commands;
    uint32_t cmd_completions;
    int uc_intr_writes;
};
static struct fixture fx;

static uint32_t get_le(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void put_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t reg_read_img(const uint8_t *img, uint32_t size, uint32_t off)
{
    if (off + 4u > size) { fx.bad_offset = 1; return 0; }
    return get_le(img + off);
}
static void reg_write_img(uint8_t *img, uint32_t size, uint32_t off, uint32_t v)
{
    if (off + 4u > size) { fx.bad_offset = 1; return; }
    put_le(img + off, v);
}

static uint32_t fx_ipa_reg_read(void *ctx, uint32_t off) { (void)ctx; return reg_read_img(ipa_img, IPA_IMG_SIZE, off); }
static void fx_ipa_reg_write(void *ctx, uint32_t off, uint32_t v)
{
    (void)ctx;
    if (off + 4u > IPA_IMG_SIZE) { fx.bad_offset = 1; return; }
    if (off == CIPA_IPA_IRQ_CLR) {
        const uint32_t stts = get_le(ipa_img + CIPA_IPA_IRQ_STTS);
        put_le(ipa_img + CIPA_IPA_IRQ_STTS, stts & ~v);
        return;
    }
    if (off == CIPA_IPA_IRQ_UC) fx.uc_intr_writes++;
    put_le(ipa_img + off, v);
}
static uint32_t fx_shared_read(void *ctx, uint32_t off) { (void)ctx; return reg_read_img(shared_img, SHARED_IMG_SIZE, off); }
static void fx_shared_write(void *ctx, uint32_t off, uint32_t v) { (void)ctx; reg_write_img(shared_img, SHARED_IMG_SIZE, off, v); }
static uint32_t fx_gsi_read(void *ctx, uint32_t off) { (void)ctx; return reg_read_img(gsi_img, GSI_IMG_SIZE, off); }

static void gsi_state_update(uint32_t off, uint32_t mask, uint32_t state)
{
    const uint32_t v = get_le(gsi_img + off);
    put_le(gsi_img + off, (v & ~mask) | (state << __builtin_ctz(mask)));
}
static void gsi_complete_command_channel(uint32_t doorbell)
{
    struct Nx729jGsi *g = fx.gsi;
    const uint32_t channel = cipa_endpoints[CIPA_EP_AP_COMMAND_TX].channel;
    const struct nx_gsi_channel *c;
    const uint32_t tre_base = (uint32_t)(g->ring_phys + g->place.offset[channel]);
    uint32_t tre_index, old, ev_off;
    uint8_t *ev;
    if (!g || channel >= NX_GSI_CHANNEL_COUNT_MAX) return;
    c = &g->t.ch[channel];
    tre_index = ((doorbell - tre_base) / NX_GSI_ELEMENT + c->tre_count - 1u) % c->tre_count;
    old = g->evt_index[0];
    ev_off = g->place.evt_offset[0] + (old % c->event_count) * NX_GSI_ELEMENT;
    ev = ring_img + ev_off;
    memset(ev, 0, NX_GSI_ELEMENT);
    put_le(ev, tre_base + tre_index * NX_GSI_ELEMENT);
    ev[15] = (uint8_t)channel;
    put_le(gsi_img + CGSI_EV_CH_E_CNTXT_4, (uint32_t)(g->ring_phys + g->place.evt_offset[0]) +
           ((old + 1u) % c->event_count) * NX_GSI_ELEMENT);
    fx.cmd_completions++;
}

static void fx_gsi_write(void *ctx, uint32_t off, uint32_t v)
{
    (void)ctx;
    if (off + 4u > GSI_IMG_SIZE) { fx.bad_offset = 1; return; }
    if (off == CGSI_CH_CMD) {
        const uint32_t channel = nx_ipa_decode(CGSI_CH_CMD_CH_CHID, v);
        const uint32_t opcode = nx_ipa_decode(CGSI_CH_CMD_CH_OPCODE, v);
        const uint32_t ctx0 = CGSI_CH_C_CNTXT_0 + channel * CGSI_CH_C_CNTXT_0_STRIDE;
        uint32_t state = nx_gsi_state(get_le(gsi_img + ctx0));
        if (channel >= NX_GSI_CHANNEL_COUNT_MAX) { fx.bad_offset = 1; return; }
        if (opcode == NX_GSI_CH_ALLOCATE) state = NX_GSI_STATE_ALLOCATED;
        else if (opcode == NX_GSI_CH_START) state = NX_GSI_STATE_STARTED;
        else if (opcode == NX_GSI_CH_STOP) state = NX_GSI_STATE_STOPPED;
        else if (opcode == NX_GSI_CH_RESET) state = NX_GSI_STATE_ALLOCATED;
        else if (opcode == NX_GSI_CH_DE_ALLOC) state = NX_GSI_STATE_NOT_ALLOCATED;
        gsi_state_update(ctx0, CGSI_CH_C_CNTXT_0_CHSTATE, state);
        put_le(gsi_img + CGSI_CNTXT_SRC_CH_IRQ, get_le(gsi_img + CGSI_CNTXT_SRC_CH_IRQ) | (1u << channel));
        put_le(gsi_img + CGSI_CNTXT_TYPE_IRQ, get_le(gsi_img + CGSI_CNTXT_TYPE_IRQ) | NX_GSI_IRQ_CH_CTRL);
        return;
    }
    if (off == CGSI_EV_CH_CMD) {
        const uint32_t ring = nx_ipa_decode(CGSI_EV_CH_CMD_EV_CHID, v);
        const uint32_t opcode = nx_ipa_decode(CGSI_EV_CH_CMD_EV_OPCODE, v);
        const uint32_t ctx0 = CGSI_EV_CH_E_CNTXT_0 + ring * CGSI_EV_CH_E_CNTXT_0_STRIDE;
        uint32_t state = nx_gsi_ev_state(get_le(gsi_img + ctx0));
        if (ring >= NX_GSI_EVT_RING_COUNT_MAX) { fx.bad_offset = 1; return; }
        if (opcode == NX_GSI_EVT_ALLOCATE) state = NX_GSI_STATE_ALLOCATED;
        else if (opcode == NX_GSI_EVT_RESET) state = NX_GSI_STATE_ALLOCATED;
        else if (opcode == NX_GSI_EVT_DE_ALLOC) state = NX_GSI_STATE_NOT_ALLOCATED;
        gsi_state_update(ctx0, CGSI_EV_CH_E_CNTXT_0_EV_CHSTATE, state);
        put_le(gsi_img + CGSI_CNTXT_SRC_EV_CH_IRQ, get_le(gsi_img + CGSI_CNTXT_SRC_EV_CH_IRQ) | (1u << ring));
        put_le(gsi_img + CGSI_CNTXT_TYPE_IRQ, get_le(gsi_img + CGSI_CNTXT_TYPE_IRQ) | NX_GSI_IRQ_EV_CTRL);
        return;
    }
    if (off == CGSI_CNTXT_SRC_CH_IRQ_CLR) {
        const uint32_t src = get_le(gsi_img + CGSI_CNTXT_SRC_CH_IRQ) & ~v;
        put_le(gsi_img + CGSI_CNTXT_SRC_CH_IRQ, src);
        if (!src) put_le(gsi_img + CGSI_CNTXT_TYPE_IRQ,
                         get_le(gsi_img + CGSI_CNTXT_TYPE_IRQ) & ~NX_GSI_IRQ_CH_CTRL);
        return;
    }
    if (off == CGSI_CNTXT_SRC_EV_CH_IRQ_CLR) {
        const uint32_t src = get_le(gsi_img + CGSI_CNTXT_SRC_EV_CH_IRQ) & ~v;
        put_le(gsi_img + CGSI_CNTXT_SRC_EV_CH_IRQ, src);
        if (!src) put_le(gsi_img + CGSI_CNTXT_TYPE_IRQ,
                         get_le(gsi_img + CGSI_CNTXT_TYPE_IRQ) & ~NX_GSI_IRQ_EV_CTRL);
        return;
    }
    if (off == CGSI_CNTXT_SRC_IEOB_IRQ_CLR) {
        const uint32_t src = get_le(gsi_img + CGSI_CNTXT_SRC_IEOB_IRQ) & ~v;
        put_le(gsi_img + CGSI_CNTXT_SRC_IEOB_IRQ, src);
        if (!src) put_le(gsi_img + CGSI_CNTXT_TYPE_IRQ,
                         get_le(gsi_img + CGSI_CNTXT_TYPE_IRQ) & ~NX_GSI_IRQ_IEOB);
        return;
    }
    if (off == CGSI_GENERIC_CMD) {
        const uint32_t scratch = get_le(gsi_img + CGSI_CNTXT_SCRATCH_0) & ~CGSI_CNTXT_SCRATCH_0_GENERIC_EE_RESULT;
        put_le(gsi_img + CGSI_CNTXT_SCRATCH_0, scratch | (NX_GSI_GENERIC_SUCCESS << 5));
        put_le(gsi_img + CGSI_CNTXT_GLOB_IRQ_STTS, get_le(gsi_img + CGSI_CNTXT_GLOB_IRQ_STTS) | NX_GSI_GP_INT1);
        put_le(gsi_img + CGSI_CNTXT_TYPE_IRQ, get_le(gsi_img + CGSI_CNTXT_TYPE_IRQ) | NX_GSI_IRQ_GLOB_EE);
        return;
    }
    if (off == CGSI_CNTXT_GLOB_IRQ_CLR) {
        const uint32_t stts = get_le(gsi_img + CGSI_CNTXT_GLOB_IRQ_STTS) & ~v;
        put_le(gsi_img + CGSI_CNTXT_GLOB_IRQ_STTS, stts);
        if (!stts) put_le(gsi_img + CGSI_CNTXT_TYPE_IRQ,
                          get_le(gsi_img + CGSI_CNTXT_TYPE_IRQ) & ~NX_GSI_IRQ_GLOB_EE);
        return;
    }
    if (off == CGSI_CNTXT_GSI_IRQ_CLR) {
        put_le(gsi_img + CGSI_CNTXT_GSI_IRQ_STTS, get_le(gsi_img + CGSI_CNTXT_GSI_IRQ_STTS) & ~v);
        return;
    }
    if (off == CGSI_CH_C_DOORBELL_0 + 12u * CGSI_CH_C_DOORBELL_0_STRIDE && fx.auto_complete_commands && fx.gsi) {
        gsi_complete_command_channel(v);
        /* keep the programmed software fields and any hardware state */
    }
    if (off >= CGSI_CH_C_CNTXT_0 && off <= CGSI_CH_C_CNTXT_0 + 27u * CGSI_CH_C_CNTXT_0_STRIDE &&
        (off - CGSI_CH_C_CNTXT_0) % CGSI_CH_C_CNTXT_0_STRIDE == 0) {
        const uint32_t old = get_le(gsi_img + off);
        const uint32_t hw = CGSI_CH_C_CNTXT_0_CH_EE | CGSI_CH_C_CNTXT_0_CHID | CGSI_CH_C_CNTXT_0_CHSTATE;
        put_le(gsi_img + off, (v & ~hw) | (old & hw));
        return;
    }
    if (off >= CGSI_EV_CH_E_CNTXT_0 && off <= CGSI_EV_CH_E_CNTXT_0 + 27u * CGSI_EV_CH_E_CNTXT_0_STRIDE &&
        (off - CGSI_EV_CH_E_CNTXT_0) % CGSI_EV_CH_E_CNTXT_0_STRIDE == 0) {
        const uint32_t old = get_le(gsi_img + off);
        const uint32_t hw = CGSI_EV_CH_E_CNTXT_0_EV_EVCHID | CGSI_EV_CH_E_CNTXT_0_EV_EE |
                            CGSI_EV_CH_E_CNTXT_0_EV_CHSTATE;
        put_le(gsi_img + off, (v & ~hw) | (old & hw));
        return;
    }
    put_le(gsi_img + off, v);
}

static int fixture_retention(void *ctx, int enable)
{
    (void)ctx;
    fx.retention_calls++;
    fx.retention_enabled = enable;
    return 0;
}
static void fx_delay(void *ctx, uint32_t usec)
{
    (void)ctx;
    fx.delay_calls++;
    fx.delay_us_total += usec;
}

static struct Nx729jIpaIo fixture_io(void)
{
    struct Nx729jIpaIo io;
    io.reg_read = fx_ipa_reg_read;
    io.reg_write = fx_ipa_reg_write;
    io.shared_read = fx_shared_read;
    io.shared_write = fx_shared_write;
    io.gsi_read = fx_gsi_read;
    io.gsi_write = fx_gsi_write;
    io.delay_us = fx_delay;
    io.ctx = &fx;
    return io;
}

static void fixture_reset(void)
{
    memset(ipa_img, 0, sizeof ipa_img);
    memset(gsi_img, 0, sizeof gsi_img);
    memset(shared_img, 0, sizeof shared_img);
    memset(ring_img, 0, sizeof ring_img);
    memset(dma_img, 0, sizeof dma_img);
    memset(zero_img, 0, sizeof zero_img);
    memset(&fx, 0, sizeof fx);
    /* Synthetic probe-time fixture state: FLAVOR_0 has 16 consumer/TX pipes
       (0..15) and 16 producer/RX pipes (16..31). */
    put_le(ipa_img + CIPA_FLAVOR_0, 32u | 16u << 8 | 16u << 16 | 16u << 24);
    /* SHARED_MEM_SIZE: BADDR=2 (offset 0x10), SIZE=0x1000 units (0x8000 > mapped 0x5000). */
    put_le(ipa_img + CIPA_SHARED_MEM_SIZE, 0x1000u | 2u << 16);
    put_le(ipa_img + CIPA_COMP_CFG, 0x00000001u);
    put_le(gsi_img + CGSI_GSI_STATUS, CGSI_GSI_STATUS_ENABLED);
    put_le(gsi_img + CGSI_HW_PARAM_2, 14u);
    put_le(gsi_img + CGSI_HW_PARAM_4, 14u | 8u << 8);
    {
        static const uint32_t channels[] = { 1, 11, 12, 13 };
        for (unsigned i = 0; i < sizeof(channels) / sizeof(channels[0]); i++)
            put_le(gsi_img + CGSI_CH_C_SCRATCH_3 + channels[i] * CGSI_CH_C_SCRATCH_3_STRIDE, 0xabcd1234u);
    }
}

static uint32_t ipa_reg(uint32_t off) { return get_le(ipa_img + off); }
static uint32_t gsi_reg(uint32_t off) { return get_le(gsi_img + off); }
static void ipa_set(uint32_t off, uint32_t v) { put_le(ipa_img + off, v); }
static void gsi_set(uint32_t off, uint32_t v) { put_le(gsi_img + off, v); }
static void shared_set(uint32_t off, uint32_t v) { put_le(shared_img + off, v); }

/* ------------------------------------------------------------------ tests */
static void board_and_tables(void)
{
    CHECK(NX729J_IPA_VENDOR_PA == 0x3e00000u && NX729J_IPA_VENDOR_BYTES == 0x84000u);
    CHECK(NX729J_IPA_CFG_OFFSET == 0x140000u && NX729J_IPA_REG_PA == 0x3f40000u);
    CHECK(NX729J_IPA_SHARED_PA == 0x3f50000u && NX729J_IPA_SHARED_BYTES == 0x5000u);
    CHECK(NX729J_IPA_GSI_PA == 0x3e04000u && NX729J_IPA_GSI_BYTES == 0xfc000u);
    CHECK(NX729J_IPA_IRQ_SPI == 0x28eu && NX729J_GSI_IRQ_SPI == 0x1b0u);
    CHECK(NX729J_IPA_SMMU_AP_STREAM == 0x4a0u && NX729J_IPA_FWS_PAS_ID == 0x0fu);
    CHECK(NX729J_IPA_FW_REGION_PA == 0x9b080000u && NX729J_IPA_FW_REGION_BYTES == 0x10000u);
    CHECK(NX729J_IPA_GSI_REGION_PA == 0x9b090000u && NX729J_IPA_GSI_REGION_BYTES == 0xa000u);
    CHECK(NX729J_IPA_Q6_SMEM_BYTES == 0xb000u && NX729J_IPA_HW_VERSION == 0x18u);
    CHECK(CIPA_MEM_COUNT == 25 && CIPA_MODEM_ROUTE_COUNT == 11 && CIPA_SMEM_SIZE == 0xb000u);
    CHECK(CIPA_IMEM_ADDR == 0x14688000u && CIPA_IMEM_SIZE == 0x2000u && CIPA_CORE_CLOCK_RATE == 120000000u);
    CHECK(CIPA_VERSION == 14 && CIPA_BACKWARD_COMPAT == 0);
    CHECK(cipa_qsb[0].max_writes == 0 && cipa_qsb[0].max_reads == 12 && cipa_qsb[0].max_reads_beats == 0);
    CHECK(cipa_qsb[1].max_writes == 0 && cipa_qsb[1].max_reads == 8 && cipa_qsb[1].max_reads_beats == 0);
    CHECK(CIPA_RSRC_GROUP_SRC_COUNT == 6 && CIPA_RSRC_GROUP_DST_COUNT == 7);

    const struct cipa_endpoint *cmd = &cipa_endpoints[CIPA_EP_AP_COMMAND_TX];
    const struct cipa_endpoint *lan = &cipa_endpoints[CIPA_EP_AP_LAN_RX];
    const struct cipa_endpoint *mtx = &cipa_endpoints[CIPA_EP_AP_MODEM_TX];
    const struct cipa_endpoint *mrx = &cipa_endpoints[CIPA_EP_AP_MODEM_RX];
    CHECK(cmd->channel == 12 && cmd->endpoint == 14 && cmd->toward_ipa && cmd->dma_mode && cmd->dma_endpoint == CIPA_EP_AP_LAN_RX);
    CHECK(lan->channel == 13 && lan->endpoint == 16 && !lan->toward_ipa && lan->aggregation && lan->status_enable);
    CHECK(lan->rx_buffer_size == 8192 && lan->rx_pad_align == 2 && lan->rx_aggr_time_limit == 500);
    CHECK(mtx->channel == 11 && mtx->endpoint == 2 && mtx->toward_ipa && mtx->qmap && mtx->checksum && mtx->status_enable);
    CHECK(mtx->tx_seq_type == 4 && mtx->tx_status_endpoint == 8);
    CHECK(mrx->channel == 1 && mrx->endpoint == 24 && !mrx->toward_ipa && mrx->qmap && mrx->checksum && mrx->rx_aggr_close_eof);
    CHECK(mrx->resource_group == 1 && mrx->rx_aggr_hard_limit == 0);
    CHECK(nx_ipa_mem_table_valid_default() && nx_ipa_endpoint_data_valid_default());
    CHECK(nx_ipa_filtered_mask_default() == ((1u << 2) | (1u << 12) | (1u << 15)));
    CHECK(nx_ipa_filter_count(cipa_mem, CIPA_MEM_COUNT) == 14 && nx_ipa_route_count(cipa_mem, CIPA_MEM_COUNT) == 19);
}

static void hardware_and_memory(void)
{
    struct Nx729jIpa ipa;
    int err;

    CHECK(nx_ipa_encode(0x1f80u, 1u) == 0x80u && nx_ipa_decode(0x1f80u, 0x1280u) == 0x25u);
    CHECK(nx_ipa_comp_cfg(0x00000001u) == 0x00000181u);
    CHECK((nx_ipa_comp_cfg(0) & CIPA_COMP_CFG_GSI_MULTI_AXI_MASTERS_DIS) == 0);
    CHECK(nx_ipa_qsb_writes_cfg() == 0u);
    CHECK(nx_ipa_qsb_reads_cfg() == 0x8cu);
    CHECK(nx_ipa_decode(CIPA_QSB_MAX_READS_GEN_QMB_0_MAX_READS, nx_ipa_qsb_reads_cfg()) == 12u);
    CHECK(nx_ipa_decode(CIPA_QSB_MAX_READS_GEN_QMB_1_MAX_READS, nx_ipa_qsb_reads_cfg()) == 8u);
    CHECK(nx_ipa_qtime_timestamp_cfg() == 0x00180e00u);
    CHECK(nx_ipa_timers_pulse_gran_cfg() == 0x00000b63u);
    CHECK(nx_ipa_timers_xo_clk_div_cfg(0) == 0x000000bfu && nx_ipa_timers_xo_clk_div_cfg(1) == 0x800000bfu);
    CHECK(nx_ipa_idle_indication_cfg() == 0x00000100u);
    CHECK(nx_ipa_aggr_size_kb(8192, 0) == 6u && nx_ipa_aggr_size_kb(8192, 1) == 7u);
    CHECK(nx_ipa_aggr_time_limit_encoded(500) == (5u << 12));

    fixture_reset();
    /* Unrelated v4.2 registers must not be touched on v5.5. */
    ipa_set(CIPA_IPA_TX_CFG, 0xdeadbeef);
    ipa_set(CIPA_CLKON_CFG, 0xdeadbeef);
    /* Cache config registers that ipa_table_config must clear. */
    ipa_set(CIPA_ENDP_FILTER_CACHE_CFG + 2u * CIPA_ENDP_FILTER_CACHE_CFG_STRIDE, 0xffffffffu);
    ipa_set(CIPA_ENDP_FILTER_CACHE_CFG + 12u * CIPA_ENDP_FILTER_CACHE_CFG_STRIDE, 0xffffffffu);
    ipa_set(CIPA_ENDP_FILTER_CACHE_CFG + 15u * CIPA_ENDP_FILTER_CACHE_CFG_STRIDE, 0xffffffffu);
    ipa_set(CIPA_ENDP_ROUTER_CACHE_CFG, 0xffffffffu);
    ipa_set(CIPA_ENDP_ROUTER_CACHE_CFG + 10u * CIPA_ENDP_ROUTER_CACHE_CFG_STRIDE, 0xffffffffu);
    ipa_set(CIPA_ENDP_ROUTER_CACHE_CFG + 18u * CIPA_ENDP_ROUTER_CACHE_CFG_STRIDE, 0xffffffffu);

    memset(&ipa, 0, sizeof ipa);
    ipa.io = fixture_io();
    ipa.retention = fixture_retention;
    ipa.zero_virt = zero_img;
    ipa.zero_addr = 0x9b0a0000u;
    memset(zero_img, 0xa5, sizeof zero_img);
    err = nx729j_ipa_configure(&ipa);
    CHECK(err == 0);
    CHECK(!fx.bad_offset);
    CHECK(ipa.mem_offset == 0x10u && ipa.mem_size == 0x5000u);
    CHECK(ipa.available_tx == 16u && ipa.available_rx_base == 16u && ipa.available_limit == 32u);
    CHECK(ipa.irq_enabled == 0x0cu && ipa.uc_powered == 0 && ipa.uc_loaded == 0);
    CHECK(ipa_reg(CIPA_IPA_TX_CFG) == 0xdeadbeefu && ipa_reg(CIPA_CLKON_CFG) == 0xdeadbeefu);
    CHECK(ipa_reg(CIPA_COMP_CFG) == 0x00000181u);
    CHECK(ipa_reg(CIPA_QSB_MAX_WRITES) == 0u && ipa_reg(CIPA_QSB_MAX_READS) == 0x8cu);
    CHECK(ipa_reg(CIPA_QTIME_TIMESTAMP_CFG) == 0x00180e00u);
    CHECK(ipa_reg(CIPA_TIMERS_PULSE_GRAN_CFG) == 0x00000b63u);
    CHECK(ipa_reg(CIPA_TIMERS_XO_CLK_DIV_CFG) == 0x800000bfu);
    CHECK(ipa_reg(CIPA_IDLE_INDICATION_CFG) == 0x00000100u);
    CHECK(ipa_reg(CIPA_IPA_IRQ_EN) == 0x0cu);
    CHECK(zero_img[0] == 0 && zero_img[NX_IPA_MEM_MAX - 1] == 0);

    /* Canaries in shared memory at mem_offset + offset - 4, - 8, ... */
    CHECK(shared_img[0x1290] == 0xef && shared_img[0x1291] == 0xbe && shared_img[0x1292] == 0xad && shared_img[0x1293] == 0xde);
    CHECK(shared_img[0x1290 + 4] == 0xef && shared_img[0x1290 + 5] == 0xbe && shared_img[0x1290 + 6] == 0xad && shared_img[0x1290 + 7] == 0xde);
    CHECK(shared_img[0x1298] == 0);   /* V4_FILTER_HASHED region body stays untouched */
    for (unsigned i = 0; i < CIPA_MEM_COUNT; i++) {
        const struct cipa_mem *r = &cipa_mem[i];
        for (unsigned k = 0; k < r->canaries; k++) {
            const uint32_t at = nx_ipa_canary_offset(ipa.mem_offset, r->offset, k);
            CHECK(at + 4u <= SHARED_IMG_SIZE);
            CHECK(get_le(shared_img + at) == NX_IPA_MEM_CANARY);
        }
    }

    /* ipa_table_config cleared all filter/router cache registers. */
    CHECK(ipa_reg(CIPA_ENDP_FILTER_CACHE_CFG + 2u * CIPA_ENDP_FILTER_CACHE_CFG_STRIDE) == 0);
    CHECK(ipa_reg(CIPA_ENDP_FILTER_CACHE_CFG + 12u * CIPA_ENDP_FILTER_CACHE_CFG_STRIDE) == 0);
    CHECK(ipa_reg(CIPA_ENDP_FILTER_CACHE_CFG + 15u * CIPA_ENDP_FILTER_CACHE_CFG_STRIDE) == 0);
    for (uint32_t route = 0; route < 19; route++)
        CHECK(ipa_reg(CIPA_ENDP_ROUTER_CACHE_CFG + route * CIPA_ENDP_ROUTER_CACHE_CFG_STRIDE) == 0);

    /* Resource group encoding against mainline ipa_resource_config rules. */
    CHECK(nx_ipa_resource_valid(cipa_resource_src, NX_IPA_RSRC_SRC_TYPES, CIPA_RSRC_GROUP_SRC_COUNT));
    CHECK(nx_ipa_resource_valid(cipa_resource_dst, NX_IPA_RSRC_DST_TYPES, CIPA_RSRC_GROUP_DST_COUNT));
    CHECK(!nx_ipa_resource_valid(cipa_resource_src, NX_IPA_RSRC_SRC_TYPES, 0));
    CHECK(!nx_ipa_resource_valid(cipa_resource_src, NX_IPA_RSRC_SRC_TYPES, 9));
    {
        static const uint32_t stray[1][8][2] = { { { 1, 2 }, { 0, 1 } } };
        CHECK(!nx_ipa_resource_valid(stray, 1, 1) && nx_ipa_resource_valid(stray, 1, 2));
    }
    struct nx_ipa_write w[32];
    CHECK(nx_ipa_resource_writes(w, 26) == 0);
    CHECK(nx_ipa_resource_writes(w, 32) == 27);
    CHECK(w[0].offset == CIPA_SRC_RSRC_GRP_01_RSRC_TYPE && w[0].value == 0x0a040903u);
    CHECK(w[1].offset == CIPA_SRC_RSRC_GRP_23_RSRC_TYPE && w[1].value == 0x0u);
    CHECK(w[2].offset == CIPA_SRC_RSRC_GRP_45_RSRC_TYPE && w[2].value == 0x3f003f01u);
    CHECK(ipa_reg(CIPA_SRC_RSRC_GRP_01_RSRC_TYPE) == 0x0a040903u);
    CHECK(ipa_reg(CIPA_SRC_RSRC_GRP_23_RSRC_TYPE) == 0x0u);
    CHECK(ipa_reg(CIPA_SRC_RSRC_GRP_45_RSRC_TYPE) == 0x3f003f01u);
    CHECK(ipa_reg(CIPA_DST_RSRC_GRP_01_RSRC_TYPE) == 0x05050606u);
    CHECK(ipa_reg(CIPA_DST_RSRC_GRP_67_RSRC_TYPE) == 0x00002727u);
    CHECK(ipa_reg(CIPA_DST_RSRC_GRP_01_RSRC_TYPE + 0x20u) == 0x03000300u);

    /* Memory layout limiting and table-table validation. */
    {
        const struct nx_ipa_mem_layout m = nx_ipa_mem_layout(0x0600u, NX729J_IPA_SHARED_BYTES);
        CHECK(m.mem_offset == 0 && m.mem_size == 0x3000u);
        CHECK(!nx_ipa_mem_size_valid(cipa_mem, CIPA_MEM_COUNT, m.mem_size));
        CHECK(nx_ipa_mem_layout(0x1000u | 2u << 16, 0x5000u).mem_offset == 0x10u);
        CHECK(nx_ipa_mem_layout(0x1000u | 2u << 16, 0x5000u).mem_size == 0x5000u);
    }
    {
        struct cipa_mem copy[CIPA_MEM_COUNT];
        memcpy(copy, cipa_mem, sizeof copy);
        CHECK(nx_ipa_mem_table_valid(copy, CIPA_MEM_COUNT));
        copy[CIPA_MEM_COUNT - 1].id = NX_IPA_MEM_V4_FILTER;   /* duplicate */
        CHECK(!nx_ipa_mem_table_valid(copy, CIPA_MEM_COUNT));
        memcpy(copy, cipa_mem, sizeof copy);
        CHECK(!nx_ipa_mem_table_valid(copy, CIPA_MEM_COUNT - 1));   /* missing required PDN_CONFIG id 16 */
        memcpy(copy, cipa_mem, sizeof copy);
        copy[3].id = NX_IPA_MEM_STATS_V4_FILTER;   /* old v4.2 stats id not valid on v5.5 */
        CHECK(!nx_ipa_mem_table_valid(copy, CIPA_MEM_COUNT));
        memcpy(copy, cipa_mem, sizeof copy);
        copy[3].offset += 4u;
        CHECK(!nx_ipa_mem_table_valid(copy, CIPA_MEM_COUNT));
        memcpy(copy, cipa_mem, sizeof copy);
        copy[3].size -= 4u;
        CHECK(!nx_ipa_table_mem_valid(copy, CIPA_MEM_COUNT, 0x10u));
    }

    /* A reported shared memory size that is too small fails mem_config without canary writes. */
    fixture_reset();
    put_le(ipa_img + CIPA_SHARED_MEM_SIZE, 0x0600u);
    memset(&ipa, 0, sizeof ipa);
    ipa.io = fixture_io();
    err = nx729j_ipa_configure(&ipa);
    CHECK(err == NX_IPA_EINVAL);
    CHECK(shared_img[0x1290] == 0 && shared_img[0x1294] == 0);
    CHECK(ipa_reg(CIPA_IPA_IRQ_EN) == 0);
}

static void endpoint_tests(void)
{
    const uint32_t flavor = 32u | 16u << 8 | 16u << 16 | 16u << 24;
    struct nx_ipa_flavor f = nx_ipa_flavor_decode(flavor);
    CHECK(f.tx_count == 16 && f.rx_count == 16 && f.rx_base == 16 && f.limit == 32);
    CHECK(nx_ipa_endpoint_check_default(flavor) == 0);
    CHECK(nx_ipa_endpoint_check_default(32u | 16u << 8 | 21u << 16 | 16u << 24) == NX_IPA_ENDPOINT_BAD_LIMIT);
    CHECK(nx_ipa_endpoint_check_default(32u | 16u << 8 | 4u << 16 | 16u << 24) == 25u);
    CHECK(nx_ipa_endpoint_check_default(32u | 30u << 8 | 6u << 16 | 30u << 24) == 17u);

    struct cipa_endpoint copy[CIPA_EP_COUNT];
    unsigned bad = 0;
    CHECK(nx_ipa_endpoint_data_valid(cipa_endpoints, CIPA_EP_COUNT, &bad));
    memcpy(copy, cipa_endpoints, sizeof copy);
    copy[CIPA_EP_AP_LAN_RX].filter = 1;
    CHECK(!nx_ipa_endpoint_data_valid(copy, CIPA_EP_COUNT, &bad) && bad == CIPA_EP_AP_LAN_RX);
    memcpy(copy, cipa_endpoints, sizeof copy);
    copy[CIPA_EP_AP_LAN_RX].rx_buffer_size = 1800;
    CHECK(!nx_ipa_endpoint_data_valid(copy, CIPA_EP_COUNT, &bad));
    memcpy(copy, cipa_endpoints, sizeof copy);
    copy[CIPA_EP_AP_LAN_RX].aggregation = 0;
    CHECK(!nx_ipa_endpoint_data_valid(copy, CIPA_EP_COUNT, &bad));
    copy[CIPA_EP_AP_LAN_RX].rx_aggr_time_limit = 0;
    CHECK(nx_ipa_endpoint_data_valid(copy, CIPA_EP_COUNT, &bad));
    copy[CIPA_EP_AP_LAN_RX].rx_aggr_hard_limit = 1;
    CHECK(!nx_ipa_endpoint_data_valid(copy, CIPA_EP_COUNT, &bad));
    memcpy(copy, cipa_endpoints, sizeof copy);
    copy[CIPA_EP_AP_MODEM_TX].tx_seq_rep_type = 8;
    CHECK(!nx_ipa_endpoint_data_valid(copy, CIPA_EP_COUNT, &bad));
    memcpy(copy, cipa_endpoints, sizeof copy);
    copy[CIPA_EP_AP_MODEM_TX].tx_status_endpoint = 255;
    CHECK(!nx_ipa_endpoint_data_valid(copy, CIPA_EP_COUNT, &bad));
    memcpy(copy, cipa_endpoints, sizeof copy);
    copy[CIPA_EP_AP_MODEM_TX].tx_status_endpoint = CIPA_EP_AP_COMMAND_TX;
    CHECK(!nx_ipa_endpoint_data_valid(copy, CIPA_EP_COUNT, &bad));
    memcpy(copy, cipa_endpoints, sizeof copy);
    copy[CIPA_EP_AP_COMMAND_TX].dma_endpoint = 5;
    CHECK(!nx_ipa_endpoint_data_valid(copy, CIPA_EP_COUNT, &bad));
    memcpy(copy, cipa_endpoints, sizeof copy);
    copy[CIPA_EP_AP_MODEM_RX].filter = 1;
    CHECK(!nx_ipa_endpoint_data_valid(copy, CIPA_EP_COUNT, &bad));

    /* Exact ipa_endpoint_program writes for the four AP endpoints. */
    {
        struct nx_ipa_write w[NX_IPA_ENDPOINT_WRITES_MAX];
        unsigned n;
        const uint32_t id_cmd = 14, id_lan = 16, id_mtx = 2, id_mrx = 24;
#define EP(reg, id) (CIPA_##reg + (id) * CIPA_##reg##_STRIDE)
        const struct nx_ipa_write exp_cmd[] = {
            { EP(ENDP_INIT_CFG, id_cmd), 0 }, { EP(ENDP_INIT_NAT, id_cmd), 0 },
            { EP(ENDP_INIT_HDR, id_cmd), 0 }, { EP(ENDP_INIT_HDR_EXT, id_cmd), 0 },
            { EP(ENDP_INIT_MODE, id_cmd), 0x103 }, { EP(ENDP_INIT_AGGR, id_cmd), 0 },
            { EP(ENDP_INIT_DEAGGR, id_cmd), 0 }, { EP(ENDP_INIT_RSRC_GRP, id_cmd), 0 },
            { EP(ENDP_INIT_SEQ, id_cmd), 0 }, { EP(ENDP_STATUS, id_cmd), 0 },
        };
        const struct nx_ipa_write exp_lan[] = {
            { EP(ENDP_INIT_CFG, id_lan), 0 }, { EP(ENDP_INIT_HDR, id_lan), 0 },
            { EP(ENDP_INIT_HDR_EXT, id_lan), 0x800 }, { EP(ENDP_INIT_HDR_METADATA_MASK, id_lan), 0 },
            { EP(ENDP_INIT_AGGR, id_lan), 0x50d1 }, { EP(ENDP_INIT_HOL_BLOCK_EN, id_lan), 0 },
            { EP(ENDP_INIT_RSRC_GRP, id_lan), 0 }, { EP(ENDP_STATUS, id_lan), 1 },
        };
        const struct nx_ipa_write exp_mtx[] = {
            { EP(ENDP_INIT_CFG, id_mtx), 0x0a }, { EP(ENDP_INIT_NAT, id_mtx), 0 },
            { EP(ENDP_INIT_HDR, id_mtx), 0x48 }, { EP(ENDP_INIT_HDR_EXT, id_mtx), 1 },
            { EP(ENDP_INIT_MODE, id_mtx), 0 }, { EP(ENDP_INIT_AGGR, id_mtx), 0 },
            { EP(ENDP_INIT_DEAGGR, id_mtx), 0 }, { EP(ENDP_INIT_RSRC_GRP, id_mtx), 0 },
            { EP(ENDP_INIT_SEQ, id_mtx), 4 }, { EP(ENDP_STATUS, id_mtx), 0x2d },
        };
        const struct nx_ipa_write exp_mrx[] = {
            { EP(ENDP_INIT_CFG, id_mrx), 0x02 }, { EP(ENDP_INIT_HDR, id_mrx), 0x2800c8 },
            { EP(ENDP_INIT_HDR_EXT, id_mrx), 0x0b },
            { EP(ENDP_INIT_HDR_METADATA_MASK, id_mrx), 0xff000000u },
            { EP(ENDP_INIT_AGGR, id_mrx), 0x8050d1 }, { EP(ENDP_INIT_HOL_BLOCK_EN, id_mrx), 0 },
            { EP(ENDP_INIT_RSRC_GRP, id_mrx), 1 }, { EP(ENDP_STATUS, id_mrx), 0 },
        };
#define CHECK_WRITES(name, exp) do { \
            n = nx_ipa_endpoint_program(cipa_endpoints, CIPA_EP_COUNT, name, w, NX_IPA_ENDPOINT_WRITES_MAX); \
            CHECK(n == sizeof(exp) / sizeof((exp)[0])); \
            for (unsigned i = 0; i < n && i < sizeof(exp) / sizeof((exp)[0]); i++) { \
                CHECK(w[i].offset == (exp)[i].offset); \
                CHECK(w[i].value == (exp)[i].value); \
            } \
        } while (0)
        CHECK_WRITES(CIPA_EP_AP_COMMAND_TX, exp_cmd);
        CHECK_WRITES(CIPA_EP_AP_LAN_RX, exp_lan);
        CHECK_WRITES(CIPA_EP_AP_MODEM_TX, exp_mtx);
        CHECK_WRITES(CIPA_EP_AP_MODEM_RX, exp_mrx);
        CHECK(nx_ipa_endpoint_program(cipa_endpoints, CIPA_EP_COUNT, 7, w, NX_IPA_ENDPOINT_WRITES_MAX) == 0);
        CHECK(nx_ipa_endpoint_program(cipa_endpoints, CIPA_EP_COUNT, CIPA_EP_AP_LAN_RX, w, 4) == 0);
#undef CHECK_WRITES
#undef EP
    }

    /* Endpoint setup writes the same values through the register accessor. */
    {
        struct Nx729jIpa ipa;
        fixture_reset();
        memset(&ipa, 0, sizeof ipa);
        ipa.io = fixture_io();
        CHECK(nx729j_ipa_configure(&ipa) == 0);
        CHECK(nx729j_ipa_endpoint_setup(&ipa) == 0);
        CHECK(ipa_reg(CIPA_ENDP_INIT_AGGR + 16u * CIPA_ENDP_INIT_AGGR_STRIDE) == 0x50d1);
        CHECK(ipa_reg(CIPA_ENDP_INIT_AGGR + 24u * CIPA_ENDP_INIT_AGGR_STRIDE) == 0x8050d1);
        CHECK(ipa_reg(CIPA_ENDP_INIT_CFG + 24u * CIPA_ENDP_INIT_CFG_STRIDE) == 0x02);
        CHECK(ipa_reg(CIPA_ENDP_INIT_HDR + 24u * CIPA_ENDP_INIT_HDR_STRIDE) == 0x2800c8);
        CHECK(ipa_reg(CIPA_ENDP_STATUS + 2u * CIPA_ENDP_STATUS_STRIDE) == 0x2d);
        CHECK(ipa_reg(CIPA_ENDP_INIT_MODE + 14u * CIPA_ENDP_INIT_MODE_STRIDE) == 0x103);
        CHECK(!fx.bad_offset);
    }
}

static void command_and_table_tests(void)
{
    uint8_t table[256];
    struct nx_ipa_imm_cmd *c;
    struct nx_ipa_imm_cmd cmds[8];
    unsigned n;

    /* Table DMA image and memory initialization. */
    CHECK(nx_ipa_table_bytes(cipa_mem, CIPA_MEM_COUNT) == 168u);
    memset(table, 0xcc, sizeof table);
    nx_ipa_table_init(table, 0x90002000u, cipa_mem, CIPA_MEM_COUNT);
    CHECK(get_le(table) == 0u && get_le(table + 4) == 0u);
    CHECK(get_le(table + 8) == 0x00009004u && get_le(table + 12) == 0u);   /* unshifted v5.0+ bitmap */
    for (unsigned i = 0; i < 19; i++) {
        CHECK(get_le(table + 16 + i * 8) == 0x90002000u);
        CHECK(get_le(table + 20 + i * 8) == 0u);
    }
    CHECK(table[168] == 0xcc);

    /* ipa_mem_setup immediate commands. */
    n = nx_ipa_mem_setup_cmds(0x10u, 0x9b0a0000u, cmds, 8);
    CHECK(n == 4);
    c = &cmds[0];
    CHECK(c->opcode == NX_IPA_CMD_HDR_INIT_LOCAL && c->len == 16);
    CHECK(nx_ipa_rd64(c->payload) == 0x9b0a0000u);
    CHECK(nx_ipa_rd32(c->payload + 8) == (0x420u | (0x1718u << 12)));
    CHECK(nx_ipa_rd32(c->payload + 12) == 0);
    c = &cmds[1];
    CHECK(c->opcode == NX_IPA_CMD_DMA_SHARED_MEM && c->len == 16);
    CHECK(c->payload[0] == 0 && c->payload[1] == 0);
    CHECK((c->payload[2] | c->payload[3] << 8) == 0xb20);
    CHECK((c->payload[4] | c->payload[5] << 8) == 0x1b50);
    CHECK((c->payload[6] | c->payload[7] << 8) == 0);
    CHECK(nx_ipa_rd64(c->payload + 8) == 0x9b0a0000u);
    c = &cmds[2];
    CHECK(c->opcode == NX_IPA_CMD_DMA_SHARED_MEM);
    CHECK((c->payload[2] | c->payload[3] << 8) == 0x200);
    CHECK((c->payload[4] | c->payload[5] << 8) == 0x2670);
    c = &cmds[3];
    CHECK((c->payload[2] | c->payload[3] << 8) == 0xd48);
    CHECK((c->payload[4] | c->payload[5] << 8) == 0x38a8);
    CHECK(nx_ipa_local_pkt_proc_cntxt(0x10u) == 0x1b50u);
    CHECK(nx_ipa_cmd_init_valid_default(0x10u));
    CHECK(!nx_ipa_cmd_init_valid_default(0xff00u));

    /* ipa_table_setup commands: route v4/v6, filter v4/v6, hashed tables and filter zeroing. */
    n = nx_ipa_table_setup_cmds(0x10u, 0x90002000u, 0x9b0a0000u, cmds, 8);
    CHECK(n == 8);
    c = &cmds[0];
    CHECK(c->opcode == NX_IPA_CMD_IP_V4_ROUTING_INIT && c->len == 24);
    CHECK(nx_ipa_rd64(c->payload) == 0x90002010u);
    CHECK(nx_ipa_rd64(c->payload + 16) == 0x90002010u);
    CHECK(nx_ipa_rd64(c->payload + 8) ==
          (0x98ull | ((uint64_t)0x1498u << 12) | ((uint64_t)0x98u << 28) | ((uint64_t)0x1538u << 40)));
    c = &cmds[1];
    CHECK(c->opcode == NX_IPA_CMD_IP_V6_ROUTING_INIT && nx_ipa_rd64(c->payload) == 0x90002010u);
    CHECK(nx_ipa_rd64(c->payload + 8) ==
          (0x98ull | ((uint64_t)0x15d8u << 12) | ((uint64_t)0x98u << 28) | ((uint64_t)0x1678u << 40)));
    c = &cmds[2];
    CHECK(c->opcode == NX_IPA_CMD_IP_V4_FILTER_INIT && nx_ipa_rd64(c->payload) == 0x90002008u);
    CHECK(nx_ipa_rd64(c->payload + 16) == 0x90002008u);
    CHECK(nx_ipa_rd64(c->payload + 8) ==
          (0x20ull | ((uint64_t)0x1298u << 12) | ((uint64_t)0x20u << 28) | ((uint64_t)0x1318u << 40)));
    c = &cmds[3];
    CHECK(c->opcode == NX_IPA_CMD_DMA_SHARED_MEM);
    CHECK((c->payload[2] | c->payload[3] << 8) == 0x58);
    CHECK((c->payload[4] | c->payload[5] << 8) == 0x1338);
    CHECK(nx_ipa_rd64(c->payload + 8) == 0x9b0a0000u);
    c = &cmds[4];
    CHECK((c->payload[2] | c->payload[3] << 8) == 0x58);
    CHECK((c->payload[4] | c->payload[5] << 8) == 0x12b8);
    c = &cmds[5];
    CHECK(c->opcode == NX_IPA_CMD_IP_V6_FILTER_INIT && nx_ipa_rd64(c->payload) == 0x90002008u);
    CHECK(nx_ipa_rd64(c->payload + 8) ==
          (0x20ull | ((uint64_t)0x1398u << 12) | ((uint64_t)0x20u << 28) | ((uint64_t)0x1418u << 40)));
    c = &cmds[6];
    CHECK((c->payload[2] | c->payload[3] << 8) == 0x58);
    CHECK((c->payload[4] | c->payload[5] << 8) == 0x1438);
    c = &cmds[7];
    CHECK((c->payload[2] | c->payload[3] << 8) == 0x58);
    CHECK((c->payload[4] | c->payload[5] << 8) == 0x13b8);

    /* Other immediate command payloads and v5.5 full 8-bit packet endpoint field. */
    c = &cmds[0];
    *c = nx_ipa_cmd_ip_packet_init(0xfe);
    CHECK(c->opcode == NX_IPA_CMD_IP_PACKET_INIT && c->len == 8 && c->payload[0] == 0xfe);
    *c = nx_ipa_cmd_register_write(0x12345u, 0xdeadbeefu, 0xffffffffu, 1);
    CHECK(c->opcode == (NX_IPA_CMD_REGISTER_WRITE | (2u << 9)));
    CHECK((c->payload[0] | c->payload[1] << 8) == (1u << 11));
    CHECK((c->payload[2] | c->payload[3] << 8) == 0x2345);
    CHECK(nx_ipa_rd32(c->payload + 4) == 0xdeadbeefu && nx_ipa_rd32(c->payload + 8) == 0xffffffffu);
    {
        uint8_t tre[16];
        nx_ipa_cmd_tre(tre, 0x123456789ab0ull, 0x42, NX_IPA_CMD_DMA_SHARED_MEM, 1, 1);
        CHECK(nx_ipa_rd64(tre) == 0x123456789ab0ull);
        CHECK((tre[8] | tre[9] << 8) == NX_IPA_CMD_DMA_SHARED_MEM);
        CHECK(nx_ipa_rd32(tre + 12) == ((NX_IPA_RE_IMMD_CMD << 16) | NX_IPA_TRE_IEOT | NX_IPA_TRE_BEI));
        nx_ipa_cmd_tre(tre, 0x1000, 100, NX_IPA_CMD_NONE, 0, 0);
        CHECK((tre[8] | tre[9] << 8) == 100);
        CHECK(nx_ipa_rd32(tre + 12) == ((NX_IPA_RE_XFER << 16) | NX_IPA_TRE_CHAIN));
    }
}

static void gsi_tests(void)
{
    struct nx_gsi_table t;
    struct nx_gsi_ring_place p;
    struct nx_gsi_counts counts;

    CHECK(nx_gsi_channel_table(&t) == 0);
    CHECK(t.bad == 0 && t.modem_channels == 0);
    CHECK(t.event_bitmap == (0xf001fc00u | 0xfu));
    CHECK(nx_gsi_event_bitmap_init(28) == 0xf001fc00u);
    CHECK(t.ch[12].defined && t.ch[12].command && t.ch[12].toward_ipa && t.ch[12].evt_ring == 0);
    CHECK(t.ch[12].tre_count == 256 && t.ch[12].event_count == 256 && t.ch[12].trans_tre_max == 20);
    CHECK(nx_gsi_tre_max(&t.ch[12]) == 237);
    CHECK(t.ch[13].defined && !t.ch[13].command && !t.ch[13].toward_ipa && t.ch[13].evt_ring == 1);
    CHECK(t.ch[13].tre_count == 256 && t.ch[13].trans_tre_max == 9 && nx_gsi_tre_max(&t.ch[13]) == 248);
    CHECK(t.ch[11].defined && t.ch[11].toward_ipa && t.ch[11].evt_ring == 2);
    CHECK(t.ch[11].tre_count == 512 && t.ch[11].event_count == 512 && t.ch[11].trans_tre_max == 25);
    CHECK(nx_gsi_tre_max(&t.ch[11]) == 488);
    CHECK(t.ch[1].defined && !t.ch[1].toward_ipa && t.ch[1].evt_ring == 3);
    CHECK(t.ch[1].tre_count == 256 && t.ch[1].trans_tre_max == 9 && nx_gsi_tre_max(&t.ch[1]) == 248);
    for (unsigned i = 0; i < NX_GSI_CHANNEL_COUNT_MAX; i++)
        if (i != 1 && i != 11 && i != 12 && i != 13) CHECK(!t.ch[i].defined);

    {
        struct cipa_endpoint e = cipa_endpoints[CIPA_EP_AP_COMMAND_TX];
        CHECK(nx_gsi_channel_valid(&e, 1));
        e.tlv_count = 7;
        CHECK(!nx_gsi_channel_valid(&e, 1) && nx_gsi_channel_valid(&e, 0));
        e.tlv_count = 20; e.tre_count = 32;
        CHECK(!nx_gsi_channel_valid(&e, 1));
        e.tre_count = 384;
        CHECK(!nx_gsi_channel_valid(&e, 1));
        e = cipa_endpoints[CIPA_EP_AP_LAN_RX];
        CHECK(!nx_gsi_channel_valid(&e, 1));
    }
    counts = nx_gsi_ring_counts(14u | 0xffffff00u, 16u);
    CHECK(counts.channels == 14 && counts.evt_rings == 16);
    counts = nx_gsi_ring_counts(0xffu, 0xffu);
    CHECK(counts.channels == 28 && counts.evt_rings == 28);

    CHECK(nx_gsi_place_rings(&t, 0xa000u, &p) == 0xa000u);
    CHECK(nx_gsi_place_rings(&t, 0x9fffu, &p) == 0);
    CHECK(nx_gsi_place_rings(&t, 0x10000u, &p) == 0xa000u);
    CHECK(p.offset[11] == 0x0000 && p.evt_offset[2] == 0x2000);
    CHECK(p.offset[1] == 0x4000 && p.evt_offset[3] == 0x5000);
    CHECK(p.offset[12] == 0x6000 && p.evt_offset[0] == 0x7000);
    CHECK(p.offset[13] == 0x8000 && p.evt_offset[1] == 0x9000);

    CHECK(nx_gsi_ev_cntxt_0() == 0x10000082u);
    CHECK(nx_gsi_ev_cntxt_1(256) == 0x00001000u && nx_gsi_ev_cntxt_1(512) == 0x00002000u);
    CHECK(nx_gsi_ev_cntxt_8() == 0x00010020u);
    CHECK(nx_gsi_ch_cntxt_0(&t.ch[12]) == 0x10000082u && nx_gsi_ch_cntxt_0(&t.ch[13]) == 0x10000002u);
    CHECK(nx_gsi_ch_cntxt_1(&t.ch[12]) == 0x00001000u);
    CHECK(nx_gsi_ch_cntxt_1(&t.ch[13]) == 0x01001000u);
    CHECK(nx_gsi_ch_cntxt_1(&t.ch[11]) == 0x02002000u);
    CHECK(nx_gsi_ch_cntxt_1(&t.ch[1]) == 0x03001000u);
    CHECK(nx_gsi_ch_qos(&t.ch[12]) == 0x0100000fu);
    CHECK(nx_gsi_ch_qos(&t.ch[13]) == 0x01000400u && nx_gsi_ch_qos(&t.ch[11]) == 0x01000400u);
    CHECK(nx_gsi_ch_scratch_2(&t.ch[12]) == 0x01400000u);
    CHECK(nx_gsi_ch_scratch_2(&t.ch[11]) == 0x01900000u);
    CHECK(nx_gsi_ch_scratch_2(&t.ch[13]) == 0x00900000u);
    CHECK(nx_gsi_ch_scratch_3(0xabcd1234u) == 0x00201234u);
    CHECK(nx_gsi_ch_cmd(12, NX_GSI_CH_START) == 0x0100000cu);
    CHECK(nx_gsi_ev_cmd(2, NX_GSI_EVT_ALLOCATE) == 2u && nx_gsi_ev_cmd(0, NX_GSI_EVT_DE_ALLOC) == 0x0a000000u);
    CHECK(nx_gsi_generic_cmd(11, NX_GSI_GENERIC_ALLOCATE_CHANNEL, NX_GSI_EE_MODEM, 0) == 0x2162u);
    CHECK(nx_gsi_generic_cmd(11, NX_GSI_GENERIC_ALLOCATE_CHANNEL, NX_GSI_EE_MODEM, 0xa5) == 0xa5002162u);
    CHECK(nx_gsi_generic_result(1u << 5) == 0 && nx_gsi_generic_result(2u << 5) == 0);
    CHECK(nx_gsi_generic_result(6u << 5) == NX_IPA_EAGAIN && nx_gsi_generic_result(7u << 5) == NX_IPA_EIO);

    /* Full setup against the synthetic GSI command model. */
    {
        struct Nx729jIpa ipa;
        struct Nx729jGsi g;
        struct Nx729jIpaIo io;
        uint32_t ch_hw_keep = CGSI_CH_C_CNTXT_0_CH_EE | CGSI_CH_C_CNTXT_0_CHID | CGSI_CH_C_CNTXT_0_CHSTATE;
        uint32_t ev_hw_keep = CGSI_EV_CH_E_CNTXT_0_EV_EVCHID | CGSI_EV_CH_E_CNTXT_0_EV_EE |
                              CGSI_EV_CH_E_CNTXT_0_EV_CHSTATE;
        fixture_reset();
        io = fixture_io();
        memset(&ipa, 0, sizeof ipa);
        ipa.io = io;
        CHECK(nx729j_ipa_configure(&ipa) == 0);
        CHECK(nx729j_gsi_init(&g, io, ring_img, 0x81700000ull, sizeof ring_img) == 0);
        CHECK(nx729j_gsi_setup(&g) == 0);
        CHECK(!fx.bad_offset);
        CHECK(g.n.channels == 14 && g.n.evt_rings == 14);
        CHECK(gsi_reg(CGSI_CNTXT_INTSET) == 1u);
        CHECK(gsi_reg(CGSI_CNTXT_TYPE_IRQ_MSK) == (NX_GSI_IRQ_GLOB_EE | NX_GSI_IRQ_GENERAL));
        CHECK(gsi_reg(CGSI_CNTXT_GLOB_IRQ_EN) == NX_GSI_ERROR_INT);
        CHECK(gsi_reg(CGSI_CNTXT_GSI_IRQ_EN) == (NX_GSI_BUS_ERROR | NX_GSI_CMD_FIFO_OVRFLOW | NX_GSI_MCS_STACK_OVRFLOW));
        CHECK(gsi_reg(CGSI_CNTXT_SRC_CH_IRQ_MSK) == 0 && gsi_reg(CGSI_CNTXT_SRC_EV_CH_IRQ_MSK) == 0);
        CHECK(gsi_reg(CGSI_CNTXT_SRC_IEOB_IRQ_MSK) == 0 && gsi_reg(CGSI_ERROR_LOG) == 0);
        for (unsigned id = 0; id < NX_GSI_CHANNEL_COUNT_MAX; id++) {
            const struct nx_gsi_channel *c = &g.t.ch[id];
            uint32_t v;
            if (!c->defined) continue;
            v = gsi_reg(CGSI_CH_C_CNTXT_0 + id * CGSI_CH_C_CNTXT_0_STRIDE);
            CHECK((v & ~ch_hw_keep) == nx_gsi_ch_cntxt_0(c) && nx_gsi_state(v) == NX_GSI_STATE_ALLOCATED);
            CHECK(gsi_reg(CGSI_CH_C_CNTXT_1 + id * CGSI_CH_C_CNTXT_1_STRIDE) == nx_gsi_ch_cntxt_1(c));
            CHECK(gsi_reg(CGSI_CH_C_CNTXT_2 + id * CGSI_CH_C_CNTXT_2_STRIDE) == (uint32_t)(0x81700000ull + g.place.offset[id]));
            CHECK(gsi_reg(CGSI_CH_C_CNTXT_3 + id * CGSI_CH_C_CNTXT_3_STRIDE) == 0);
            CHECK(gsi_reg(CGSI_CH_C_QOS + id * CGSI_CH_C_QOS_STRIDE) == nx_gsi_ch_qos(c));
            CHECK(gsi_reg(CGSI_CH_C_SCRATCH_2 + id * CGSI_CH_C_SCRATCH_2_STRIDE) == nx_gsi_ch_scratch_2(c));
            CHECK(gsi_reg(CGSI_CH_C_SCRATCH_3 + id * CGSI_CH_C_SCRATCH_3_STRIDE) == 0x00201234u);
        }
        for (unsigned ring = 0; ring < 4; ring++) {
            uint32_t v = gsi_reg(CGSI_EV_CH_E_CNTXT_0 + ring * CGSI_EV_CH_E_CNTXT_0_STRIDE);
            uint32_t ev_base = (uint32_t)(0x81700000ull + g.place.evt_offset[ring]);
            uint32_t count = ring == 2 ? 512u : 256u;
            CHECK((v & ~ev_hw_keep) == nx_gsi_ev_cntxt_0() && nx_gsi_ev_state(v) == NX_GSI_STATE_ALLOCATED);
            CHECK(gsi_reg(CGSI_EV_CH_E_CNTXT_1 + ring * CGSI_EV_CH_E_CNTXT_1_STRIDE) == nx_gsi_ev_cntxt_1(count));
            CHECK(gsi_reg(CGSI_EV_CH_E_CNTXT_2 + ring * CGSI_EV_CH_E_CNTXT_2_STRIDE) == ev_base);
            CHECK(gsi_reg(CGSI_EV_CH_E_CNTXT_3 + ring * CGSI_EV_CH_E_CNTXT_3_STRIDE) == 0);
            CHECK(gsi_reg(CGSI_EV_CH_E_CNTXT_8 + ring * CGSI_EV_CH_E_CNTXT_8_STRIDE) == nx_gsi_ev_cntxt_8());
            for (unsigned k = 9; k <= 13; k++)
                CHECK(gsi_reg(CGSI_EV_CH_E_CNTXT_0 + ring * CGSI_EV_CH_E_CNTXT_0_STRIDE + (k * 4u)) == 0);
            CHECK(gsi_reg(CGSI_EV_CH_E_DOORBELL_0 + ring * CGSI_EV_CH_E_DOORBELL_0_STRIDE) ==
                  ev_base + (count - 1u) * NX_GSI_ELEMENT);
        }
        CHECK(nx729j_gsi_channel_start(&g, 12) == 0);
        CHECK(nx_gsi_state(gsi_reg(CGSI_CH_C_CNTXT_0 + 12u * CGSI_CH_C_CNTXT_0_STRIDE)) == NX_GSI_STATE_STARTED);
        CHECK(gsi_reg(CGSI_CNTXT_SRC_IEOB_IRQ_MSK) == 1u);
        CHECK(gsi_reg(CGSI_CNTXT_TYPE_IRQ_MSK) == (NX_GSI_IRQ_GLOB_EE | NX_GSI_IRQ_GENERAL | NX_GSI_IRQ_IEOB));
        CHECK(nx729j_gsi_channel_start(&g, 0) == NX_IPA_EINVAL);

        /* IEOB interrupt path. */
        gsi_set(CGSI_CNTXT_SRC_IEOB_IRQ, 1u << 1);
        gsi_set(CGSI_CNTXT_TYPE_IRQ, NX_GSI_IRQ_IEOB);
        nx729j_gsi_interrupt(&g);
        CHECK((g.ieob_pending & (1u << 1)) != 0);
        CHECK((g.ieob_enabled & (1u << 1)) == 0 && (g.ieob_enabled & 1u) != 0);
        CHECK(gsi_reg(CGSI_CNTXT_SRC_IEOB_IRQ) == 0);
        /* generic command with GP_INT1 completion */
        {
            int result = 99;
            CHECK(nx729j_gsi_generic_command(&g, 11, NX_GSI_GENERIC_ENABLE_FLOW_CONTROL, 0x5a, &result) == 0);
            CHECK(result == 0);
            CHECK(gsi_reg(CGSI_CNTXT_GLOB_IRQ_EN) == NX_GSI_ERROR_INT);
        }
        CHECK(nx729j_gsi_channel_start(&g, 12) == NX_IPA_EINVAL);   /* already started */
    }

    /* Disabled GSI_STATUS is rejected. */
    {
        struct Nx729jIpa ipa;
        struct Nx729jGsi g;
        fixture_reset();
        memset(&ipa, 0, sizeof ipa);
        ipa.io = fixture_io();
        CHECK(nx729j_ipa_configure(&ipa) == 0);
        CHECK(nx729j_gsi_init(&g, ipa.io, ring_img, 0x81700000ull, sizeof ring_img) == 0);
        gsi_set(CGSI_GSI_STATUS, 0);
        gsi_set(CGSI_CNTXT_TYPE_IRQ, 0);
        CHECK(nx729j_gsi_setup(&g) == NX_IPA_EIO);
    }
}

static void setup_commands_test(void)
{
    struct Nx729jIpa ipa;
    struct Nx729jGsi g;
    struct Nx729jIpaCmd cmd;
    struct Nx729jIpaIo io;
    uint32_t ev_base = (uint32_t)(0x81700000ull + 0x7000u);
    uint32_t tre_base = (uint32_t)(0x81700000ull + 0x6000u);

    fixture_reset();
    io = fixture_io();
    memset(&ipa, 0, sizeof ipa);
    ipa.io = io;
    ipa.zero_virt = zero_img;
    ipa.zero_addr = 0x9b0a0000u;
    CHECK(nx729j_ipa_configure(&ipa) == 0);
    CHECK(nx729j_gsi_init(&g, io, ring_img, 0x81700000ull, sizeof ring_img) == 0);
    CHECK(nx729j_gsi_setup(&g) == 0);
    CHECK(nx729j_ipa_cmd_init(&cmd, &ipa, &g, dma_img, 0x90000000ull, sizeof dma_img) == 0);
    CHECK(cmd.channel == 12 && cmd.tre_count == 256 && cmd.evt_ring == 0);
    CHECK(get_le(dma_img + 0x2000) == 0 && get_le(dma_img + 0x2008) == 0x9004);
    CHECK(get_le(dma_img + 0x2010) == 0x90002000u);
    CHECK(nx729j_ipa_cmd_init(&cmd, &ipa, &g, dma_img, 0x90000008ull, sizeof dma_img) == NX_IPA_ENOMEM);
    CHECK(nx729j_ipa_cmd_init(&cmd, &ipa, &g, dma_img, 0x90000000ull, 100) == NX_IPA_ENOMEM);
    CHECK(nx729j_ipa_cmd_init(&cmd, &ipa, &g, dma_img, 0x90000000ull, sizeof dma_img) == 0);

    fx.gsi = &g;
    fx.auto_complete_commands = 1;
    CHECK(nx729j_ipa_setup_commands(&cmd) == 0);
    CHECK(!fx.bad_offset);
    CHECK(fx.cmd_completions == 2);
    CHECK(ipa_reg(CIPA_LOCAL_PKT_PROC_CNTXT) == 0x1b50u);
    CHECK(ipa_reg(CIPA_ENDP_INIT_AGGR + 16u * CIPA_ENDP_INIT_AGGR_STRIDE) == 0x50d1);
    CHECK(ipa_reg(CIPA_ENDP_STATUS + 2u * CIPA_ENDP_STATUS_STRIDE) == 0x2d);
    CHECK(nx_gsi_state(gsi_reg(CGSI_CH_C_CNTXT_0 + 12u * CGSI_CH_C_CNTXT_0_STRIDE)) == NX_GSI_STATE_STARTED);
    /* Ring TRE 0 (first mem command) and TRE 3 (last mem command). */
    CHECK(nx_ipa_rd64(ring_img + g.place.offset[12] + 0 * 16) == 0x90000000ull);
    CHECK((ring_img[g.place.offset[12] + 8] | ring_img[g.place.offset[12] + 9] << 8) == NX_IPA_CMD_HDR_INIT_LOCAL);
    CHECK(get_le(ring_img + g.place.offset[12] + 12) == ((NX_IPA_RE_IMMD_CMD << 16) | NX_IPA_TRE_CHAIN));
    CHECK((ring_img[g.place.offset[12] + 3 * 16 + 8] | ring_img[g.place.offset[12] + 3 * 16 + 9] << 8) == NX_IPA_CMD_DMA_SHARED_MEM);
    CHECK(get_le(ring_img + g.place.offset[12] + 3 * 16 + 12) ==
          ((NX_IPA_RE_IMMD_CMD << 16) | NX_IPA_TRE_IEOT | NX_IPA_TRE_BEI));
    /* TRE 4 is the first table init command (V4 routing init). */
    CHECK((ring_img[g.place.offset[12] + 4 * 16 + 8] | ring_img[g.place.offset[12] + 4 * 16 + 9] << 8) == NX_IPA_CMD_IP_V4_ROUTING_INIT);
    CHECK(nx_ipa_rd32(ring_img + g.place.offset[12] + 4 * 16) == 0x90000000u + 4u * 32u);
    CHECK(get_le(ring_img + g.place.offset[12] + 11 * 16 + 12) ==
          ((NX_IPA_RE_IMMD_CMD << 16) | NX_IPA_TRE_IEOT | NX_IPA_TRE_BEI));
    CHECK((ring_img[g.place.evt_offset[0] + 0 * 16 + 15]) == 12);
    CHECK((ring_img[g.place.evt_offset[0] + 1 * 16 + 15]) == 12);
    CHECK(nx_ipa_rd32(ring_img + g.place.evt_offset[0] + 1 * 16) == tre_base + 11u * 16u);
    CHECK(g.evt_index[0] == 2);
    CHECK(g.ch_index[12] == 12);
    CHECK(gsi_reg(CGSI_EV_CH_E_DOORBELL_0) == ev_base + 1u * 16u);
    CHECK(gsi_reg(CGSI_CH_C_DOORBELL_0 + 12u * CGSI_CH_C_DOORBELL_0_STRIDE) == tre_base + 12u * 16u);

    {
        struct nx_ipa_imm_cmd one = nx_ipa_cmd_ip_packet_tag_status();
        CHECK(nx729j_ipa_cmd_run(&cmd, &one, 0) == NX_IPA_EINVAL);
        CHECK(nx729j_ipa_cmd_run(&cmd, &one, 9) == NX_IPA_EINVAL);
    }
}

static void interrupt_uc_tests(void)
{
    struct Nx729jIpa ipa;
    fixture_reset();
    memset(&ipa, 0, sizeof ipa);
    ipa.io = fixture_io();
    ipa.retention = fixture_retention;
    CHECK(nx729j_ipa_configure(&ipa) == 0);
    CHECK(ipa.irq_enabled == 0x0cu && ipa_reg(CIPA_IPA_IRQ_EN) == 0x0cu);

    /* uC power held once, then INIT_COMPLETED response loads it and asks for retention. */
    nx729j_ipa_modem_starting(&ipa);
    nx729j_ipa_modem_starting(&ipa);
    CHECK(ipa.uc_powered == 1 && ipa.uc_power_held_once == 1);
    shared_set(ipa.mem_offset + 0x1000u + NX_IPA_UC_RESPONSE, NX_IPA_UC_RESPONSE_INIT_COMPLETED);
    ipa_set(CIPA_IPA_IRQ_STTS, 1u << NX_IPA_IRQ_UC_1);
    nx729j_ipa_interrupt(&ipa);
    CHECK(ipa.uc_loaded == 1 && ipa.uc_powered == 0 && ipa.uc_load_count == 1);
    CHECK(ipa.last_uc_response == NX_IPA_UC_RESPONSE_INIT_COMPLETED);
    CHECK(fx.retention_calls == 1 && fx.retention_enabled == 1);
    CHECK(ipa_reg(CIPA_IPA_IRQ_STTS) == 0);

    /* A duplicate INIT_COMPLETED while not powered does not reload or retain again. */
    ipa_set(CIPA_IPA_IRQ_STTS, 1u << NX_IPA_IRQ_UC_1);
    nx729j_ipa_interrupt(&ipa);
    CHECK(ipa.uc_load_count == 1 && fx.retention_calls == 1);

    /* uC event interrupt: LOG_INFO is recorded and harmless. */
    shared_set(ipa.mem_offset + 0x1000u + NX_IPA_UC_EVENT, NX_IPA_UC_EVENT_LOG_INFO);
    ipa_set(CIPA_IPA_IRQ_STTS, 1u << NX_IPA_IRQ_UC_0);
    nx729j_ipa_interrupt(&ipa);
    CHECK(ipa.last_uc_event == NX_IPA_UC_EVENT_LOG_INFO && ipa_reg(CIPA_IPA_IRQ_STTS) == 0);

    /* uC panic writes ERR_FATAL and interrupts the uC. */
    nx729j_ipa_uc_panic(&ipa);
    CHECK((get_le(shared_img + ipa.mem_offset + 0x1000u + NX_IPA_UC_COMMAND) & 0xffu) == NX_IPA_UC_COMMAND_ERR_FATAL);
    CHECK(get_le(shared_img + ipa.mem_offset + 0x1000u + NX_IPA_UC_RESPONSE) == 0);
    CHECK(fx.uc_intr_writes == 1 && ipa_reg(CIPA_IPA_IRQ_UC) == CIPA_IPA_IRQ_UC_UC_INTR);
    CHECK(fx.delay_us_total >= 100);

    /* TX_SUSPEND mask/unit and IRQ type toggle. */
    nx729j_ipa_suspend_enable(&ipa, 23, 1);
    CHECK(ipa_reg(CIPA_IRQ_SUSPEND_EN) == (1u << 23));
    CHECK(ipa.irq_enabled == (0x0cu | (1u << NX_IPA_IRQ_TX_SUSPEND)));
    nx729j_ipa_suspend_enable(&ipa, 16, 1);
    CHECK(ipa_reg(CIPA_IRQ_SUSPEND_EN) == ((1u << 23) | (1u << 16)));
    nx729j_ipa_suspend_enable(&ipa, 23, 0);
    CHECK(ipa_reg(CIPA_IRQ_SUSPEND_EN) == (1u << 16));
    CHECK(ipa.irq_enabled & (1u << NX_IPA_IRQ_TX_SUSPEND));
    nx729j_ipa_suspend_enable(&ipa, 16, 0);
    CHECK(ipa_reg(CIPA_IRQ_SUSPEND_EN) == 0);
    CHECK(ipa.irq_enabled == 0x0cu);
    CHECK(ipa.suspend_enabled == 0);
}

static void qmi_tests(void)
{
    uint8_t b[NX_QMI_INIT_DRIVER_REQ_MAX];
    struct nx_qmi_msg m;
    struct nx_qmi_handshake h;
    struct nx_qmi_step s;
    uint16_t l;
    const uint8_t *v;
    size_t n;
    uint32_t tlv;

#define TLV32(t, which) (nx_qmi_find(&m, (t), &l) && l >= 4u * ((which) + 1u) ? nx_qmi_le32(nx_qmi_find(&m, (t), &l) + 4u * (which)) : 0xdeadbeefu)
    memset(b, 0, sizeof b);
    n = nx_qmi_init_driver_req(b, sizeof b, 0x1234, 0x10u, 0);
    CHECK(n == 171 && n <= NX_QMI_INIT_DRIVER_REQ_MAX);
    CHECK(b[0] == NX_QMI_REQUEST && b[1] == 0x34 && b[2] == 0x12 && b[3] == NX_QMI_INIT_DRIVER);
    CHECK((uint16_t)(b[5] | b[6] << 8) == 164);
    CHECK(nx_qmi_parse(b, n, &m) && m.type == NX_QMI_REQUEST && m.id == NX_QMI_INIT_DRIVER && m.txn == 0x1234);
    CHECK(TLV32(0x10, 0) == 3u);
    CHECK(TLV32(0x11, 0) == 0x1718u && TLV32(0x11, 1) == 0x1957u);
    CHECK(TLV32(0x12, 0) == 0x1538u && TLV32(0x12, 1) == 10u);
    CHECK(TLV32(0x13, 0) == 0x1678u && TLV32(0x13, 1) == 10u);
    CHECK(TLV32(0x14, 0) == 0x1318u && TLV32(0x15, 0) == 0x1418u);
    CHECK(TLV32(0x16, 0) == 0x38a8u && TLV32(0x16, 1) == 0xd48u);
    CHECK(TLV32(0x17, 0) == 24u);
    v = nx_qmi_find(&m, 0x18, &l);
    CHECK(v && l == 1 && v[0] == 0);
    CHECK(TLV32(0x19, 0) == 0x1b50u && TLV32(0x19, 1) == 0x266fu);
    CHECK(!nx_qmi_find(&m, 0x1a, &l));
    CHECK(TLV32(0x1b, 0) == 0x1498u && TLV32(0x1b, 1) == 10u);
    CHECK(TLV32(0x1c, 0) == 0x15d8u && TLV32(0x1c, 1) == 10u);
    CHECK(TLV32(0x1d, 0) == 0x1298u && TLV32(0x1e, 0) == 0x1398u);
    CHECK(TLV32(0x1f, 0) == 0x2878u && TLV32(0x20, 0) == 0x70u);
    CHECK(TLV32(0x21, 0) == 0x3880u && TLV32(0x22, 0) == 0x30u);
    v = nx_qmi_find(&m, 0x23, &l);
    CHECK(v && l == 10 && nx_qmi_le32(v) == 0x2ce0u && nx_qmi_le32(v + 4) == 52u * 16u &&
          v[8] == 128u && v[9] == 179u);
    CHECK(!nx_qmi_find(&m, 0x24, &l) && !nx_qmi_find(&m, 0x25, &l));
    n = nx_qmi_init_driver_req(b, sizeof b, 1, 0x10u, 1);
    CHECK(n == 171 && nx_qmi_parse(b, n, &m));
    v = nx_qmi_find(&m, 0x18, &l);
    CHECK(v && l == 1 && v[0] == 1);
    CHECK(nx_qmi_init_driver_req(b, 100, 1, 0x10u, 0) == 0);
#undef TLV32

    {
        const uint8_t rsp[] = { 0x02, 0x34, 0x12, 0x20, 0x00, 0x07, 0x00, 0x02, 0x04, 0x00, 0, 0, 0, 0 };
        CHECK(nx_qmi_success_rsp(b, sizeof b, 0x1234, NX_QMI_INDICATION_REGISTER) == sizeof(rsp));
        CHECK(memcmp(b, rsp, sizeof rsp) == 0);
        const uint8_t ind[] = { 0x04, 0x05, 0x00, 0x22, 0x00, 0x07, 0x00, 0x02, 0x04, 0x00, 0, 0, 0, 0 };
        CHECK(nx_qmi_init_complete_ind(b, sizeof b, 5) == sizeof(ind));
        CHECK(memcmp(b, ind, sizeof ind) == 0);
    }
    {
        const uint8_t ok[] = { 0x02, 0x02, 0x01, 0x21, 0x00, 25, 0x00,
                               0x02, 0x04, 0x00, 0, 0, 0, 0,
                               0x10, 0x04, 0x00, 23, 0, 0, 0,
                               0x11, 0x04, 0x00, 22, 0, 0, 0,
                               0x12, 0x01, 0x00, 1 };
        struct nx_qmi_init_driver_rsp r;
        CHECK(nx_qmi_parse(ok, sizeof(ok), &m) && nx_qmi_init_driver_rsp_parse(&m, &r));
        CHECK(r.ok && r.error == 0 && r.has_ctrl && r.ctrl_end_pt == 23 && r.has_default &&
              r.default_end_pt == 22 && r.has_pending && r.pending == 1);
        const uint8_t bad[] = { 0x02, 0x02, 0x01, 0x21, 0x00, 7, 0x00, 0x02, 0x04, 0x00, 1, 0, 0x10, 0 };
        CHECK(nx_qmi_parse(bad, sizeof(bad), &m) && nx_qmi_init_driver_rsp_parse(&m, &r) &&
              !r.ok && r.error == 0x10 && !r.has_ctrl);
        const uint8_t cut[] = { 0x02, 0x02, 0x01, 0x21, 0x00, 30, 0x00, 0x02 };
        CHECK(!nx_qmi_parse(cut, sizeof(cut), &m));
        const uint8_t wrong[] = { 0x00, 0x01, 0x00, 0x21, 0x00, 0, 0 };
        CHECK(nx_qmi_parse(wrong, sizeof(wrong), &m) && !nx_qmi_init_driver_rsp_parse(&m, &r));
        tlv = nx_qmi_le32(ok + 17);
        CHECK(tlv == 23);
    }

    CHECK(NX_QMI_INIT_DRIVER_TIMEOUT_MS == 60000u);
    CHECK(NX_QMI_QRTR_INSTANCE(NX_HOST_INSTANCE) == 0x101u);
    CHECK(NX_QMI_QRTR_INSTANCE(NX_MODEM_INSTANCE) == 0x201u);
    CHECK(nx_qmi_is_modem_service(0x31, 0x201) && !nx_qmi_is_modem_service(0x31, 0x101));

    nx_qmi_setup(&h);
    CHECK(h.initial_boot && !h.uc_ready && !h.modem_ready);
    nx_qmi_on_init_driver_success(&h);
    s = nx_qmi_ready_step(&h); CHECK(!s.send_init_complete && !s.start_modem);
    nx_qmi_on_driver_init_complete_answered(&h);
    s = nx_qmi_ready_step(&h); CHECK(!s.send_init_complete && !s.start_modem);
    nx_qmi_on_indication_register_answered(&h);
    s = nx_qmi_ready_step(&h); CHECK(s.send_init_complete && !s.start_modem);
    nx_qmi_indication_sent(&h);
    s = nx_qmi_ready_step(&h); CHECK(!s.send_init_complete && s.start_modem && !h.initial_boot);
    s = nx_qmi_ready_step(&h); CHECK(!s.send_init_complete && !s.start_modem);
    nx_qmi_teardown(&h);
    CHECK(h.uc_ready && !h.initial_boot && !h.modem_ready);
    s = nx_qmi_ready_step(&h); CHECK(!s.start_modem);
    nx_qmi_on_init_driver_success(&h);
    s = nx_qmi_ready_step(&h); CHECK(s.start_modem && !s.send_init_complete);
    nx_qmi_on_indication_register_answered(&h);
    s = nx_qmi_ready_step(&h); CHECK(s.send_init_complete);
}

static void qmap_tests(void)
{
    /* v5.5 SM8550 AP_MODEM endpoint ids/channels and MAPv4 capability flags. */
    CHECK(CIPA_EP_AP_MODEM_TX == 2 && CIPA_EP_AP_MODEM_RX == 3);
    CHECK(cipa_endpoints[CIPA_EP_AP_MODEM_TX].endpoint == NX_IPA_AP_MODEM_TX_ENDPOINT);
    CHECK(cipa_endpoints[CIPA_EP_AP_MODEM_RX].endpoint == NX_IPA_AP_MODEM_RX_ENDPOINT);
    CHECK(cipa_endpoints[CIPA_EP_AP_MODEM_TX].channel == NX_IPA_AP_MODEM_TX_CHANNEL);
    CHECK(cipa_endpoints[CIPA_EP_AP_MODEM_RX].channel == NX_IPA_AP_MODEM_RX_CHANNEL);
    CHECK(cipa_endpoints[CIPA_EP_AP_COMMAND_TX].channel == NX_IPA_AP_COMMAND_TX_CHANNEL);
    CHECK(cipa_endpoints[CIPA_EP_AP_LAN_RX].channel == NX_IPA_AP_LAN_RX_CHANNEL);
    CHECK(nx_ipa_modem_format_valid_default());
    CHECK(nx_ipa_modem_headroom(NX_IPA_DATA_FORMAT_QMAPV4) == 8u);
    CHECK(nx_ipa_modem_headroom(0) == 4u);

    /* Egress MAPv4 frame: flags 0, mux, big-endian IP length, 4-byte zero UL checksum header, IP bytes. */
    uint8_t frame[2048], ip[4] = { 0x45, 0x00, 0x00, 0x14 };
    uint32_t n = nx_ipa_qmap_egress(frame, sizeof frame, ip, sizeof ip, 3, NX_IPA_DATA_FORMAT_QMAPV4);
    CHECK(n == 4 + 4 + 4);
    CHECK(frame[0] == 0 && frame[1] == 3 && frame[2] == 0 && frame[3] == 4);
    CHECK(frame[4] == 0 && frame[5] == 0 && frame[6] == 0 && frame[7] == 0);
    CHECK(memcmp(frame + 8, ip, sizeof ip) == 0);
    /* Bounds and mux checks. */
    CHECK(nx_ipa_qmap_egress(frame, 8, ip, sizeof ip, 1, NX_IPA_DATA_FORMAT_QMAPV4) == 0);
    CHECK(nx_ipa_qmap_egress(frame, sizeof frame, ip, 0, 1, NX_IPA_DATA_FORMAT_QMAPV4) == 0);
    CHECK(nx_ipa_qmap_egress(frame, sizeof frame, ip, sizeof ip, 255, NX_IPA_DATA_FORMAT_QMAPV4) == 0);
    CHECK(nx_ipa_qmap_egress(frame, sizeof frame, ip, 0x10000u, 1, NX_IPA_DATA_FORMAT_QMAPV4) == 0);

    /* Ingress: one MAPv4 aggregate with two packets and DL checksum trailers. */
    uint8_t agg[64];
    memset(agg, 0, sizeof agg);
    agg[0] = 0x00; agg[1] = 1; agg[2] = 0; agg[3] = 4;
    agg[4] = 0x45; agg[5] = 0x11; agg[6] = 0x22; agg[7] = 0x33;
    agg[12] = 0x02; agg[13] = 0x00; agg[14] = 0; agg[15] = 2; agg[16] = 0; agg[17] = 0; /* next: flags=pad2, mux0, len2 */
    uint8_t mux_present[255];
    memset(mux_present, 0, sizeof mux_present);
    mux_present[1] = 1;
    struct nx_ipa_qmap_packet p = nx_ipa_qmap_ingress_next(agg, 20, NX_IPA_DATA_FORMAT_QMAPV4);
    CHECK(p.consumed == 4 + 4 + 8 && !p.command && p.mux_id == 1 && p.ip_len == 4 && p.ip_version == 4);
    CHECK(nx_ipa_qmap_deliverable(&p, mux_present));
    /* MAP command flag and unknown mux are rejected; truncated aggregate returns consumed 0. */
    agg[0] = NX_IPA_MAP_CMD_FLAG;
    p = nx_ipa_qmap_ingress_next(agg, 20, NX_IPA_DATA_FORMAT_QMAPV4);
    CHECK(p.command && !nx_ipa_qmap_deliverable(&p, mux_present));
    agg[0] = 0; agg[1] = 7;
    p = nx_ipa_qmap_ingress_next(agg, 20, NX_IPA_DATA_FORMAT_QMAPV4);
    CHECK(p.mux_id == 7 && !nx_ipa_qmap_deliverable(&p, mux_present));
    p = nx_ipa_qmap_ingress_next(agg, 15, NX_IPA_DATA_FORMAT_QMAPV4);
    CHECK(p.consumed == 0);
    /* Padding trims IP length; length zero ends deaggregation. */
    agg[0] = 2; agg[1] = 1; agg[2] = 0; agg[3] = 4;
    p = nx_ipa_qmap_ingress_next(agg, 20, NX_IPA_DATA_FORMAT_QMAPV4);
    CHECK(p.ip_len == 2 && p.ip_offset == 4);
    agg[2] = 0; agg[3] = 0;
    p = nx_ipa_qmap_ingress_next(agg, 20, NX_IPA_DATA_FORMAT_QMAPV4);
    CHECK(p.consumed == 0);
}

int main(void)
{
    GROUP("board facts and generated v5.5 tables", board_and_tables());
    GROUP("hardware, memory, table and resource configuration", hardware_and_memory());
    GROUP("endpoint flavor/data validation and programming", endpoint_tests());
    GROUP("command payloads and table setup commands", command_and_table_tests());
    GROUP("GSI v5.5 channel/event ring setup", gsi_tests());
    GROUP("command TX endpoint setup", setup_commands_test());
    GROUP("IPA interrupt and uC handshake state", interrupt_uc_tests());
    GROUP("QMI INIT_DRIVER request and INIT_COMPLETE handshake", qmi_tests());
    GROUP("AP_MODEM QMAP MAPv4 framing and endpoint facts", qmap_tests());
    if (failures) printf("FAILURES %d\n", failures);
    else printf("PASS all NX729J IPA v5.5 host checks\n");
    return failures != 0;
}
