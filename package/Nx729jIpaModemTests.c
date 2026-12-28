/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Host model tests for Nx729jIpaModem.c: synthetic IPA/GSI registers, DMA,
 * SPI attachment, SMP2P setup-ready and a fake QRTR link capturing QMI packets.
 * No phone, kernel or hardware access.
 */
#include "Nx729jIpaModem.h"
#include "Nx729jCellular.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

#define IPA_IMG_SIZE 0x20000u
#define GSI_IMG_SIZE 0x40000u
#define SHARED_IMG_SIZE 0x5000u

static uint8_t ipa_img[IPA_IMG_SIZE];
static uint8_t gsi_img[GSI_IMG_SIZE];
static uint8_t shared_img[SHARED_IMG_SIZE];
static uint8_t zero_mem[0x4000] __attribute__((aligned(4096)));
static uint8_t ring_mem[0x20000] __attribute__((aligned(4096)));
static uint8_t cmd_mem[0x8000] __attribute__((aligned(4096)));

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static struct QcomGlinkChannel gCh;
static Nx729jCellular gCell;
static struct Nx729jIpaModem gBridge;

struct dma_slot {
    int used;
    uint8_t *buf;
    uint64_t phys;
    uint32_t size;
};

typedef struct {
    int fail_map_at;
    int fail_irq_at;
    int map_calls, unmap_calls;
    uint32_t attached[8];
    int attach_calls, attach_failures;
    struct dma_slot dma[4];
    int dma_alloc_calls, dma_free_calls;
    int cache_clean_calls;
    int delay_calls;
    int wake_calls;
    int trace_states[64], trace_errors[64], trace_count;
    int started_callbacks;
    uint16_t sent_txn;
    int sent_count;
    uint8_t sent_packet[512];
    uint32_t sent_length;
    int sent_type, sent_message, sent_dst_node, sent_dst_port, sent_src_port;
    const uint8_t *sent_body;
    uint32_t sent_body_len;
} Fixture;

static Fixture fx;
static struct Nx729jIpaModem *gGsiOwner;

static uint32_t reg_get(const uint8_t *img, uint32_t size, uint32_t off)
{
    if (off + 4u > size) return 0;
    return get_le32(img + off);
}
static void reg_put(uint8_t *img, uint32_t size, uint32_t off, uint32_t v)
{
    if (off + 4u <= size) put_le32(img + off, v);
}

static void gsi_state_update(uint32_t off, uint32_t mask, uint32_t state)
{
    uint32_t v = reg_get(gsi_img, GSI_IMG_SIZE, off);
    v = (v & ~mask) | (state << __builtin_ctz(mask));
    reg_put(gsi_img, GSI_IMG_SIZE, off, v);
}

static void complete_command(void)
{
    struct Nx729jIpaModem *b = gGsiOwner;
    if (!b) return;
    struct Nx729jGsi *g = &b->gsi;
    const uint32_t channel = cipa_endpoints[CIPA_EP_AP_COMMAND_TX].channel;
    if (channel >= NX_GSI_CHANNEL_COUNT_MAX) return;
    const struct nx_gsi_channel *c = &g->t.ch[channel];
    const uint32_t tre_base = (uint32_t)(g->ring_phys + g->place.offset[channel]);
    const uint32_t doorbell = reg_get(gsi_img, GSI_IMG_SIZE, CGSI_CH_C_DOORBELL_0 + channel * CGSI_CH_C_DOORBELL_0_STRIDE);
    const uint32_t tre_index = ((doorbell - tre_base) / NX_GSI_ELEMENT + c->tre_count - 1u) % c->tre_count;
    const uint32_t old = g->evt_index[0];
    const uint32_t ev_off = g->place.evt_offset[0] + (old % c->event_count) * NX_GSI_ELEMENT;
    uint8_t ev[NX_GSI_ELEMENT];
    memset(ev, 0, sizeof ev);
    put_le32(ev, tre_base + tre_index * NX_GSI_ELEMENT);
    ev[15] = (uint8_t)channel;
    if (ev_off + sizeof ev <= sizeof ring_mem) memcpy(ring_mem + ev_off, ev, sizeof ev);
    reg_put(gsi_img, GSI_IMG_SIZE, CGSI_EV_CH_E_CNTXT_4,
            (uint32_t)(g->ring_phys + g->place.evt_offset[0]) + ((old + 1u) % c->event_count) * NX_GSI_ELEMENT);
}

static int fake_map(void *ctx, unsigned window, uint64_t base, uint64_t size, volatile uint8_t **mapped)
{
    Fixture *f = ctx;
    (void)base; (void)size;
    if (f->fail_map_at && f->map_calls + 1 == f->fail_map_at) { f->map_calls++; return -1; }
    f->map_calls++;
    if (window == NxIpaWindowReg) *mapped = ipa_img;
    else if (window == NxIpaWindowShared) *mapped = shared_img;
    else if (window == NxIpaWindowGsi) *mapped = gsi_img;
    else return -1;
    return 0;
}
static void fake_unmap(void *ctx, unsigned window)
{
    Fixture *f = ctx;
    (void)window;
    f->unmap_calls++;
}
static uint32_t fake_read32(void *ctx, unsigned window, const volatile uint8_t *base, uint64_t offset)
{
    (void)ctx; (void)base;
    if (window == NxIpaWindowReg) return reg_get(ipa_img, IPA_IMG_SIZE, (uint32_t)offset);
    if (window == NxIpaWindowShared) return reg_get(shared_img, SHARED_IMG_SIZE, (uint32_t)offset);
    if (window == NxIpaWindowGsi) return reg_get(gsi_img, GSI_IMG_SIZE, (uint32_t)offset);
    return 0;
}
static void fake_write32(void *ctx, unsigned window, volatile uint8_t *base, uint64_t offset64, uint32_t v)
{
    (void)ctx; (void)base;
    const uint32_t offset = (uint32_t)offset64;
    if (window == NxIpaWindowReg) {
        if (offset == CIPA_IPA_IRQ_CLR) {
            const uint32_t stts = reg_get(ipa_img, IPA_IMG_SIZE, CIPA_IPA_IRQ_STTS);
            reg_put(ipa_img, IPA_IMG_SIZE, CIPA_IPA_IRQ_STTS, stts & ~v);
            return;
        }
        reg_put(ipa_img, IPA_IMG_SIZE, offset, v);
        return;
    }
    if (window == NxIpaWindowShared) {
        reg_put(shared_img, SHARED_IMG_SIZE, offset, v);
        return;
    }
    if (window != NxIpaWindowGsi) return;
    if (offset == CGSI_CH_CMD) {
        const uint32_t ch = nx_ipa_decode(CGSI_CH_CMD_CH_CHID, v);
        const uint32_t op = nx_ipa_decode(CGSI_CH_CMD_CH_OPCODE, v);
        const uint32_t ctx0 = CGSI_CH_C_CNTXT_0 + ch * CGSI_CH_C_CNTXT_0_STRIDE;
        uint32_t s = nx_gsi_state(reg_get(gsi_img, GSI_IMG_SIZE, ctx0));
        if (op == NX_GSI_CH_ALLOCATE) s = NX_GSI_STATE_ALLOCATED;
        else if (op == NX_GSI_CH_START) s = NX_GSI_STATE_STARTED;
        else if (op == NX_GSI_CH_STOP) s = NX_GSI_STATE_STOPPED;
        else if (op == NX_GSI_CH_RESET) s = NX_GSI_STATE_ALLOCATED;
        else if (op == NX_GSI_CH_DE_ALLOC) s = NX_GSI_STATE_NOT_ALLOCATED;
        gsi_state_update(ctx0, CGSI_CH_C_CNTXT_0_CHSTATE, s);
        reg_put(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_SRC_CH_IRQ,
                reg_get(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_SRC_CH_IRQ) | (1u << ch));
        reg_put(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_TYPE_IRQ,
                reg_get(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_TYPE_IRQ) | NX_GSI_IRQ_CH_CTRL);
        return;
    }
    if (offset == CGSI_EV_CH_CMD) {
        const uint32_t ring = nx_ipa_decode(CGSI_EV_CH_CMD_EV_CHID, v);
        const uint32_t op = nx_ipa_decode(CGSI_EV_CH_CMD_EV_OPCODE, v);
        const uint32_t ctx0 = CGSI_EV_CH_E_CNTXT_0 + ring * CGSI_EV_CH_E_CNTXT_0_STRIDE;
        uint32_t s = nx_gsi_ev_state(reg_get(gsi_img, GSI_IMG_SIZE, ctx0));
        if (op == NX_GSI_EVT_ALLOCATE || op == NX_GSI_EVT_RESET) s = NX_GSI_STATE_ALLOCATED;
        else if (op == NX_GSI_EVT_DE_ALLOC) s = NX_GSI_STATE_NOT_ALLOCATED;
        gsi_state_update(ctx0, CGSI_EV_CH_E_CNTXT_0_EV_CHSTATE, s);
        reg_put(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_SRC_EV_CH_IRQ,
                reg_get(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_SRC_EV_CH_IRQ) | (1u << ring));
        reg_put(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_TYPE_IRQ,
                reg_get(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_TYPE_IRQ) | NX_GSI_IRQ_EV_CTRL);
        return;
    }
    if (offset == CGSI_CNTXT_SRC_CH_IRQ_CLR) {
        const uint32_t src = reg_get(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_SRC_CH_IRQ) & ~v;
        reg_put(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_SRC_CH_IRQ, src);
        if (!src) reg_put(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_TYPE_IRQ,
                          reg_get(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_TYPE_IRQ) & ~NX_GSI_IRQ_CH_CTRL);
        return;
    }
    if (offset == CGSI_CNTXT_SRC_EV_CH_IRQ_CLR) {
        const uint32_t src = reg_get(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_SRC_EV_CH_IRQ) & ~v;
        reg_put(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_SRC_EV_CH_IRQ, src);
        if (!src) reg_put(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_TYPE_IRQ,
                          reg_get(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_TYPE_IRQ) & ~NX_GSI_IRQ_EV_CTRL);
        return;
    }
    if (offset == CGSI_CNTXT_SRC_IEOB_IRQ_CLR) {
        const uint32_t src = reg_get(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_SRC_IEOB_IRQ) & ~v;
        reg_put(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_SRC_IEOB_IRQ, src);
        if (!src) reg_put(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_TYPE_IRQ,
                          reg_get(gsi_img, GSI_IMG_SIZE, CGSI_CNTXT_TYPE_IRQ) & ~NX_GSI_IRQ_IEOB);
        return;
    }
    if (offset == CGSI_CH_C_DOORBELL_0 + cipa_endpoints[CIPA_EP_AP_COMMAND_TX].channel * CGSI_CH_C_DOORBELL_0_STRIDE) {
        reg_put(gsi_img, GSI_IMG_SIZE, offset, v);
        complete_command();
        return;
    }
    if (offset >= CGSI_CH_C_CNTXT_0 &&
        offset < CGSI_CH_C_CNTXT_0 + NX_GSI_CHANNEL_COUNT_MAX * CGSI_CH_C_CNTXT_0_STRIDE &&
        (offset - CGSI_CH_C_CNTXT_0) % CGSI_CH_C_CNTXT_0_STRIDE == 0) {
        const uint32_t hw = CGSI_CH_C_CNTXT_0_CH_EE | CGSI_CH_C_CNTXT_0_CHID | CGSI_CH_C_CNTXT_0_CHSTATE;
        const uint32_t old = reg_get(gsi_img, GSI_IMG_SIZE, offset);
        reg_put(gsi_img, GSI_IMG_SIZE, offset, (v & ~hw) | (old & hw));
        return;
    }
    if (offset >= CGSI_EV_CH_E_CNTXT_0 &&
        offset < CGSI_EV_CH_E_CNTXT_0 + NX_GSI_EVT_RING_COUNT_MAX * CGSI_EV_CH_E_CNTXT_0_STRIDE &&
        (offset - CGSI_EV_CH_E_CNTXT_0) % CGSI_EV_CH_E_CNTXT_0_STRIDE == 0) {
        const uint32_t hw = CGSI_EV_CH_E_CNTXT_0_EV_EVCHID | CGSI_EV_CH_E_CNTXT_0_EV_EE |
                            CGSI_EV_CH_E_CNTXT_0_EV_CHSTATE;
        const uint32_t old = reg_get(gsi_img, GSI_IMG_SIZE, offset);
        reg_put(gsi_img, GSI_IMG_SIZE, offset, (v & ~hw) | (old & hw));
        return;
    }
    reg_put(gsi_img, GSI_IMG_SIZE, offset, v);
}

static int fake_dma_alloc(void *ctx, uint32_t size, uint32_t alignment, uint64_t *phys, uint8_t **virt)
{
    Fixture *f = ctx;
    int slot = -1;
    for (int i = 0; i < 4; ++i) if (!f->dma[i].used) { slot = i; break; }
    if (slot < 0) return -1;
    uint8_t *buf = NULL;
    uint64_t base = 0;
    if (alignment >= 0x10000u) { buf = ring_mem; base = 0x80000000ull; if (size > sizeof ring_mem) return -1; }
    else if (size <= sizeof zero_mem) { buf = zero_mem; base = 0x90000000ull + (uint64_t)slot * 0x4000ull; }
    else if (size <= sizeof cmd_mem) { buf = cmd_mem; base = 0x90010000ull; }
    else return -1;
    f->dma[slot].used = 1; f->dma[slot].buf = buf; f->dma[slot].phys = base; f->dma[slot].size = size;
    f->dma_alloc_calls++;
    *phys = base;
    *virt = buf;
    return 0;
}
static void fake_dma_free(void *ctx, uint64_t phys, uint8_t *virt, uint32_t size)
{
    Fixture *f = ctx;
    for (int i = 0; i < 4; ++i) {
        if (f->dma[i].used && f->dma[i].buf == virt && f->dma[i].phys == phys && f->dma[i].size == size) {
            f->dma[i].used = 0;
            f->dma_free_calls++;
            return;
        }
    }
}
static void fake_cache_clean(void *ctx, void *address, uint32_t size) { (void)address; (void)size; ((Fixture *)ctx)->cache_clean_calls++; }
static void fake_delay(void *ctx, uint32_t us) { (void)us; ((Fixture *)ctx)->delay_calls++; }
static int fake_attach_irq(void *ctx, uint32_t spi, void (*handler)(void *), void *arg)
{
    Fixture *f = ctx;
    (void)handler; (void)arg;
    f->attach_calls++;
    if (f->fail_irq_at && f->attach_calls == f->fail_irq_at) { f->attach_failures++; return -1; }
    if (f->attach_calls <= 8) f->attached[f->attach_calls - 1] = spi;
    return 0;
}
static void fake_wake(void *ctx) { ((Fixture *)ctx)->wake_calls++; }
static void fake_trace(void *ctx, int state, int error)
{
    Fixture *f = ctx;
    if (f->trace_count < 64) { f->trace_states[f->trace_count] = state; f->trace_errors[f->trace_count] = error; }
    f->trace_count++;
}

static Nx729jIpaModemOps make_ops(void)
{
    Nx729jIpaModemOps ops;
    memset(&ops, 0, sizeof ops);
    ops.context = &fx;
    ops.map_window = fake_map;
    ops.unmap_window = fake_unmap;
    ops.read32 = fake_read32;
    ops.write32 = fake_write32;
    ops.dma_alloc = fake_dma_alloc;
    ops.dma_free = fake_dma_free;
    ops.cache_clean = fake_cache_clean;
    ops.delay_us = fake_delay;
    ops.attach_irq = fake_attach_irq;
    ops.wake = fake_wake;
    ops.trace = fake_trace;
    return ops;
}

static void fake_started(void *context) { (void)context; fx.started_callbacks++; }

static int fake_qrtr_send(void *context, const uint8_t *packet, uint32_t length)
{
    (void)context;
    if (length > sizeof fx.sent_packet) return -1;
    memcpy(fx.sent_packet, packet, length);
    fx.sent_length = length;
    fx.sent_count++;
    fx.sent_txn = 0;
    fx.sent_body = NULL;
    fx.sent_body_len = 0;
    if (length >= QCOM_QRTR_HEADER) {
        fx.sent_type = (int)get_le32(packet + 4);
        fx.sent_src_port = (int)get_le32(packet + 12);
        const uint32_t size = get_le32(packet + 20);
        fx.sent_dst_node = (int)get_le32(packet + 24);
        fx.sent_dst_port = (int)get_le32(packet + 28);
        if (size <= length - QCOM_QRTR_HEADER) {
            fx.sent_body = packet + QCOM_QRTR_HEADER;
            fx.sent_body_len = size;
            if (fx.sent_type == QCOM_QRTR_DATA && size >= 7) fx.sent_message = packet[QCOM_QRTR_HEADER + 3] | packet[QCOM_QRTR_HEADER + 4] << 8;
        }
    }
    return 0;
}

static uint32_t gSmp2pWords[5 + 5 * QCOM_SMP2P_MAX_ENTRIES];

static void build_smp2p(uint32_t ipaValue)
{
    memset(gSmp2pWords, 0, sizeof gSmp2pWords);
    gSmp2pWords[0] = QCOM_SMP2P_MAGIC;
    gSmp2pWords[1] = QCOM_SMP2P_VERSION | (QCOM_SMP2P_FEATURE_SSR_ACK << 8);
    gSmp2pWords[2] = 1u;                 /* remote pid 1, local pid 0 */
    gSmp2pWords[3] = QCOM_SMP2P_MAX_ENTRIES | (1u << 16);
    gSmp2pWords[4] = 0;
    memcpy(&gSmp2pWords[5], "ipa", 4);   /* entry name "ipa" */
    gSmp2pWords[5 + 4] = ipaValue;
}

static void setup_cell(void)
{
    memset(&gCell, 0, sizeof gCell);
    memset(&gCh, 0, sizeof gCh);
    gCh.up = 1;
    qcom_qrtr_init(&gCell.qrtr, 1, fake_qrtr_send, &fx);
    gCell.qrtr_initialized = 1;
    gCell.qrtr_link_up = 1;
    gCell.qrtr.hello_received = 1;
    gCell.qrtr.remote_node = 0x42;
    gCell.ch_qrtr = &gCh;
    build_smp2p(2);
    gCell.smp2p.in = gSmp2pWords;
    gCell.ipa_in_entry = 0;
    gCell.state = NxCellStateBasebandUp;
}

static void fixture_reset(void)
{
    memset(&fx, 0, sizeof fx);
    memset(ipa_img, 0, sizeof ipa_img);
    memset(gsi_img, 0, sizeof gsi_img);
    memset(shared_img, 0, sizeof shared_img);
    memset(zero_mem, 0, sizeof zero_mem);
    memset(ring_mem, 0, sizeof ring_mem);
    memset(cmd_mem, 0, sizeof cmd_mem);
    /* Register model constants from the DTS/table facts: shared memory is
     * 0xb000 bytes at offset 0; flavor 0 has 16 TX pipes and 8 RX pipes from
     * endpoint 16; GSI reports 14 channels and 14 event rings and is enabled. */
    put_le32(ipa_img + CIPA_SHARED_MEM_SIZE, 0x1000u | 2u << 16);
    put_le32(ipa_img + CIPA_FLAVOR_0, 32u | 16u << 8 | 16u << 16 | 16u << 24);
    put_le32(ipa_img + CIPA_COMP_CFG, 1u);
    put_le32(gsi_img + CGSI_GSI_STATUS, CGSI_GSI_STATUS_ENABLED);
    put_le32(gsi_img + CGSI_HW_PARAM_2, 14u);
    put_le32(gsi_img + CGSI_HW_PARAM_4, 14u);
    setup_cell();
    gGsiOwner = NULL;
}

static int bridge_init(void)
{
    Nx729jIpaModemConfig cfg;
    nx729j_ipa_modem_config_defaults(&cfg);
    cfg.on_modem_started = fake_started;
    const Nx729jIpaModemOps ops = make_ops();
    gGsiOwner = &gBridge;
    return nx729j_ipa_modem_init(&gBridge, &cfg, &ops, &gCell);
}

static void test_configure_failure_cleanup(void)
{
    fixture_reset();
    fx.fail_map_at = 2;
    CHECK(bridge_init() == NxIpaModemOk);
    CHECK(nx729j_ipa_modem_configure(&gBridge) == NxIpaModemStateFailed);
    CHECK(gBridge.last_error == NxIpaModemErrMap);
    CHECK(fx.map_calls == 2 && fx.unmap_calls == 1 && fx.dma_alloc_calls == 0);

    fixture_reset();
    fx.fail_irq_at = 2;
    CHECK(bridge_init() == NxIpaModemOk);
    CHECK(nx729j_ipa_modem_configure(&gBridge) == NxIpaModemStateFailed);
    CHECK(gBridge.last_error == NxIpaModemErrIrq);
    CHECK(fx.map_calls == 3 && fx.unmap_calls == 3 && fx.attach_calls == 2 && fx.dma_alloc_calls == 0);
    puts("PASS IPA bridge map/IRQ failure cleanup");
}

static void test_configure_and_setup_timeout(void)
{
    fixture_reset();
    build_smp2p(0);
    CHECK(bridge_init() == NxIpaModemOk);
    CHECK(nx729j_ipa_modem_configure(&gBridge) == NxIpaModemOk);
    CHECK(gBridge.state == NxIpaModemStateConfigured);
    CHECK(fx.map_calls == 3 && fx.attach_calls == 2);
    CHECK(fx.attached[0] == NX729J_IPA_IRQ_SPI && fx.attached[1] == NX729J_GSI_IRQ_SPI);
    CHECK(fx.dma_alloc_calls == 1 && fx.cache_clean_calls == 1);
    CHECK(gBridge.ipa.mem_offset == 0x10u && gBridge.ipa.mem_size == 0x5000u && gBridge.ipa.shared_bytes == NX729J_IPA_SHARED_BYTES);
    CHECK(nx729j_ipa_modem_step(&gBridge, 1000) == NxIpaModemStateWaitingSetupReady);
    CHECK(gBridge.setup_deadline_ms == 1000 + NX729J_IPA_MODEM_SETUP_TIMEOUT_MS);
    CHECK(nx729j_ipa_modem_step(&gBridge, 1000 + NX729J_IPA_MODEM_SETUP_TIMEOUT_MS) == NxIpaModemStateFailed);
    CHECK(gBridge.last_error == NxIpaModemErrSetupTimeout);
    CHECK(fx.unmap_calls == 3 && fx.dma_free_calls == 1);
    puts("PASS IPA configure and setup-ready timeout");
}

static void test_qmi_handshake_and_timeout(void)
{
    fixture_reset();
    CHECK(bridge_init() == NxIpaModemOk);
    CHECK(nx729j_ipa_modem_configure(&gBridge) == NxIpaModemOk);
    CHECK(nx729j_ipa_modem_step(&gBridge, 1000) == NxIpaModemStateSetup);
    CHECK(gBridge.local_service_added == 1);
    CHECK(gBridge.gsi.io.gsi_read != NULL && gBridge.cmd.dma_virt != NULL);
    CHECK(fx.dma_alloc_calls == 3);

    /* IRQ dispatch reaches the core interrupt handlers without touching bad offsets. */
    const uint32_t ipa_irqs_before = gBridge.ipa_irqs, gsi_irqs_before = gBridge.gsi_irqs;
    nx729j_ipa_modem_interrupt(&gBridge, NX729J_IPA_IRQ_SPI);
    nx729j_ipa_modem_interrupt(&gBridge, NX729J_GSI_IRQ_SPI);
    CHECK(fx.wake_calls == 2);
    nx729j_ipa_modem_step(&gBridge, 1100);
    CHECK(gBridge.ipa_irqs == ipa_irqs_before + 1 && gBridge.gsi_irqs == gsi_irqs_before + 1);

    /* The modem IPA service (0x31, instance 0x201 = 0x201) appears. */
    nx729j_ipa_modem_new_server(&gBridge, 0x0b, 0x101, 0x42, 0x77);
    CHECK(!gBridge.modem_service_known);
    nx729j_ipa_modem_new_server(&gBridge, NX_IPA_SERVICE, NX_QMI_QRTR_INSTANCE(NX_MODEM_INSTANCE), 0x42, 0x99);
    CHECK(gBridge.modem_service_known && gBridge.modem_node == 0x42 && gBridge.modem_port == 0x99);
    CHECK(nx729j_ipa_modem_step(&gBridge, 2000) == NxIpaModemStateQmiInitDriverSent);
    CHECK(gBridge.init_driver_sent && gBridge.init_driver_attempts == 1 && gBridge.qmi_deadline_ms == 2000 + NX_QMI_INIT_DRIVER_TIMEOUT_MS);
    CHECK(fx.sent_type == QCOM_QRTR_DATA && fx.sent_dst_node == 0x42 && fx.sent_dst_port == 0x99 && fx.sent_src_port == 0x4000);
    struct nx_qmi_msg req;
    CHECK(nx_qmi_parse(fx.sent_body, fx.sent_body_len, &req));
    CHECK(req.type == NX_QMI_REQUEST && req.id == NX_QMI_INIT_DRIVER);
    const uint16_t init_txn = req.txn;

    /* INIT_DRIVER success response. */
    uint8_t buf[64];
    size_t n = nx_qmi_success_rsp(buf, sizeof buf, init_txn, NX_QMI_INIT_DRIVER);
    CHECK(n > 0);
    nx729j_ipa_modem_qmi(&gBridge, gBridge.local_port, 0x42, 0x99, buf, (uint32_t)n);
    CHECK(gBridge.hs.modem_ready && gBridge.state == NxIpaModemStateQmiModemReady);
    CHECK(gBridge.qmi_responses == 1 && gBridge.qmi_deadline_ms == 0);
    /* Traffic to another local port is ignored. */
    nx729j_ipa_modem_qmi(&gBridge, 0x4100, 0x42, 0x99, buf, (uint32_t)n);
    CHECK(gBridge.qmi_messages == 1);

    /* INDICATION_REGISTER request -> success response, then DRIVER_INIT_COMPLETE. */
    const uint8_t ind_req[7] = {0x00, 0x10, 0x00, 0x20, 0x00, 0x00, 0x00};
    nx729j_ipa_modem_qmi(&gBridge, gBridge.local_port, 0x42, 0x99, ind_req, sizeof ind_req);
    CHECK(gBridge.hs.indication_requested && fx.sent_dst_node == 0x42 && fx.sent_dst_port == 0x99);
    CHECK(fx.sent_length >= 32 + 7 && fx.sent_type == QCOM_QRTR_DATA && fx.sent_message == NX_QMI_INDICATION_REGISTER);
    struct nx_qmi_msg rsp;
    CHECK(nx_qmi_parse(fx.sent_body, fx.sent_body_len, &rsp));
    CHECK(rsp.type == NX_QMI_RESPONSE && rsp.txn == 0x10 && rsp.id == NX_QMI_INDICATION_REGISTER);
    uint16_t err = 1;
    CHECK(nx_qmi_result(&rsp, &err) == 0 && err == 0);

    const uint8_t drv_req[7] = {0x00, 0x11, 0x00, 0x35, 0x00, 0x00, 0x00};
    nx729j_ipa_modem_qmi(&gBridge, gBridge.local_port, 0x42, 0x99, drv_req, sizeof drv_req);
    CHECK(gBridge.hs.uc_ready && gBridge.hs.indication_sent && gBridge.state == NxIpaModemStateStarted);
    CHECK(nx_qmi_parse(fx.sent_body, fx.sent_body_len, &rsp));
    CHECK(rsp.type == NX_QMI_INDICATION && rsp.id == NX_QMI_INIT_COMPLETE);
    CHECK(gBridge.start_calls == 1 && fx.started_callbacks == 1 && gBridge.init_complete_sent == 1);

    /* Teardown and timeout path with a fresh bridge. */
    nx729j_ipa_modem_teardown(&gBridge);
    CHECK(gBridge.state == NxIpaModemStateOff && fx.dma_free_calls == 3 && fx.unmap_calls == 3);
    fixture_reset();
    CHECK(bridge_init() == NxIpaModemOk);
    CHECK(nx729j_ipa_modem_configure(&gBridge) == NxIpaModemOk);
    CHECK(nx729j_ipa_modem_step(&gBridge, 3000) == NxIpaModemStateSetup);
    nx729j_ipa_modem_new_server(&gBridge, NX_IPA_SERVICE, NX_QMI_QRTR_INSTANCE(NX_MODEM_INSTANCE), 0x42, 0x99);
    CHECK(nx729j_ipa_modem_step(&gBridge, 4000) == NxIpaModemStateQmiInitDriverSent);
    CHECK(nx729j_ipa_modem_step(&gBridge, 4000 + NX_QMI_INIT_DRIVER_TIMEOUT_MS) == NxIpaModemStateFailed);
    CHECK(gBridge.last_error == NxIpaModemErrQmiTimeout);
    CHECK(fx.unmap_calls == 3 && fx.dma_free_calls == 3);
    puts("PASS IPA QMI INIT_DRIVER/INIT_COMPLETE handshake and timeout");
}

int main(void)
{
    test_configure_failure_cleanup();
    test_configure_and_setup_timeout();
    test_qmi_handshake_and_timeout();
    if (failures) {
        printf("FAIL %d checks failed\n", failures);
        return 1;
    }
    puts("PASS Nx729jIpaModem host tests");
    return 0;
}
