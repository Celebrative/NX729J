/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Host model tests for Nx729jIpaData.c: synthetic IPA/GSI registers, a ring
 * block, DMA RX/TX buffers and QMAP MAPv4 frames.  No phone or kernel access.
 */
#include "Nx729jIpaData.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

#define IPA_IMG_SIZE 0x20000u
#define GSI_IMG_SIZE 0x40000u
#define RING_MEM_SIZE 0x10000u
#define RX_MEM_SIZE (4u * 8192u)
#define TX_MEM_SIZE (4u * NX_IPA_DATA_SLOT_BYTES)

static uint8_t ipa_img[IPA_IMG_SIZE];
static uint8_t gsi_img[GSI_IMG_SIZE];
static uint8_t ring_mem[RING_MEM_SIZE] __attribute__((aligned(0x1000)));
static uint8_t rx_mem[RX_MEM_SIZE] __attribute__((aligned(0x1000)));
static uint8_t tx_mem[TX_MEM_SIZE] __attribute__((aligned(0x1000)));

static const uint64_t kRingPhys = 0x81700000ull;
static const uint64_t kRxPhys = 0x90000000ull;
static const uint64_t kTxPhys = 0x91000000ull;

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t reg_get(const uint8_t *img, uint32_t size, uint32_t off)
{
    return off + 4u <= size ? get_le32(img + off) : 0;
}
static void reg_put(uint8_t *img, uint32_t size, uint32_t off, uint32_t v)
{
    if (off + 4u <= size) put_le32(img + off, v);
}
static uint32_t ipa_reg(uint32_t off) { return reg_get(ipa_img, IPA_IMG_SIZE, off); }
static uint32_t gsi_reg(uint32_t off) { return reg_get(gsi_img, GSI_IMG_SIZE, off); }
static void gsi_set(uint32_t off, uint32_t v) { reg_put(gsi_img, GSI_IMG_SIZE, off, v); }

static void gsi_state_update(uint32_t off, uint32_t mask, uint32_t state)
{
    uint32_t v = gsi_reg(off);
    v = (v & ~mask) | (state << __builtin_ctz(mask));
    gsi_set(off, v);
}

static void fake_reg_write(void *ctx, uint32_t offset, uint32_t v)
{
    (void)ctx;
    if (offset == CIPA_IPA_IRQ_CLR) {
        const uint32_t stts = reg_get(ipa_img, IPA_IMG_SIZE, CIPA_IPA_IRQ_STTS);
        reg_put(ipa_img, IPA_IMG_SIZE, CIPA_IPA_IRQ_STTS, stts & ~v);
        return;
    }
    reg_put(ipa_img, IPA_IMG_SIZE, offset, v);
}

static uint32_t fake_reg_read(void *ctx, uint32_t offset)
{
    (void)ctx;
    return reg_get(ipa_img, IPA_IMG_SIZE, offset);
}

static void fake_gsi_write(void *ctx, uint32_t offset, uint32_t v)
{
    (void)ctx;
    if (offset == CGSI_CH_CMD) {
        const uint32_t ch = nx_ipa_decode(CGSI_CH_CMD_CH_CHID, v);
        const uint32_t op = nx_ipa_decode(CGSI_CH_CMD_CH_OPCODE, v);
        const uint32_t ctx0 = CGSI_CH_C_CNTXT_0 + ch * CGSI_CH_C_CNTXT_0_STRIDE;
        uint32_t s = nx_gsi_state(gsi_reg(ctx0));
        if (op == NX_GSI_CH_ALLOCATE) s = NX_GSI_STATE_ALLOCATED;
        else if (op == NX_GSI_CH_START) s = NX_GSI_STATE_STARTED;
        else if (op == NX_GSI_CH_STOP) s = NX_GSI_STATE_STOPPED;
        else if (op == NX_GSI_CH_RESET) s = NX_GSI_STATE_ALLOCATED;
        else if (op == NX_GSI_CH_DE_ALLOC) s = NX_GSI_STATE_NOT_ALLOCATED;
        gsi_state_update(ctx0, CGSI_CH_C_CNTXT_0_CHSTATE, s);
        gsi_set(CGSI_CNTXT_SRC_CH_IRQ, gsi_reg(CGSI_CNTXT_SRC_CH_IRQ) | (1u << ch));
        gsi_set(CGSI_CNTXT_TYPE_IRQ, gsi_reg(CGSI_CNTXT_TYPE_IRQ) | NX_GSI_IRQ_CH_CTRL);
        return;
    }
    if (offset == CGSI_EV_CH_CMD) {
        const uint32_t ring = nx_ipa_decode(CGSI_EV_CH_CMD_EV_CHID, v);
        const uint32_t op = nx_ipa_decode(CGSI_EV_CH_CMD_EV_OPCODE, v);
        const uint32_t ctx0 = CGSI_EV_CH_E_CNTXT_0 + ring * CGSI_EV_CH_E_CNTXT_0_STRIDE;
        uint32_t s = nx_gsi_ev_state(gsi_reg(ctx0));
        if (op == NX_GSI_EVT_ALLOCATE || op == NX_GSI_EVT_RESET) s = NX_GSI_STATE_ALLOCATED;
        else if (op == NX_GSI_EVT_DE_ALLOC) s = NX_GSI_STATE_NOT_ALLOCATED;
        gsi_state_update(ctx0, CGSI_EV_CH_E_CNTXT_0_EV_CHSTATE, s);
        gsi_set(CGSI_CNTXT_SRC_EV_CH_IRQ, gsi_reg(CGSI_CNTXT_SRC_EV_CH_IRQ) | (1u << ring));
        gsi_set(CGSI_CNTXT_TYPE_IRQ, gsi_reg(CGSI_CNTXT_TYPE_IRQ) | NX_GSI_IRQ_EV_CTRL);
        return;
    }
    if (offset == CGSI_CNTXT_SRC_CH_IRQ_CLR) {
        const uint32_t src = gsi_reg(CGSI_CNTXT_SRC_CH_IRQ) & ~v;
        gsi_set(CGSI_CNTXT_SRC_CH_IRQ, src);
        if (!src) gsi_set(CGSI_CNTXT_TYPE_IRQ, gsi_reg(CGSI_CNTXT_TYPE_IRQ) & ~NX_GSI_IRQ_CH_CTRL);
        return;
    }
    if (offset == CGSI_CNTXT_SRC_EV_CH_IRQ_CLR) {
        const uint32_t src = gsi_reg(CGSI_CNTXT_SRC_EV_CH_IRQ) & ~v;
        gsi_set(CGSI_CNTXT_SRC_EV_CH_IRQ, src);
        if (!src) gsi_set(CGSI_CNTXT_TYPE_IRQ, gsi_reg(CGSI_CNTXT_TYPE_IRQ) & ~NX_GSI_IRQ_EV_CTRL);
        return;
    }
    if (offset == CGSI_CNTXT_SRC_IEOB_IRQ_CLR) {
        const uint32_t src = gsi_reg(CGSI_CNTXT_SRC_IEOB_IRQ) & ~v;
        gsi_set(CGSI_CNTXT_SRC_IEOB_IRQ, src);
        if (!src) gsi_set(CGSI_CNTXT_TYPE_IRQ, gsi_reg(CGSI_CNTXT_TYPE_IRQ) & ~NX_GSI_IRQ_IEOB);
        return;
    }
    if (offset >= CGSI_CH_C_CNTXT_0 &&
        offset < CGSI_CH_C_CNTXT_0 + NX_GSI_CHANNEL_COUNT_MAX * CGSI_CH_C_CNTXT_0_STRIDE &&
        (offset - CGSI_CH_C_CNTXT_0) % CGSI_CH_C_CNTXT_0_STRIDE == 0) {
        const uint32_t hw = CGSI_CH_C_CNTXT_0_CH_EE | CGSI_CH_C_CNTXT_0_CHID | CGSI_CH_C_CNTXT_0_CHSTATE;
        const uint32_t old = gsi_reg(offset);
        gsi_set(offset, (v & ~hw) | (old & hw));
        return;
    }
    if (offset >= CGSI_EV_CH_E_CNTXT_0 &&
        offset < CGSI_EV_CH_E_CNTXT_0 + NX_GSI_EVT_RING_COUNT_MAX * CGSI_EV_CH_E_CNTXT_0_STRIDE &&
        (offset - CGSI_EV_CH_E_CNTXT_0) % CGSI_EV_CH_E_CNTXT_0_STRIDE == 0) {
        const uint32_t hw = CGSI_EV_CH_E_CNTXT_0_EV_EVCHID | CGSI_EV_CH_E_CNTXT_0_EV_EE |
                            CGSI_EV_CH_E_CNTXT_0_EV_CHSTATE;
        const uint32_t old = gsi_reg(offset);
        gsi_set(offset, (v & ~hw) | (old & hw));
        return;
    }
    gsi_set(offset, v);
}

static uint32_t fake_gsi_read(void *ctx, uint32_t offset)
{
    (void)ctx;
    return reg_get(gsi_img, GSI_IMG_SIZE, offset);
}

static uint32_t fake_shared_read(void *ctx, uint32_t offset)
{
    (void)ctx; (void)offset;
    return 0;
}

static void fake_shared_write(void *ctx, uint32_t offset, uint32_t v)
{
    (void)ctx; (void)offset; (void)v;
}

static void fake_delay(void *ctx, uint32_t us) { (void)ctx; (void)us; }

static struct Nx729jIpaIo make_io(void)
{
    struct Nx729jIpaIo io;
    memset(&io, 0, sizeof io);
    io.reg_read = fake_reg_read;
    io.reg_write = fake_reg_write;
    io.shared_read = fake_shared_read;
    io.shared_write = fake_shared_write;
    io.gsi_read = fake_gsi_read;
    io.gsi_write = fake_gsi_write;
    io.delay_us = fake_delay;
    return io;
}

static struct Nx729jIpa gIpa;
static struct Nx729jGsi gGsi;
static struct Nx729jIpaRx gRx;
static struct Nx729jIpaData gData;

static void fixture_reset(void)
{
    memset(ipa_img, 0, sizeof ipa_img);
    memset(gsi_img, 0, sizeof gsi_img);
    memset(ring_mem, 0, sizeof ring_mem);
    memset(rx_mem, 0, sizeof rx_mem);
    memset(tx_mem, 0, sizeof tx_mem);
    memset(&gIpa, 0, sizeof gIpa);
    memset(&gGsi, 0, sizeof gGsi);
    memset(&gRx, 0, sizeof gRx);
    memset(&gData, 0, sizeof gData);
    gIpa.io = make_io();
    gIpa.mem_offset = 0x10u;
    put_le32(ipa_img + CIPA_FLAVOR_0, 32u | 16u << 8 | 16u << 16 | 16u << 24);
    put_le32(ipa_img + CIPA_SHARED_MEM_SIZE, 0x1000u | 2u << 16);
    put_le32(gsi_img + CGSI_GSI_STATUS, CGSI_GSI_STATUS_ENABLED);
    put_le32(gsi_img + CGSI_HW_PARAM_2, 14u);
    put_le32(gsi_img + CGSI_HW_PARAM_4, 14u | 8u << 8);
    {
        static const uint32_t channels[] = { 1, 11, 12, 13 };
        for (unsigned i = 0; i < sizeof channels / sizeof channels[0]; i++)
            put_le32(gsi_img + CGSI_CH_C_SCRATCH_3 + channels[i] * CGSI_CH_C_SCRATCH_3_STRIDE, 0xabcd1234u);
    }
    CHECK(nx729j_gsi_init(&gGsi, gIpa.io, ring_mem, kRingPhys, sizeof ring_mem) == NX_IPA_OK);
    CHECK(nx729j_gsi_setup(&gGsi) == NX_IPA_OK);
    /* Hardware event-ring head registers start at each ring base (empty). */
    for (uint32_t ring = 0; ring < 4; ring++)
        gsi_set(CGSI_EV_CH_E_CNTXT_4 + ring * CGSI_EV_CH_E_CNTXT_4_STRIDE,
                (uint32_t)(kRingPhys + gGsi.place.evt_offset[ring]));
}

static int setup_rx(void)
{
    return nx729j_ipa_data_rx_init(&gRx, &gIpa, &gGsi, CIPA_EP_AP_MODEM_RX, rx_mem, kRxPhys, sizeof rx_mem);
}

static int setup_data(uint32_t tx_bytes)
{
    return nx729j_ipa_data_init(&gData, &gIpa, &gGsi, &gRx, tx_mem, kTxPhys, tx_bytes);
}

static void put_rx_event(uint32_t tre_index, uint32_t len, uint32_t chid)
{
    const uint32_t evt_ring = gRx.evt_ring;
    const struct nx_gsi_channel *c = &gGsi.t.ch[gRx.channel];
    const uint32_t tre_base = (uint32_t)(kRingPhys + gGsi.place.offset[gRx.channel]);
    const uint32_t ev_base = (uint32_t)(kRingPhys + gGsi.place.evt_offset[evt_ring]);
    const uint32_t old = gGsi.evt_index[evt_ring];
    const uint32_t ev_off = gGsi.place.evt_offset[evt_ring] + (old % c->event_count) * NX_GSI_ELEMENT;
    uint8_t ev[16];
    memset(ev, 0, sizeof ev);
    put_le32(ev, tre_base + tre_index * NX_GSI_ELEMENT);
    ev[8] = (uint8_t)len; ev[9] = (uint8_t)(len >> 8);
    ev[15] = (uint8_t)chid;
    memcpy(ring_mem + ev_off, ev, sizeof ev);
    gsi_set(CGSI_EV_CH_E_CNTXT_4 + evt_ring * CGSI_EV_CH_E_CNTXT_4_STRIDE,
            ev_base + ((old + 1u) % c->event_count) * NX_GSI_ELEMENT);
    gGsi.ieob_pending |= 1u << evt_ring;
}

static void put_tx_event(uint32_t tre_index)
{
    const uint32_t evt_ring = gData.tx_evt_ring;
    const struct nx_gsi_channel *c = &gGsi.t.ch[gData.tx_channel];
    const uint32_t tre_base = (uint32_t)(kRingPhys + gGsi.place.offset[gData.tx_channel]);
    const uint32_t ev_base = (uint32_t)(kRingPhys + gGsi.place.evt_offset[evt_ring]);
    const uint32_t old = gGsi.evt_index[evt_ring];
    const uint32_t ev_off = gGsi.place.evt_offset[evt_ring] + (old % c->event_count) * NX_GSI_ELEMENT;
    uint8_t ev[16];
    memset(ev, 0, sizeof ev);
    put_le32(ev, tre_base + tre_index * NX_GSI_ELEMENT);
    ev[15] = (uint8_t)gData.tx_channel;
    memcpy(ring_mem + ev_off, ev, sizeof ev);
    gsi_set(CGSI_EV_CH_E_CNTXT_4 + evt_ring * CGSI_EV_CH_E_CNTXT_4_STRIDE,
            ev_base + ((old + 1u) % c->event_count) * NX_GSI_ELEMENT);
    gGsi.ieob_pending |= 1u << evt_ring;
}

struct deliver_state {
    uint32_t count, mux[8], len[8], version[8], first[8];
};
static struct deliver_state gDelivered;

static void deliver_cb(void *context, uint32_t mux, const uint8_t *ip, uint32_t len, uint32_t version)
{
    struct deliver_state *s = (struct deliver_state *)context;
    if (s->count < 8) {
        s->mux[s->count] = mux;
        s->len[s->count] = len;
        s->version[s->count] = version;
        s->first[s->count] = len ? ip[0] : 0;
    }
    s->count++;
}

static void test_validation(void)
{
    fixture_reset();
    CHECK(nx729j_ipa_data_rx_init(&gRx, &gIpa, &gGsi, CIPA_EP_AP_LAN_RX, rx_mem, kRxPhys, sizeof rx_mem) == NX_IPA_EINVAL);
    CHECK(nx729j_ipa_data_rx_init(&gRx, &gIpa, &gGsi, CIPA_EP_AP_MODEM_RX, rx_mem, kRxPhys + 8u, sizeof rx_mem) == NX_IPA_ENOMEM);
    CHECK(nx729j_ipa_data_rx_init(&gRx, &gIpa, &gGsi, CIPA_EP_AP_MODEM_RX, rx_mem, kRxPhys, 8192u) == NX_IPA_OK);
    CHECK(gRx.buffers == 1 && gRx.capacity == 1 && gRx.channel == 1 && gRx.evt_ring == 3);
    CHECK(setup_rx() == NX_IPA_OK);
    CHECK(gRx.buffers == 4 && gRx.capacity == 4 && gRx.buffer_size == 8192 && gRx.dma_offset == NX_IPA_NET_SKB_PAD);
    CHECK(gRx.dma_len == 8192u - NX_IPA_NET_SKB_PAD);
    CHECK(setup_data(sizeof(tx_mem)) == NX_IPA_OK);
    CHECK(gData.tx_channel == 11 && gData.tx_evt_ring == 2 && gData.tx_tre_count == 512);
    CHECK(gData.slots == 4 && gData.tx_capacity == 4 && gData.data_format == NX_IPA_DATA_FORMAT_QMAPV4);
    CHECK(gData.rx == &gRx && gRx.deliver != NULL);
    CHECK(nx729j_ipa_data_mux_add(&gData, 1) == NX_IPA_OK);
    CHECK(nx729j_ipa_data_mux_add(&gData, 1) == NX_IPA_EBUSY);
    CHECK(nx729j_ipa_data_mux_add(&gData, NX_IPA_DATA_MUX_MAX) == NX_IPA_EINVAL);
    CHECK(nx729j_ipa_data_xmit(&gData, 1, (const uint8_t *)"\x45", 1) == NX_IPA_ENXIO);
    CHECK(nx729j_ipa_data_open(&gData) == NX_IPA_EINVAL);   /* not started */
    CHECK(nx729j_ipa_data_start(&gData) == NX_IPA_OK);
    CHECK(nx729j_ipa_data_start(&gData) == NX_IPA_OK);
    CHECK(nx729j_ipa_data_xmit(&gData, 1, (const uint8_t *)"\x45", 1) == NX_IPA_ENXIO);   /* not open */
    CHECK(nx729j_ipa_data_init(&gData, &gIpa, &gGsi, &gRx, tx_mem, kTxPhys + 8u, sizeof(tx_mem)) == NX_IPA_ENOMEM);
    CHECK(nx729j_ipa_data_init(&gData, &gIpa, &gGsi, &gRx, tx_mem, kTxPhys, 64u) == NX_IPA_ENOMEM);
}

static void test_rx_replenish(void)
{
    fixture_reset();
    CHECK(setup_rx() == NX_IPA_OK);
    CHECK(nx729j_ipa_data_rx_enable(&gRx) == NX_IPA_OK);
    CHECK(nx_gsi_state(gsi_reg(CGSI_CH_C_CNTXT_0 + 1u * CGSI_CH_C_CNTXT_0_STRIDE)) == NX_GSI_STATE_STARTED);
    CHECK((ipa_reg(CIPA_IRQ_SUSPEND_EN) & (1u << 23)) != 0);
    CHECK((ipa_reg(CIPA_IPA_IRQ_EN) & (1u << NX_IPA_IRQ_TX_SUSPEND)) != 0);
    CHECK(gRx.outstanding == 4 && gRx.fill == 4 && gRx.free_count == 0);
    for (uint32_t i = 0; i < 4; i++) {
        const uint8_t *tre = ring_mem + gGsi.place.offset[1] + i * NX_GSI_ELEMENT;
        CHECK(nx_ipa_rd64(tre) == kRxPhys + (uint64_t)i * 8192u + NX_IPA_NET_SKB_PAD);
        CHECK((uint32_t)(tre[8] | tre[9] << 8) == gRx.dma_len);
        CHECK(nx_ipa_rd32(tre + 12) == ((NX_IPA_RE_XFER << 16) | NX_IPA_TRE_IEOT));
    }
    CHECK(gRx.tre_buffer[0] == 0 && gRx.tre_buffer[3] == 3);
    CHECK(gsi_reg(CGSI_CH_C_DOORBELL_0 + 1u * CGSI_CH_C_DOORBELL_0_STRIDE) ==
          (uint32_t)(kRingPhys + gGsi.place.offset[1]) + 4u * NX_GSI_ELEMENT);
}

static void test_tx_and_rx(void)
{
    fixture_reset();
    CHECK(setup_rx() == NX_IPA_OK);
    CHECK(setup_data(sizeof(tx_mem)) == NX_IPA_OK);
    CHECK(nx729j_ipa_data_start(&gData) == NX_IPA_OK);
    CHECK(nx729j_ipa_data_mux_add(&gData, 1) == NX_IPA_OK);
    CHECK(nx729j_ipa_data_mux_add(&gData, 2) == NX_IPA_OK);
    gData.mux_deliver = deliver_cb;
    gData.mux_context = &gDelivered;
    CHECK(nx729j_ipa_data_open(&gData) == NX_IPA_OK);
    CHECK(gData.open == 1);
    CHECK(nx729j_ipa_data_open(&gData) == NX_IPA_OK);
    CHECK(nx_gsi_state(gsi_reg(CGSI_CH_C_CNTXT_0 + 11u * CGSI_CH_C_CNTXT_0_STRIDE)) == NX_GSI_STATE_STARTED);
    CHECK(nx_gsi_state(gsi_reg(CGSI_CH_C_CNTXT_0 + 1u * CGSI_CH_C_CNTXT_0_STRIDE)) == NX_GSI_STATE_STARTED);
    CHECK(gData.rx->outstanding == 4);

    const uint8_t ip[20] = { 0x45, 0, 0, 0, 0, 0, 0, 0, 64, 17, 0, 0, 10, 0, 0, 1, 10, 0, 0, 2 };
    CHECK(nx729j_ipa_data_xmit(&gData, 1, ip, sizeof ip) == NX_IPA_OK);
    const uint8_t *frame = tx_mem;
    CHECK(frame[0] == 0 && frame[1] == 1 && frame[2] == 0 && frame[3] == sizeof ip);
    for (unsigned i = 0; i < 4; i++) CHECK(frame[4 + i] == 0);   /* zeroed UL checksum header */
    CHECK(!memcmp(frame + 8, ip, sizeof ip));
    const uint8_t *tre = ring_mem + gGsi.place.offset[11];
    CHECK(nx_ipa_rd64(tre) == kTxPhys);
    CHECK((tre[8] | tre[9] << 8) == 8u + sizeof ip);
    CHECK(nx_ipa_rd32(tre + 12) == ((NX_IPA_RE_XFER << 16) | NX_IPA_TRE_IEOT | NX_IPA_TRE_BEI));
    CHECK(gData.tx_fill == 1 && gData.tx_outstanding == 1 && gData.tx_packets == 1 && gData.tx_bytes == sizeof ip);
    CHECK(gsi_reg(CGSI_CH_C_DOORBELL_0 + 11u * CGSI_CH_C_DOORBELL_0_STRIDE) ==
          (uint32_t)(kRingPhys + gGsi.place.offset[11]) + 1u * NX_GSI_ELEMENT);

    for (unsigned i = 2; i <= 4; i++) CHECK(nx729j_ipa_data_xmit(&gData, 1, ip, sizeof ip) == NX_IPA_OK);
    CHECK(gData.tx_outstanding == 4);
    CHECK(nx729j_ipa_data_xmit(&gData, 1, ip, sizeof ip) == NX_IPA_EBUSY);
    CHECK(gData.tx_busy == 1);

    put_tx_event(0);
    gGsi.ieob_pending |= 1u << gData.tx_evt_ring;
    nx729j_ipa_data_poll(&gData);
    CHECK(gData.tx_outstanding == 3 && gData.tx_bad_events == 0);
    CHECK((gGsi.ieob_pending & (1u << gData.tx_evt_ring)) == 0);
    put_tx_event(1);
    nx729j_ipa_data_poll(&gData);
    CHECK(gData.tx_outstanding == 2);
    CHECK(nx729j_ipa_data_xmit(&gData, 1, ip, sizeof ip) == NX_IPA_OK);
    CHECK(gData.tx_outstanding == 3);

    CHECK(nx729j_ipa_data_xmit(&gData, 3, ip, sizeof ip) == NX_IPA_ENXIO);
    static uint8_t big[2100];
    memset(big, 0x45, sizeof big);
    CHECK(nx729j_ipa_data_xmit(&gData, 1, big, sizeof big) == NX_IPA_E2BIG);

    /* RX delivery through poll(): one buffer carrying two MAPv4 packets (IPv4 mux 1, IPv6 mux 2). */
    const uint32_t b = gRx.tre_buffer[0];
    uint8_t *buf = rx_mem + (uint64_t)b * 8192u + NX_IPA_NET_SKB_PAD;
    memset(buf, 0, 68);
    buf[0] = 0; buf[1] = 1; buf[2] = 0; buf[3] = 20;
    buf[4] = 0x45;
    buf[32] = 0; buf[33] = 2; buf[34] = 0; buf[35] = 24;
    buf[36] = 0x60;
    memset(&gDelivered, 0, sizeof gDelivered);
    put_rx_event(0, 68, gRx.channel);
    gGsi.ieob_pending |= 1u << gRx.evt_ring;
    nx729j_ipa_data_poll(&gData);
    CHECK(gData.rx_frames == 1 && gData.rx_packets == 2 && gDelivered.count == 2);
    CHECK(gDelivered.mux[0] == 1 && gDelivered.len[0] == 20 && gDelivered.version[0] == 4 && gDelivered.first[0] == 0x45);
    CHECK(gDelivered.mux[1] == 2 && gDelivered.len[1] == 24 && gDelivered.version[1] == 6 && gDelivered.first[1] == 0x60);
    CHECK(gData.rx_dropped == 0 && gRx.outstanding == 4 && gRx.delivered == 1 && gRx.bytes == 68);

    /* A truncated/unknown mux aggregate is dropped without crashing; command flag is dropped too. */
    memset(buf, 0, 68);
    buf[0] = NX_IPA_MAP_CMD_FLAG; buf[1] = 1; buf[2] = 0; buf[3] = 20; buf[4] = 0x45;
    memset(&gDelivered, 0, sizeof gDelivered);
    put_rx_event(0, 32, gRx.channel);
    nx729j_ipa_data_poll(&gData);
    CHECK(gDelivered.count == 0 && gData.rx_dropped == 1 && gRx.outstanding == 4);
}

int main(void)
{
    test_validation();
    test_rx_replenish();
    test_tx_and_rx();
    if (failures) { printf("FAIL %d checks failed\n", failures); return 1; }
    puts("PASS Nx729jIpaData host tests");
    return 0;
}
