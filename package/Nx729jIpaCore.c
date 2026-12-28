/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * NX729J SM8550 IPA v5.5 core implementation.  Hardware access is entirely
 * through Nx729jIpaIo; this file is standalone host-compilable.
 */
#include "Nx729jIpaCore.h"

static inline uint32_t ipa_rd(struct Nx729jIpa *ipa, uint32_t o)
{
    return ipa->io.reg_read(ipa->io.ctx, o);
}
static inline void ipa_wr(struct Nx729jIpa *ipa, uint32_t o, uint32_t v)
{
    ipa->io.reg_write(ipa->io.ctx, o, v);
}
static inline uint32_t shared_rd(struct Nx729jIpa *ipa, uint32_t o)
{
    return ipa->io.shared_read(ipa->io.ctx, o);
}
static inline void shared_wr(struct Nx729jIpa *ipa, uint32_t o, uint32_t v)
{
    ipa->io.shared_write(ipa->io.ctx, o, v);
}
static inline uint32_t gsi_rd(struct Nx729jGsi *g, uint32_t o)
{
    return g->io.gsi_read(g->io.ctx, o);
}
static inline void gsi_wr(struct Nx729jGsi *g, uint32_t o, uint32_t v)
{
    g->io.gsi_write(g->io.ctx, o, v);
}
static inline void ipa_delay(struct Nx729jIpa *ipa, uint32_t us)
{
    if (ipa->io.delay_us) ipa->io.delay_us(ipa->io.ctx, us);
}
static inline void gsi_delay(struct Nx729jGsi *g, uint32_t us)
{
    if (g->io.delay_us) g->io.delay_us(g->io.ctx, us);
}

static inline void dma_wmb(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dmb oshst" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}
static inline void dma_rmb(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dmb oshld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

/* ------------------------------------------------------------------ probe-time configuration */
static void hardware_config(struct Nx729jIpa *ipa)
{
    /* v5.5: no BCR, no TX PA_MASK workaround, no CLKON workaround, no hashing disable. */
    ipa_wr(ipa, CIPA_COMP_CFG, nx_ipa_comp_cfg(ipa_rd(ipa, CIPA_COMP_CFG)));
    ipa_wr(ipa, CIPA_QSB_MAX_WRITES, nx_ipa_qsb_writes_cfg());
    ipa_wr(ipa, CIPA_QSB_MAX_READS, nx_ipa_qsb_reads_cfg());
    /* ipa_qtime_config */
    ipa_wr(ipa, CIPA_TIMERS_XO_CLK_DIV_CFG, 0);
    ipa_wr(ipa, CIPA_QTIME_TIMESTAMP_CFG, nx_ipa_qtime_timestamp_cfg());
    ipa_wr(ipa, CIPA_TIMERS_PULSE_GRAN_CFG, nx_ipa_timers_pulse_gran_cfg());
    ipa_wr(ipa, CIPA_TIMERS_XO_CLK_DIV_CFG, nx_ipa_timers_xo_clk_div_cfg(0));
    ipa_wr(ipa, CIPA_TIMERS_XO_CLK_DIV_CFG, nx_ipa_timers_xo_clk_div_cfg(1));
    /* dcd */
    ipa_wr(ipa, CIPA_IDLE_INDICATION_CFG, nx_ipa_idle_indication_cfg());
}

static int mem_config(struct Nx729jIpa *ipa)
{
    const uint32_t mapped = ipa->shared_bytes ? ipa->shared_bytes : NX729J_IPA_SHARED_BYTES;
    const uint32_t reported = ipa_rd(ipa, CIPA_SHARED_MEM_SIZE);
    const struct nx_ipa_mem_layout m = nx_ipa_mem_layout(reported, mapped);
    const struct cipa_mem *uc_ring;
    ipa->mem_offset = m.mem_offset;
    ipa->mem_size = m.mem_size;
    if (!nx_ipa_mem_size_valid(cipa_mem, CIPA_MEM_COUNT, ipa->mem_size)) return NX_IPA_EINVAL;
    for (unsigned i = 0; i < CIPA_MEM_COUNT; i++) {
        const struct cipa_mem *r = &cipa_mem[i];
        for (unsigned k = 0; k < r->canaries; k++) {
            const uint32_t at = nx_ipa_canary_offset(ipa->mem_offset, r->offset, k);
            if (at + 4u > mapped) return NX_IPA_EINVAL;
            shared_wr(ipa, at, NX_IPA_MEM_CANARY);
        }
    }
    if (ipa->zero_virt) __builtin_memset(ipa->zero_virt, 0, NX_IPA_MEM_MAX);
    uc_ring = nx_ipa_mem_find_default(NX_IPA_MEM_UC_EVENT_RING);
    if (uc_ring && (uc_ring->offset % NX_IPA_UC_EVENT_RING_ALIGN)) return NX_IPA_EINVAL;
    return NX_IPA_OK;
}

static void irq_set(struct Nx729jIpa *ipa, unsigned id, int on)
{
    if (on) ipa->irq_enabled |= 1u << id;
    else ipa->irq_enabled &= ~(1u << id);
    ipa_wr(ipa, CIPA_IPA_IRQ_EN, ipa->irq_enabled);
}

static void interrupt_config(struct Nx729jIpa *ipa)
{
    ipa->irq_enabled = 0;
    ipa_wr(ipa, CIPA_IPA_IRQ_EN, 0);
}

static void uc_config(struct Nx729jIpa *ipa)
{
    ipa->uc_powered = 0;
    ipa->uc_loaded = 0;
    irq_set(ipa, NX_IPA_IRQ_UC_0, 1);
    irq_set(ipa, NX_IPA_IRQ_UC_1, 1);
}

static int endpoint_config(struct Nx729jIpa *ipa)
{
    const uint32_t flavor = ipa_rd(ipa, CIPA_FLAVOR_0);
    const struct nx_ipa_flavor f = nx_ipa_flavor_decode(flavor);
    const unsigned bad = nx_ipa_endpoint_check_default(flavor);
    if (bad) return NX_IPA_EINVAL;
    ipa->available_tx = f.tx_count;
    ipa->available_rx_base = f.rx_base;
    ipa->available_limit = f.limit;
    return NX_IPA_OK;
}

/* ipa_table_config: v5.0+ separates filter/router cache config registers. */
static int table_config(struct Nx729jIpa *ipa)
{
    const uint32_t route_count = nx_ipa_route_count(cipa_mem, CIPA_MEM_COUNT);
    for (unsigned i = 0; i < CIPA_EP_COUNT; i++) {
        const struct cipa_endpoint *e = &cipa_endpoints[i];
        if (!nx_ipa_endpoint_defined(e) || !e->filter) continue;
        /* AP filtered endpoints, then modem filtered endpoints */
        if (e->ee == NX_GSI_EE_AP)
            ipa_wr(ipa, CIPA_ENDP_FILTER_CACHE_CFG + e->endpoint * CIPA_ENDP_FILTER_CACHE_CFG_STRIDE, 0);
    }
    for (unsigned i = 0; i < CIPA_EP_COUNT; i++) {
        const struct cipa_endpoint *e = &cipa_endpoints[i];
        if (!nx_ipa_endpoint_defined(e) || !e->filter) continue;
        if (e->ee != NX_GSI_EE_AP)
            ipa_wr(ipa, CIPA_ENDP_FILTER_CACHE_CFG + e->endpoint * CIPA_ENDP_FILTER_CACHE_CFG_STRIDE, 0);
    }
    for (uint32_t route_id = 0; route_id < route_count; route_id++)
        ipa_wr(ipa, CIPA_ENDP_ROUTER_CACHE_CFG + route_id * CIPA_ENDP_ROUTER_CACHE_CFG_STRIDE, 0);
    return NX_IPA_OK;
}

static int resource_config(struct Nx729jIpa *ipa)
{
    struct nx_ipa_write w[32];
    unsigned n;
    if (!nx_ipa_resource_valid(cipa_resource_src, NX_IPA_RSRC_SRC_TYPES, CIPA_RSRC_GROUP_SRC_COUNT) ||
        !nx_ipa_resource_valid(cipa_resource_dst, NX_IPA_RSRC_DST_TYPES, CIPA_RSRC_GROUP_DST_COUNT))
        return NX_IPA_EINVAL;
    n = nx_ipa_resource_writes(w, (unsigned)(sizeof(w) / sizeof(w[0])));
    if (!n) return NX_IPA_EINVAL;
    for (unsigned i = 0; i < n; i++) ipa_wr(ipa, w[i].offset, w[i].value);
    return NX_IPA_OK;
}

int nx729j_ipa_configure(struct Nx729jIpa *ipa)
{
    int err;
    if (!ipa || !ipa->io.reg_read || !ipa->io.reg_write ||
        !ipa->io.shared_read || !ipa->io.shared_write) return NX_IPA_EINVAL;
    if (!nx_ipa_mem_table_valid_default()) return NX_IPA_EINVAL;
    if (!nx_ipa_endpoint_data_valid_default()) return NX_IPA_EINVAL;
    hardware_config(ipa);
    err = mem_config(ipa);
    if (err) return err;
    if (!nx_ipa_table_mem_valid_default(ipa->mem_offset)) return NX_IPA_EINVAL;
    interrupt_config(ipa);
    uc_config(ipa);
    err = endpoint_config(ipa);
    if (!err) err = table_config(ipa);
    if (!err) err = resource_config(ipa);
    if (err) {
        irq_set(ipa, NX_IPA_IRQ_UC_1, 0);
        irq_set(ipa, NX_IPA_IRQ_UC_0, 0);
    }
    return err;
}

int nx729j_ipa_endpoint_setup(struct Nx729jIpa *ipa)
{
    if (!ipa || !ipa->io.reg_write) return NX_IPA_EINVAL;
    if (!nx_ipa_endpoint_data_valid_default()) return NX_IPA_EINVAL;
    for (unsigned i = 0; i < CIPA_EP_COUNT; i++) {
        const struct cipa_endpoint *e = &cipa_endpoints[i];
        struct nx_ipa_write w[NX_IPA_ENDPOINT_WRITES_MAX];
        unsigned n;
        if (!nx_ipa_endpoint_defined(e) || e->ee != NX_GSI_EE_AP) continue;
        n = nx_ipa_endpoint_program(cipa_endpoints, CIPA_EP_COUNT, i, w, NX_IPA_ENDPOINT_WRITES_MAX);
        if (!n) return NX_IPA_EINVAL;
        for (unsigned k = 0; k < n; k++) ipa_wr(ipa, w[k].offset, w[k].value);
    }
    return NX_IPA_OK;
}

/* ------------------------------------------------------------------ modem/uC side */
void nx729j_ipa_modem_starting(struct Nx729jIpa *ipa)
{
    if (!ipa || ipa->uc_power_held_once) return;
    ipa->uc_power_held_once = 1;
    ipa->uc_powered = 1;
}

static uint32_t uc_shared_offset(const struct cipa_mem *mem, unsigned count, uint32_t mem_offset)
{
    const struct cipa_mem *m = nx_ipa_mem_find(mem, count, NX_IPA_MEM_UC_SHARED);
    return m ? mem_offset + m->offset : 0;
}

static void uc_interrupt(struct Nx729jIpa *ipa, unsigned id)
{
    const uint32_t base = uc_shared_offset(cipa_mem, CIPA_MEM_COUNT, ipa->mem_offset);
    const uint32_t word = shared_rd(ipa, base + (id == NX_IPA_IRQ_UC_0 ? NX_IPA_UC_EVENT : NX_IPA_UC_RESPONSE));
    if (id == NX_IPA_IRQ_UC_0) {
        ipa->last_uc_event = word & 0xffu;
        return;
    }
    ipa->last_uc_response = word & 0xffu;
    if (nx_ipa_uc_response_loads(word, ipa->uc_powered)) {
        ipa->uc_loaded = 1;
        ipa->uc_load_count++;
        if (ipa->retention) (void)ipa->retention(ipa->retention_ctx, 1);
        ipa->uc_powered = 0;   /* drop the proxy vote now that the uC is loaded */
    }
}

void nx729j_ipa_interrupt(struct Nx729jIpa *ipa)
{
    uint32_t pending, mask;
    if (!ipa || !ipa->io.reg_read || !ipa->io.reg_write) return;
    pending = ipa_rd(ipa, CIPA_IPA_IRQ_STTS);
    while ((mask = pending & ipa->irq_enabled)) {
        do {
            const unsigned id = (unsigned)__builtin_ctz(mask);
            mask ^= 1u << id;
            if (id == NX_IPA_IRQ_UC_0 || id == NX_IPA_IRQ_UC_1) {
                ipa_wr(ipa, CIPA_IPA_IRQ_CLR, 1u << id);
                uc_interrupt(ipa, id);
                continue;
            }
            if (id == NX_IPA_IRQ_TX_SUSPEND) {
                const uint32_t units = (ipa->available_limit + 31u) / 32u;
                for (uint32_t unit = 0; unit < units; unit++) {
                    const uint32_t info = ipa_rd(ipa, CIPA_IRQ_SUSPEND_INFO + unit * CIPA_IRQ_SUSPEND_INFO_STRIDE);
                    if (info)
                        ipa_wr(ipa, CIPA_IRQ_SUSPEND_CLR + unit * CIPA_IRQ_SUSPEND_CLR_STRIDE, info);
                }
            }
            ipa_wr(ipa, CIPA_IPA_IRQ_CLR, 1u << id);
        } while (mask);
        pending = ipa_rd(ipa, CIPA_IPA_IRQ_STTS);
    }
    if (pending) ipa_wr(ipa, CIPA_IPA_IRQ_CLR, pending);
}

void nx729j_ipa_uc_panic(struct Nx729jIpa *ipa)
{
    uint32_t base;
    if (!ipa || !ipa->uc_loaded) return;
    base = uc_shared_offset(cipa_mem, CIPA_MEM_COUNT, ipa->mem_offset);
    shared_wr(ipa, base + NX_IPA_UC_COMMAND, NX_IPA_UC_COMMAND_ERR_FATAL);
    shared_wr(ipa, base + NX_IPA_UC_COMMAND_PARAM, 0);
    shared_wr(ipa, base + NX_IPA_UC_COMMAND_PARAM_HI, 0);
    shared_wr(ipa, base + NX_IPA_UC_RESPONSE, 0);
    shared_wr(ipa, base + NX_IPA_UC_RESPONSE_PARAM, 0);
    ipa_wr(ipa, CIPA_IPA_IRQ_UC, CIPA_IPA_IRQ_UC_UC_INTR);
    ipa_delay(ipa, 100);
}

void nx729j_ipa_suspend_enable(struct Nx729jIpa *ipa, uint32_t endpoint, int enable)
{
    uint32_t mask, unit, offset, v;
    uint64_t bit;
    unsigned weight;
    if (endpoint >= 64u) return;
    mask = 1u << (endpoint % 32u);
    unit = endpoint / 32u;
    offset = CIPA_IRQ_SUSPEND_EN + unit * CIPA_IRQ_SUSPEND_EN_STRIDE;
    bit = 1ull << endpoint;
    weight = (unsigned)__builtin_popcountll(ipa->suspend_enabled);
    if (weight == 1u && !enable) irq_set(ipa, NX_IPA_IRQ_TX_SUSPEND, 0);
    v = ipa_rd(ipa, offset);
    v = enable ? v | mask : v & ~mask;
    ipa_wr(ipa, offset, v);
    if (enable) ipa->suspend_enabled |= bit;
    else ipa->suspend_enabled &= ~bit;
    if (!weight && enable) irq_set(ipa, NX_IPA_IRQ_TX_SUSPEND, 1);
}

/* ------------------------------------------------------------------ GSI v5.5 */
static void gsi_type_update(struct Nx729jGsi *g, uint32_t v)
{
    g->type_enabled = v;
    gsi_wr(g, CGSI_CNTXT_TYPE_IRQ_MSK, v);
}

static void gsi_glob_err(struct Nx729jGsi *g)
{
    const uint32_t v = gsi_rd(g, CGSI_ERROR_LOG);
    const uint32_t type = nx_ipa_decode(CGSI_ERROR_LOG_ERR_TYPE, v);
    const uint32_t code = nx_ipa_decode(CGSI_ERROR_LOG_ERR_CODE, v);
    gsi_wr(g, CGSI_ERROR_LOG, 0);
    gsi_wr(g, CGSI_ERROR_LOG_CLR, ~0u);
    if ((type == NX_GSI_ERR_TYPE_CHAN || type == NX_GSI_ERR_TYPE_EVT) && code == NX_GSI_OUT_OF_RESOURCES)
        g->completed = 1;
}

void nx729j_gsi_interrupt(struct Nx729jGsi *g)
{
    uint32_t pending, count = 0;
    if (!g || !g->io.gsi_read || !g->io.gsi_write) return;
    while ((pending = gsi_rd(g, CGSI_CNTXT_TYPE_IRQ))) {
        do {
            const uint32_t bit = pending & (~pending + 1u);
            pending ^= bit;
            if (bit == NX_GSI_IRQ_CH_CTRL) {
                const uint32_t m = gsi_rd(g, CGSI_CNTXT_SRC_CH_IRQ);
                gsi_wr(g, CGSI_CNTXT_SRC_CH_IRQ_CLR, m);
                if (m) g->completed = 1;
            } else if (bit == NX_GSI_IRQ_EV_CTRL) {
                const uint32_t m = gsi_rd(g, CGSI_CNTXT_SRC_EV_CH_IRQ);
                gsi_wr(g, CGSI_CNTXT_SRC_EV_CH_IRQ_CLR, m);
                if (m) g->completed = 1;
            } else if (bit == NX_GSI_IRQ_GLOB_EE) {
                uint32_t v = gsi_rd(g, CGSI_CNTXT_GLOB_IRQ_STTS);
                if (v & NX_GSI_ERROR_INT) gsi_glob_err(g);
                gsi_wr(g, CGSI_CNTXT_GLOB_IRQ_CLR, v);
                v &= ~NX_GSI_ERROR_INT;
                if (v & NX_GSI_GP_INT1) {
                    g->result = nx_gsi_generic_result(gsi_rd(g, CGSI_CNTXT_SCRATCH_0));
                    g->completed = 1;
                }
            } else if (bit == NX_GSI_IRQ_IEOB) {
                const uint32_t m = gsi_rd(g, CGSI_CNTXT_SRC_IEOB_IRQ);
                g->ieob_enabled &= ~m;
                if (!g->ieob_enabled) gsi_type_update(g, g->type_enabled & ~NX_GSI_IRQ_IEOB);
                gsi_wr(g, CGSI_CNTXT_SRC_IEOB_IRQ_MSK, g->ieob_enabled);
                gsi_wr(g, CGSI_CNTXT_SRC_IEOB_IRQ_CLR, m);
                g->ieob_pending |= m;
            } else if (bit == NX_GSI_IRQ_GENERAL) {
                const uint32_t v = gsi_rd(g, CGSI_CNTXT_GSI_IRQ_STTS);
                gsi_wr(g, CGSI_CNTXT_GSI_IRQ_CLR, v);
            }
        } while (pending);
        if (++count > NX_GSI_ISR_MAX_ITER) break;
    }
}

static int gsi_command(struct Nx729jGsi *g, uint32_t reg, uint32_t value)
{
    const uint32_t timeout = g->cmd_timeout_us ? g->cmd_timeout_us : NX_GSI_CMD_TIMEOUT_US;
    g->completed = 0;
    gsi_wr(g, reg, value);
    for (uint32_t waited = 0; waited < timeout; waited += 20u) {
        nx729j_gsi_interrupt(g);
        if (g->completed) return 1;
        gsi_delay(g, 20u);
    }
    nx729j_gsi_interrupt(g);
    return g->completed;
}

static uint32_t ev_state(struct Nx729jGsi *g, uint32_t id)
{
    return nx_gsi_ev_state(gsi_rd(g, CGSI_EV_CH_E_CNTXT_0 + id * CGSI_EV_CH_E_CNTXT_0_STRIDE));
}
static uint32_t ch_state(struct Nx729jGsi *g, uint32_t id)
{
    return nx_gsi_state(gsi_rd(g, CGSI_CH_C_CNTXT_0 + id * CGSI_CH_C_CNTXT_0_STRIDE));
}

static int evt_command(struct Nx729jGsi *g, uint32_t id, uint32_t opcode)
{
    int done;
    gsi_wr(g, CGSI_CNTXT_SRC_EV_CH_IRQ_CLR, ~0u);
    gsi_wr(g, CGSI_CNTXT_SRC_EV_CH_IRQ_MSK, 1u << id);
    gsi_type_update(g, g->type_enabled | NX_GSI_IRQ_EV_CTRL);
    done = gsi_command(g, CGSI_EV_CH_CMD, nx_gsi_ev_cmd(id, opcode));
    gsi_type_update(g, g->type_enabled & ~NX_GSI_IRQ_EV_CTRL);
    gsi_wr(g, CGSI_CNTXT_SRC_EV_CH_IRQ_MSK, 0);
    return done;
}

static int ch_command(struct Nx729jGsi *g, uint32_t id, uint32_t opcode)
{
    int done;
    gsi_wr(g, CGSI_CNTXT_SRC_CH_IRQ_CLR, ~0u);
    gsi_wr(g, CGSI_CNTXT_SRC_CH_IRQ_MSK, 1u << id);
    gsi_type_update(g, g->type_enabled | NX_GSI_IRQ_CH_CTRL);
    done = gsi_command(g, CGSI_CH_CMD, nx_gsi_ch_cmd(id, opcode));
    gsi_type_update(g, g->type_enabled & ~NX_GSI_IRQ_CH_CTRL);
    gsi_wr(g, CGSI_CNTXT_SRC_CH_IRQ_MSK, 0);
    return done;
}

static int ev_transition(struct Nx729jGsi *g, uint32_t id, uint32_t opcode, uint32_t from, uint32_t to)
{
    uint32_t s = ev_state(g, id);
    if (s != from) return NX_IPA_EINVAL;
    (void)evt_command(g, id, opcode);
    if ((s = ev_state(g, id)) == to) return NX_IPA_OK;
    return NX_IPA_EIO;
}

static int ch_transition(struct Nx729jGsi *g, uint32_t id, uint32_t opcode, uint32_t from, uint32_t from2, uint32_t to)
{
    uint32_t s = ch_state(g, id);
    if (s != from && s != from2) return NX_IPA_EINVAL;
    (void)ch_command(g, id, opcode);
    if ((s = ch_state(g, id)) == to) return NX_IPA_OK;
    return NX_IPA_EIO;
}

int nx729j_gsi_generic_command(struct Nx729jGsi *g, uint32_t channel, uint32_t opcode, uint32_t params, int *result)
{
    int done;
    int rc;
    if (!g || !g->io.gsi_read || !g->io.gsi_write || channel >= NX_GSI_CHANNEL_COUNT_MAX) return NX_IPA_EINVAL;
    gsi_wr(g, CGSI_CNTXT_GLOB_IRQ_EN, NX_GSI_ERROR_INT | NX_GSI_GP_INT1);
    {
        const uint32_t scratch = gsi_rd(g, CGSI_CNTXT_SCRATCH_0);
        gsi_wr(g, CGSI_CNTXT_SCRATCH_0, scratch & ~CGSI_CNTXT_SCRATCH_0_GENERIC_EE_RESULT);
    }
    g->result = NX_IPA_OK;
    done = gsi_command(g, CGSI_GENERIC_CMD, nx_gsi_generic_cmd(channel, opcode, NX_GSI_EE_MODEM, params));
    gsi_wr(g, CGSI_CNTXT_GLOB_IRQ_EN, NX_GSI_ERROR_INT);
    if (!done) return NX_IPA_ETIMEDOUT;
    rc = g->result;
    if (result) *result = rc;
    return rc;
}

void nx729j_gsi_evt_ring_doorbell(struct Nx729jGsi *g, uint32_t id, uint32_t index)
{
    const struct nx_gsi_channel *c = NULL;
    uint32_t base;
    if (!g || id >= NX_GSI_EVT_RING_COUNT_MAX) return;
    for (unsigned i = 0; i < NX_GSI_CHANNEL_COUNT_MAX; i++)
        if (g->t.ch[i].defined && g->t.ch[i].evt_ring == id) { c = &g->t.ch[i]; break; }
    if (!c) return;
    g->evt_index[id] = index;
    base = (uint32_t)(g->ring_phys + g->place.evt_offset[id]);
    gsi_wr(g, CGSI_EV_CH_E_DOORBELL_0 + id * CGSI_EV_CH_E_DOORBELL_0_STRIDE,
           base + ((index - 1u) % c->event_count) * NX_GSI_ELEMENT);
}

void nx729j_gsi_channel_doorbell(struct Nx729jGsi *g, uint32_t channel, uint32_t index)
{
    const struct nx_gsi_channel *c;
    uint32_t base;
    if (!g || channel >= NX_GSI_CHANNEL_COUNT_MAX) return;
    c = &g->t.ch[channel];
    if (!c->defined) return;
    g->ch_index[channel] = index;
    base = (uint32_t)(g->ring_phys + g->place.offset[channel]);
    gsi_wr(g, CGSI_CH_C_DOORBELL_0 + channel * CGSI_CH_C_DOORBELL_0_STRIDE,
           base + (index % c->tre_count) * NX_GSI_ELEMENT);
}

void *nx729j_gsi_ring_entry(struct Nx729jGsi *g, uint32_t channel, int event, uint32_t index)
{
    const struct nx_gsi_channel *c;
    uint32_t count, offset;
    if (!g || channel >= NX_GSI_CHANNEL_COUNT_MAX) return NULL;
    c = &g->t.ch[channel];
    if (!c->defined) return NULL;
    count = event ? c->event_count : c->tre_count;
    offset = event ? g->place.evt_offset[c->evt_ring] : g->place.offset[channel];
    return g->ring_virt + offset + (index % count) * NX_GSI_ELEMENT;
}

static void evt_ring_program(struct Nx729jGsi *g, const struct nx_gsi_channel *c)
{
    const uint32_t id = c->evt_ring;
    const uint64_t a = g->ring_phys + g->place.evt_offset[id];
    gsi_wr(g, CGSI_EV_CH_E_CNTXT_0 + id * CGSI_EV_CH_E_CNTXT_0_STRIDE, nx_gsi_ev_cntxt_0());
    gsi_wr(g, CGSI_EV_CH_E_CNTXT_1 + id * CGSI_EV_CH_E_CNTXT_1_STRIDE, nx_gsi_ev_cntxt_1(c->event_count));
    gsi_wr(g, CGSI_EV_CH_E_CNTXT_2 + id * CGSI_EV_CH_E_CNTXT_2_STRIDE, (uint32_t)a);
    gsi_wr(g, CGSI_EV_CH_E_CNTXT_3 + id * CGSI_EV_CH_E_CNTXT_3_STRIDE, (uint32_t)(a >> 32));
    gsi_wr(g, CGSI_EV_CH_E_CNTXT_8 + id * CGSI_EV_CH_E_CNTXT_8_STRIDE, nx_gsi_ev_cntxt_8());
    gsi_wr(g, CGSI_EV_CH_E_CNTXT_9 + id * CGSI_EV_CH_E_CNTXT_9_STRIDE, 0);
    gsi_wr(g, CGSI_EV_CH_E_CNTXT_10 + id * CGSI_EV_CH_E_CNTXT_10_STRIDE, 0);
    gsi_wr(g, CGSI_EV_CH_E_CNTXT_11 + id * CGSI_EV_CH_E_CNTXT_11_STRIDE, 0);
    gsi_wr(g, CGSI_EV_CH_E_CNTXT_12 + id * CGSI_EV_CH_E_CNTXT_12_STRIDE, 0);
    gsi_wr(g, CGSI_EV_CH_E_CNTXT_13 + id * CGSI_EV_CH_E_CNTXT_13_STRIDE, 0);
    nx729j_gsi_evt_ring_doorbell(g, id, g->evt_index[id]);
}

static void channel_program(struct Nx729jGsi *g, uint32_t id)
{
    const struct nx_gsi_channel *c = &g->t.ch[id];
    const uint64_t a = g->ring_phys + g->place.offset[id];
    uint32_t scratch3;
    gsi_wr(g, CGSI_CH_C_CNTXT_0 + id * CGSI_CH_C_CNTXT_0_STRIDE, nx_gsi_ch_cntxt_0(c));
    gsi_wr(g, CGSI_CH_C_CNTXT_1 + id * CGSI_CH_C_CNTXT_1_STRIDE, nx_gsi_ch_cntxt_1(c));
    gsi_wr(g, CGSI_CH_C_CNTXT_2 + id * CGSI_CH_C_CNTXT_2_STRIDE, (uint32_t)a);
    gsi_wr(g, CGSI_CH_C_CNTXT_3 + id * CGSI_CH_C_CNTXT_3_STRIDE, (uint32_t)(a >> 32));
    gsi_wr(g, CGSI_CH_C_QOS + id * CGSI_CH_C_QOS_STRIDE, nx_gsi_ch_qos(c));
    gsi_wr(g, CGSI_CH_C_SCRATCH_0 + id * CGSI_CH_C_SCRATCH_0_STRIDE, 0);
    gsi_wr(g, CGSI_CH_C_SCRATCH_1 + id * CGSI_CH_C_SCRATCH_1_STRIDE, 0);
    gsi_wr(g, CGSI_CH_C_SCRATCH_2 + id * CGSI_CH_C_SCRATCH_2_STRIDE, nx_gsi_ch_scratch_2(c));
    scratch3 = gsi_rd(g, CGSI_CH_C_SCRATCH_3 + id * CGSI_CH_C_SCRATCH_3_STRIDE);
    gsi_wr(g, CGSI_CH_C_SCRATCH_3 + id * CGSI_CH_C_SCRATCH_3_STRIDE, nx_gsi_ch_scratch_3(scratch3));
}

static void channel_teardown_one(struct Nx729jGsi *g, uint32_t id)
{
    const struct nx_gsi_channel *c = &g->t.ch[id];
    uint32_t s;
    if (!c->defined) return;
    (void)ch_transition(g, id, NX_GSI_CH_DE_ALLOC, NX_GSI_STATE_ALLOCATED, NX_GSI_STATE_ALLOCATED,
                        NX_GSI_STATE_NOT_ALLOCATED);
    s = ev_state(g, c->evt_ring);
    if (s == NX_GSI_STATE_ALLOCATED || s == NX_GSI_STATE_ERROR)
        (void)evt_command(g, c->evt_ring, NX_GSI_EVT_RESET);
    (void)ev_transition(g, c->evt_ring, NX_GSI_EVT_DE_ALLOC, NX_GSI_STATE_ALLOCATED, NX_GSI_STATE_NOT_ALLOCATED);
}

static int channel_setup(struct Nx729jGsi *g, uint32_t *out_id)
{
    uint32_t id = 0;
    int err = NX_IPA_OK;
    gsi_wr(g, CGSI_CNTXT_GLOB_IRQ_EN, NX_GSI_ERROR_INT);
    gsi_type_update(g, g->type_enabled | NX_GSI_IRQ_GLOB_EE);
    gsi_wr(g, CGSI_CNTXT_GSI_IRQ_EN, NX_GSI_BUS_ERROR | NX_GSI_CMD_FIFO_OVRFLOW | NX_GSI_MCS_STACK_OVRFLOW);
    gsi_type_update(g, g->type_enabled | NX_GSI_IRQ_GENERAL);
    for (; id < g->n.channels; id++) {
        const struct nx_gsi_channel *c = &g->t.ch[id];
        if (!c->defined) continue;
        if ((err = ev_transition(g, c->evt_ring, NX_GSI_EVT_ALLOCATE, NX_GSI_STATE_NOT_ALLOCATED,
                                 NX_GSI_STATE_ALLOCATED))) goto unwind;
        evt_ring_program(g, c);
        if ((err = ch_transition(g, id, NX_GSI_CH_ALLOCATE, NX_GSI_STATE_NOT_ALLOCATED,
                                 NX_GSI_STATE_NOT_ALLOCATED, NX_GSI_STATE_ALLOCATED))) {
            (void)ev_transition(g, c->evt_ring, NX_GSI_EVT_DE_ALLOC, NX_GSI_STATE_ALLOCATED,
                                NX_GSI_STATE_NOT_ALLOCATED);
            goto unwind;
        }
        channel_program(g, id);
    }
    for (uint32_t i = id; i < NX_GSI_CHANNEL_COUNT_MAX; i++) {
        if (g->t.ch[i].defined) { err = NX_IPA_EINVAL; goto unwind; }
    }
    *out_id = id;
    return NX_IPA_OK;
unwind:
    *out_id = id;
    return err;
}

static void channel_setup_unwind(struct Nx729jGsi *g, uint32_t id)
{
    while (id--) channel_teardown_one(g, id);
    gsi_type_update(g, 0);
    gsi_wr(g, CGSI_CNTXT_GSI_IRQ_EN, 0);
    gsi_wr(g, CGSI_CNTXT_GLOB_IRQ_EN, 0);
}

int nx729j_gsi_init(struct Nx729jGsi *gsi, struct Nx729jIpaIo io, void *ring_virt, uint64_t ring_phys, uint32_t ring_bytes)
{
    uint32_t used;
    int err;
    if (!gsi) return NX_IPA_EINVAL;
    __builtin_memset(gsi, 0, sizeof(*gsi));
    gsi->io = io;
    err = nx_gsi_channel_table(&gsi->t);
    if (err) return err;
    used = nx_gsi_place_rings(&gsi->t, ring_bytes, &gsi->place);
    if (!used || (ring_phys & 0xffffu) || !ring_virt) return NX_IPA_ENOMEM;
    gsi->ring_virt = ring_virt;
    gsi->ring_phys = ring_phys;
    gsi->ring_bytes = ring_bytes;
    __builtin_memset(ring_virt, 0, used);
    gsi->cmd_timeout_us = NX_GSI_CMD_TIMEOUT_US;
    return NX_IPA_OK;
}

int nx729j_gsi_setup(struct Nx729jGsi *gsi)
{
    uint32_t status, hw2, hw4, id = 0;
    struct nx_gsi_counts n;
    int err;
    if (!gsi || !gsi->io.gsi_read || !gsi->io.gsi_write) return NX_IPA_EINVAL;
    status = gsi_rd(gsi, CGSI_GSI_STATUS);
    if (!(status & CGSI_GSI_STATUS_ENABLED)) return NX_IPA_EIO;
    gsi_wr(gsi, CGSI_CNTXT_INTSET, nx_ipa_encode(CGSI_CNTXT_INTSET_INTYPE, 1u));   /* IRQ, not MSI */
    gsi_type_update(gsi, 0);
    gsi_wr(gsi, CGSI_CNTXT_SRC_CH_IRQ_MSK, 0);
    gsi_wr(gsi, CGSI_CNTXT_SRC_EV_CH_IRQ_MSK, 0);
    gsi_wr(gsi, CGSI_CNTXT_GLOB_IRQ_EN, 0);
    gsi_wr(gsi, CGSI_CNTXT_SRC_IEOB_IRQ_MSK, 0);
    gsi_wr(gsi, CGSI_INTER_EE_SRC_CH_IRQ_MSK, 0);
    gsi_wr(gsi, CGSI_INTER_EE_SRC_EV_CH_IRQ_MSK, 0);
    gsi_wr(gsi, CGSI_CNTXT_GSI_IRQ_EN, 0);
    hw2 = gsi_rd(gsi, CGSI_HW_PARAM_2);
    hw4 = gsi_rd(gsi, CGSI_HW_PARAM_4);
    n = nx_gsi_ring_counts(hw2, hw4);
    if (!n.channels || !n.evt_rings) return NX_IPA_EINVAL;
    gsi->n = n;
    gsi_wr(gsi, CGSI_ERROR_LOG, 0);
    err = channel_setup(gsi, &id);
    if (!err) {
        for (uint32_t i = 0; i < NX_GSI_CHANNEL_COUNT_MAX; i++)
            if (gsi->t.ch[i].defined && i >= gsi->n.channels) { err = NX_IPA_EINVAL; break; }
    }
    if (err) channel_setup_unwind(gsi, id);
    return err;
}

int nx729j_gsi_channel_start(struct Nx729jGsi *g, uint32_t id)
{
    const struct nx_gsi_channel *c;
    int first, err;
    if (!g || id >= NX_GSI_CHANNEL_COUNT_MAX) return NX_IPA_EINVAL;
    c = &g->t.ch[id];
    if (!c->defined) return NX_IPA_EINVAL;
    first = !g->ieob_enabled;
    g->ieob_enabled |= 1u << c->evt_ring;
    gsi_wr(g, CGSI_CNTXT_SRC_IEOB_IRQ_MSK, g->ieob_enabled);
    if (first) gsi_type_update(g, g->type_enabled | NX_GSI_IRQ_IEOB);
    err = ch_transition(g, id, NX_GSI_CH_START, NX_GSI_STATE_ALLOCATED, NX_GSI_STATE_STOPPED, NX_GSI_STATE_STARTED);
    if (err) {
        g->ieob_enabled &= ~(1u << c->evt_ring);
        if (!g->ieob_enabled) gsi_type_update(g, g->type_enabled & ~NX_GSI_IRQ_IEOB);
        gsi_wr(g, CGSI_CNTXT_SRC_IEOB_IRQ_MSK, g->ieob_enabled);
    }
    return err;
}

void nx729j_gsi_ieob_enable_one(struct Nx729jGsi *g, uint32_t ring)
{
    int first;
    if (!g || ring >= NX_GSI_EVT_RING_COUNT_MAX) return;
    first = !g->ieob_enabled;
    g->ieob_enabled |= 1u << ring;
    gsi_wr(g, CGSI_CNTXT_SRC_IEOB_IRQ_MSK, g->ieob_enabled);
    if (first) gsi_type_update(g, g->type_enabled | NX_GSI_IRQ_IEOB);
}

/* ------------------------------------------------------------------ command TX channel */
#define NX_IPA_CMD_POOL_SLOT 32u
#define NX_IPA_CMD_TABLE_OFFSET (256u * NX_IPA_CMD_POOL_SLOT)
#define NX_IPA_CMD_DMA_MIN (NX_IPA_CMD_TABLE_OFFSET + 256u)
#define NX_IPA_CMD_WAIT_US 1000000u

int nx729j_ipa_cmd_init(struct Nx729jIpaCmd *c, struct Nx729jIpa *ipa, struct Nx729jGsi *gsi,
                        void *dma_virt, uint64_t dma_phys, uint32_t bytes)
{
    const struct nx_gsi_channel *ch;
    if (!c || !ipa || !gsi) return NX_IPA_EINVAL;
    __builtin_memset(c, 0, sizeof(*c));
    c->ipa = ipa;
    c->gsi = gsi;
    c->channel = cipa_endpoints[CIPA_EP_AP_COMMAND_TX].channel;
    ch = &gsi->t.ch[c->channel];
    if (!ch->defined || !ch->command || ch->tre_count > 256u) return NX_IPA_EINVAL;
    if (!dma_virt || bytes < NX_IPA_CMD_DMA_MIN || (dma_phys & 127u)) return NX_IPA_ENOMEM;
    if (!nx_ipa_cmd_init_valid_default(ipa->mem_offset)) return NX_IPA_EINVAL;
    c->tre_count = ch->tre_count;
    c->evt_ring = ch->evt_ring;
    c->dma_virt = dma_virt;
    c->dma_phys = dma_phys;
    c->dma_bytes = bytes;
    __builtin_memset(dma_virt, 0, NX_IPA_CMD_DMA_MIN);
    nx_ipa_table_init(c->dma_virt + NX_IPA_CMD_TABLE_OFFSET,
                      c->dma_phys + NX_IPA_CMD_TABLE_OFFSET, cipa_mem, CIPA_MEM_COUNT);
    return NX_IPA_OK;
}

static int command_done(struct Nx729jIpaCmd *c, uint32_t last)
{
    struct Nx729jGsi *g = c->gsi;
    const struct nx_gsi_channel *ch = &g->t.ch[c->channel];
    const uint32_t ev_base = (uint32_t)(g->ring_phys + g->place.evt_offset[c->evt_ring]);
    const uint32_t tre_base = (uint32_t)(g->ring_phys + g->place.offset[c->channel]);
    const uint32_t hw = gsi_rd(g, CGSI_EV_CH_E_CNTXT_4 + c->evt_ring * CGSI_EV_CH_E_CNTXT_4_STRIDE);
    const uint32_t index = (hw - ev_base) / NX_GSI_ELEMENT;
    uint32_t old = g->evt_index[c->evt_ring];
    int done = 0;
    if (index == old % ch->event_count) return 0;
    dma_rmb();
    while (old % ch->event_count != index) {
        const uint8_t *ev = nx729j_gsi_ring_entry(g, c->channel, 1, old);
        uint32_t tre;
        if (!ev) return 0;
        tre = (nx_ipa_event_tre(ev) - tre_base) / NX_GSI_ELEMENT;
        if (nx_ipa_event_chid(ev) == c->channel && tre == last % c->tre_count) done = 1;
        old++;
    }
    nx729j_gsi_evt_ring_doorbell(g, c->evt_ring, old);
    return done;
}

int nx729j_ipa_cmd_run(struct Nx729jIpaCmd *c, const struct nx_ipa_imm_cmd *cmds, unsigned count)
{
    struct Nx729jGsi *g;
    uint32_t first, last;
    if (!c || !c->gsi || !c->ipa || !cmds || !count || count > NX_GSI_COMMAND_TRE_MAX) return NX_IPA_EINVAL;
    g = c->gsi;
    first = g->ch_index[c->channel];
    for (unsigned i = 0; i < count; i++) {
        const uint32_t index = first + i;
        const uint32_t slot = index % 256u;
        uint8_t *payload = c->dma_virt + slot * NX_IPA_CMD_POOL_SLOT;
        uint8_t tre[16];
        if (cmds[i].len > NX_IPA_CMD_POOL_SLOT) return NX_IPA_EINVAL;
        __builtin_memset(payload, 0, NX_IPA_CMD_POOL_SLOT);
        for (unsigned k = 0; k < cmds[i].len; k++) payload[k] = cmds[i].payload[k];
        nx_ipa_cmd_tre(tre, c->dma_phys + slot * NX_IPA_CMD_POOL_SLOT, cmds[i].len, cmds[i].opcode,
                       i == count - 1u, 1);
        {
            uint8_t *entry = nx729j_gsi_ring_entry(g, c->channel, 0, index);
            if (!entry) return NX_IPA_EINVAL;
            for (unsigned k = 0; k < 16u; k++) entry[k] = tre[k];
        }
    }
    dma_wmb();
    nx729j_gsi_channel_doorbell(g, c->channel, first + count);
    last = first + count - 1u;
    for (uint32_t waited = 0; waited < NX_IPA_CMD_WAIT_US; waited += 10u) {
        if (command_done(c, last)) return NX_IPA_OK;
        gsi_delay(g, 10u);
    }
    return NX_IPA_ETIMEDOUT;
}

int nx729j_ipa_setup_commands(struct Nx729jIpaCmd *c)
{
    struct nx_ipa_imm_cmd cmds[NX_GSI_COMMAND_TRE_MAX];
    unsigned n;
    int err;
    if (!c || !c->ipa || !c->gsi) return NX_IPA_EINVAL;
    err = nx729j_ipa_endpoint_setup(c->ipa);
    if (err) return err;
    err = nx729j_gsi_channel_start(c->gsi, c->channel);
    if (err) return err;
    n = nx_ipa_mem_setup_cmds(c->ipa->mem_offset, c->ipa->zero_addr, cmds, NX_GSI_COMMAND_TRE_MAX);
    if (!n) return NX_IPA_EINVAL;
    err = nx729j_ipa_cmd_run(c, cmds, n);
    if (err) return err;
    ipa_wr(c->ipa, CIPA_LOCAL_PKT_PROC_CNTXT, nx_ipa_local_pkt_proc_cntxt(c->ipa->mem_offset));
    n = nx_ipa_table_setup_cmds(c->ipa->mem_offset, c->dma_phys + NX_IPA_CMD_TABLE_OFFSET,
                                c->ipa->zero_addr, cmds, NX_GSI_COMMAND_TRE_MAX);
    if (!n) return NX_IPA_EINVAL;
    return nx729j_ipa_cmd_run(c, cmds, n);
}
