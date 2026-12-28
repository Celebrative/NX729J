/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * NX729J SM8550 IPA v5.5 AP_MODEM data path.  See Nx729jIpaData.h.
 *
 * Port notes relative to the QcomBaseband Coachz v4.2 code:
 *   coachz_ipa_rx.c     -> nx729j_ipa_data_rx_{init,enable,poll} + replenish
 *   coachz_ipa_modem.c  -> nx729j_ipa_data_{init,start,open,mux_add,xmit,tx_poll,poll}
 *   coachz_ipa_rx_proto.h / modem_proto.h framing -> Nx729jIpaProto.h inline
 *                         nx_ipa_qmap_egress / nx_ipa_qmap_ingress_next /
 *                         nx_ipa_qmap_deliverable / nx_ipa_modem_format_valid_default
 * Only the no-status AP_MODEM_RX path is implemented here: the AP_LAN_RX
 * status parser of Coachz is not wired, and the existing board setup does not
 * start AP_LAN_RX or set its default route (unchanged from the earlier port).
 */
#include "Nx729jIpaData.h"

#include <string.h>

static inline void data_dma_wmb(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dmb oshst" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline void data_dma_rmb(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dmb oshld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static uint32_t data_gsi_read(struct Nx729jGsi *g, uint32_t offset)
{
    if (!g || !g->io.gsi_read) return 0;
    return g->io.gsi_read(g->io.ctx, offset);
}

/* ipa_endpoint_replenish: queue buffers while TREs and buffers remain; ring the
 * doorbell every NX_IPA_DATA_RX_BATCH entries or as the last available TRE is taken. */
static void rx_replenish(struct Nx729jIpaRx *rx)
{
    struct Nx729jGsi *g = rx->gsi;
    while (rx->outstanding < rx->capacity && rx->free_count) {
        const uint16_t b = rx->free_list[--rx->free_count];
        uint8_t tre[16];
        uint8_t *entry;
        nx_ipa_cmd_tre(tre, rx->buf_phys + (uint64_t)b * rx->buffer_size + rx->dma_offset,
                       rx->dma_len, NX_IPA_CMD_NONE, 1, 0);
        entry = nx729j_gsi_ring_entry(g, rx->channel, 0, rx->fill);
        if (!entry) {
            rx->free_list[rx->free_count++] = b;
            break;
        }
        memcpy(entry, tre, sizeof tre);
        rx->tre_buffer[rx->fill % rx->tre_count] = b;
        rx->fill++;
        rx->outstanding++;
        rx->replenish_count++;
        if (!(rx->replenish_count % NX_IPA_DATA_RX_BATCH) || rx->outstanding == rx->capacity) {
            data_dma_wmb();
            nx729j_gsi_channel_doorbell(g, rx->channel, rx->fill);
        }
    }
}

int nx729j_ipa_data_rx_init(struct Nx729jIpaRx *rx, struct Nx729jIpa *ipa, struct Nx729jGsi *gsi,
                            unsigned endpoint_name, void *buf_virt, uint64_t buf_phys, uint32_t bytes)
{
    const struct cipa_endpoint *e;
    const struct nx_gsi_channel *c;
    uint32_t size, buffers;
    if (!rx || !ipa || !gsi || !buf_virt || endpoint_name >= CIPA_EP_COUNT) return NX_IPA_EINVAL;
    memset(rx, 0, sizeof *rx);
    e = &cipa_endpoints[endpoint_name];
    if (!nx_ipa_endpoint_defined(e) || e->toward_ipa || e->status_enable) return NX_IPA_EINVAL;
    if (e->channel >= NX_GSI_CHANNEL_COUNT_MAX) return NX_IPA_EINVAL;
    c = &gsi->t.ch[e->channel];
    if (!c->defined || c->toward_ipa || c->tre_count > NX_IPA_DATA_MAX_BUFFERS) return NX_IPA_EINVAL;
    size = e->rx_buffer_size;
    if (size <= NX_IPA_DATA_RX_PAD) return NX_IPA_EINVAL;
    buffers = bytes / size;
    if (buffers > NX_IPA_DATA_MAX_BUFFERS) buffers = NX_IPA_DATA_MAX_BUFFERS;
    if (!buffers || (buf_phys & 127u)) return NX_IPA_ENOMEM;
    rx->ipa = ipa;
    rx->gsi = gsi;
    rx->e = e;
    rx->channel = e->channel;
    rx->evt_ring = c->evt_ring;
    rx->tre_count = c->tre_count;
    rx->capacity = nx_gsi_tre_max(c) < buffers ? nx_gsi_tre_max(c) : buffers;
    if (!rx->capacity) return NX_IPA_ENOMEM;
    rx->buffer_size = size;
    rx->dma_offset = NX_IPA_DATA_RX_PAD;
    rx->dma_len = size - NX_IPA_DATA_RX_PAD;
    rx->buffers = buffers;
    rx->buf_virt = (uint8_t *)buf_virt;
    rx->buf_phys = buf_phys;
    for (uint32_t i = 0; i < buffers; i++)
        rx->free_list[i] = (uint16_t)(buffers - 1u - i);
    rx->free_count = buffers;
    return NX_IPA_OK;
}

int nx729j_ipa_data_rx_enable(struct Nx729jIpaRx *rx)
{
    int err;
    if (!rx || !rx->gsi || !rx->ipa || !rx->e || !rx->buffers) return NX_IPA_EINVAL;
    err = nx729j_gsi_channel_start(rx->gsi, rx->channel);
    if (err) return err;
    nx729j_ipa_suspend_enable(rx->ipa, rx->e->endpoint, 1);
    rx_replenish(rx);
    return NX_IPA_OK;
}

unsigned nx729j_ipa_data_rx_poll(struct Nx729jIpaRx *rx)
{
    struct Nx729jGsi *g;
    const struct nx_gsi_channel *c;
    uint32_t ev_base, tre_base, old;
    unsigned completed = 0;
    if (!rx || !rx->gsi || !rx->e || !rx->buffers) return 0;
    g = rx->gsi;
    c = &g->t.ch[rx->channel];
    if (!c->defined) return 0;
    ev_base = (uint32_t)(g->ring_phys + g->place.evt_offset[rx->evt_ring]);
    tre_base = (uint32_t)(g->ring_phys + g->place.offset[rx->channel]);
    old = g->evt_index[rx->evt_ring];
    for (;;) {
        const uint32_t hw = data_gsi_read(g, CGSI_EV_CH_E_CNTXT_4 + rx->evt_ring * CGSI_EV_CH_E_CNTXT_4_STRIDE);
        uint32_t index;
        if (hw < ev_base || (hw - ev_base) / NX_GSI_ELEMENT >= c->event_count) {
            rx->bad_events++;
            break;
        }
        index = (hw - ev_base) / NX_GSI_ELEMENT;
        if (index == old % c->event_count) break;
        data_dma_rmb();
        while (old % c->event_count != index) {
            const uint8_t *ev = nx729j_gsi_ring_entry(g, rx->channel, 1, old);
            if (!ev || !rx->outstanding) {
                rx->bad_events++;
                break;
            }
            const uint32_t tre = (nx_ipa_event_tre(ev) - tre_base) / NX_GSI_ELEMENT;
            const uint32_t len = nx_ipa_event_len((const uint8_t *)ev);
            const uint16_t b = rx->tre_buffer[tre % rx->tre_count];
            if (nx_ipa_event_chid((const uint8_t *)ev) != rx->channel || b >= rx->buffers || len > rx->dma_len) {
                rx->bad_events++;
            } else {
                rx->packets++;
                if (rx->deliver) {
                    rx->delivered++;
                    rx->bytes += len;
                    rx->deliver(rx->context, rx->buf_virt + (uint64_t)b * rx->buffer_size + rx->dma_offset, len, 0);
                } else {
                    rx->dropped++;
                }
            }
            rx->free_list[rx->free_count++] = b;
            rx->outstanding--;
            old++;
            completed++;
        }
        nx729j_gsi_evt_ring_doorbell(g, rx->evt_ring, old);
        rx_replenish(rx);
    }
    g->ieob_pending &= ~(1u << rx->evt_ring);
    nx729j_gsi_ieob_enable_one(g, rx->evt_ring);
    return completed;
}

/* rmnet ingress: deaggregate one received buffer, strip QMAP header and DL checksum trailer, deliver IP by mux id. */
static void data_rx_deliver(void *context, const uint8_t *data, uint32_t length, uint32_t metadata)
{
    struct Nx729jIpaData *d = (struct Nx729jIpaData *)context;
    uint32_t resid = length;
    (void)metadata;
    if (!d) return;
    d->rx_frames++;
    while (resid) {
        const struct nx_ipa_qmap_packet p = nx_ipa_qmap_ingress_next(data, resid, d->data_format);
        if (!p.consumed) {
            if (resid) d->rx_dropped++;
            break;
        }
        if (nx_ipa_qmap_deliverable(&p, d->mux_present) && d->mux_deliver) {
            d->rx_packets++;
            d->rx_bytes += p.ip_len;
            d->mux_deliver(d->mux_context, p.mux_id, data + p.ip_offset, p.ip_len, p.ip_version);
        } else {
            d->rx_dropped++;
        }
        data += p.consumed;
        resid -= p.consumed;
    }
}

int nx729j_ipa_data_init(struct Nx729jIpaData *data, struct Nx729jIpa *ipa, struct Nx729jGsi *gsi,
                         struct Nx729jIpaRx *rx, void *slot_virt, uint64_t slot_phys, uint32_t bytes)
{
    const struct nx_gsi_channel *c;
    uint32_t slots;
    if (!data || !ipa || !gsi || !rx || !rx->e || !rx->buffers) return NX_IPA_EINVAL;
    memset(data, 0, sizeof *data);
    data->ipa = ipa;
    data->gsi = gsi;
    data->rx = rx;
    data->data_format = NX_IPA_DATA_FORMAT_QMAPV4;
    if (!nx_ipa_modem_format_valid_default() ||
        rx->e != &cipa_endpoints[CIPA_EP_AP_MODEM_RX] ||
        rx->channel != NX_IPA_AP_MODEM_RX_CHANNEL ||
        data->data_format != NX_IPA_DATA_FORMAT_QMAPV4)
        return NX_IPA_EINVAL;
    data->tx_channel = cipa_endpoints[CIPA_EP_AP_MODEM_TX].channel;
    if (data->tx_channel >= NX_GSI_CHANNEL_COUNT_MAX) return NX_IPA_EINVAL;
    c = &gsi->t.ch[data->tx_channel];
    if (!c->defined || !c->toward_ipa) return NX_IPA_EINVAL;
    data->tx_evt_ring = c->evt_ring;
    data->tx_tre_count = c->tre_count;
    slots = bytes / NX_IPA_DATA_SLOT_BYTES;
    if (slots > c->tre_count) slots = c->tre_count;
    if (!slot_virt || !slots || (slot_phys & 127u)) return NX_IPA_ENOMEM;
    data->slots = slots;
    data->tx_capacity = nx_gsi_tre_max(c) < slots ? nx_gsi_tre_max(c) : slots;
    data->slot_virt = (uint8_t *)slot_virt;
    data->slot_phys = slot_phys;
    rx->deliver = data_rx_deliver;
    rx->context = data;
    return NX_IPA_OK;
}

int nx729j_ipa_data_start(struct Nx729jIpaData *data)
{
    if (!data || !data->ipa || !data->gsi || !data->rx) return NX_IPA_EINVAL;
    if (data->started) return NX_IPA_OK;
    data->started = 1;
    return NX_IPA_OK;
}

int nx729j_ipa_data_mux_add(struct Nx729jIpaData *data, uint32_t mux_id)
{
    if (!data || mux_id >= NX_IPA_DATA_MUX_MAX) return NX_IPA_EINVAL;
    if (data->mux_present[mux_id]) return NX_IPA_EBUSY;
    data->mux_present[mux_id] = 1;
    return NX_IPA_OK;
}

int nx729j_ipa_data_open(struct Nx729jIpaData *data)
{
    int err;
    if (!data || !data->gsi || !data->rx) return NX_IPA_EINVAL;
    if (!data->started) return NX_IPA_EINVAL;
    if (data->open) return NX_IPA_OK;
    err = nx729j_gsi_channel_start(data->gsi, data->tx_channel);
    if (err) return err;
    err = nx729j_ipa_data_rx_enable(data->rx);
    if (err) return err;
    data->open = 1;
    return NX_IPA_OK;
}

unsigned nx729j_ipa_data_tx_poll(struct Nx729jIpaData *data)
{
    struct Nx729jGsi *g;
    const struct nx_gsi_channel *c;
    uint32_t ev_base, tre_base, old, index;
    unsigned completed = 0;
    if (!data || !data->gsi || !data->tx_tre_count) return 0;
    g = data->gsi;
    c = &g->t.ch[data->tx_channel];
    if (!c->defined) return 0;
    ev_base = (uint32_t)(g->ring_phys + g->place.evt_offset[data->tx_evt_ring]);
    tre_base = (uint32_t)(g->ring_phys + g->place.offset[data->tx_channel]);
    old = g->evt_index[data->tx_evt_ring];
    {
        const uint32_t hw = data_gsi_read(g, CGSI_EV_CH_E_CNTXT_4 + data->tx_evt_ring * CGSI_EV_CH_E_CNTXT_4_STRIDE);
        if (hw < ev_base || (hw - ev_base) / NX_GSI_ELEMENT >= c->event_count) return 0;
        index = (hw - ev_base) / NX_GSI_ELEMENT;
    }
    if (index == old % c->event_count) {
        g->ieob_pending &= ~(1u << data->tx_evt_ring);
        nx729j_gsi_ieob_enable_one(g, data->tx_evt_ring);
        return 0;
    }
    data_dma_rmb();
    while (old % c->event_count != index) {
        const uint8_t *ev = nx729j_gsi_ring_entry(g, data->tx_channel, 1, old);
        if (!ev) {
            data->tx_bad_events++;
            break;
        }
        const uint32_t tre = (nx_ipa_event_tre(ev) - tre_base) / NX_GSI_ELEMENT;
        const uint32_t oldest = data->tx_fill - data->tx_outstanding;
        const uint32_t done = (tre - oldest % data->tx_tre_count + data->tx_tre_count) % data->tx_tre_count + 1u;
        if (nx_ipa_event_chid(ev) != data->tx_channel || done > data->tx_outstanding) {
            data->tx_bad_events++;
        } else {
            data->tx_outstanding -= done;
            completed += done;
        }
        old++;
    }
    nx729j_gsi_evt_ring_doorbell(g, data->tx_evt_ring, old);
    g->ieob_pending &= ~(1u << data->tx_evt_ring);
    nx729j_gsi_ieob_enable_one(g, data->tx_evt_ring);
    return completed;
}

int nx729j_ipa_data_xmit(struct Nx729jIpaData *data, uint32_t mux_id, const uint8_t *ip, uint32_t length)
{
    struct Nx729jGsi *g;
    uint32_t index, slot, len;
    uint8_t *frame, *entry, tre[16];
    if (!data || !data->gsi || !ip || !length) return NX_IPA_EINVAL;
    if (!data->open || mux_id >= NX_IPA_DATA_MUX_MAX || !data->mux_present[mux_id]) {
        data->tx_dropped++;
        return NX_IPA_ENXIO;
    }
    if (data->tx_outstanding >= data->tx_capacity) nx729j_ipa_data_tx_poll(data);
    if (data->tx_outstanding >= data->tx_capacity) {
        data->tx_busy++;
        return NX_IPA_EBUSY;
    }
    g = data->gsi;
    index = data->tx_fill;
    slot = index % data->slots;
    frame = data->slot_virt + (uint64_t)slot * NX_IPA_DATA_SLOT_BYTES;
    len = nx_ipa_qmap_egress(frame, NX_IPA_DATA_SLOT_BYTES, ip, length, mux_id, data->data_format);
    if (!len || len > NX_IPA_DATA_SLOT_BYTES) {
        data->tx_dropped++;
        return NX_IPA_E2BIG;
    }
    nx_ipa_cmd_tre(tre, data->slot_phys + (uint64_t)slot * NX_IPA_DATA_SLOT_BYTES, len, NX_IPA_CMD_NONE, 1, 1);
    entry = nx729j_gsi_ring_entry(g, data->tx_channel, 0, index);
    if (!entry) {
        data->tx_dropped++;
        return NX_IPA_EIO;
    }
    memcpy(entry, tre, sizeof tre);
    data->tx_fill++;
    data->tx_outstanding++;
    data_dma_wmb();
    nx729j_gsi_channel_doorbell(g, data->tx_channel, data->tx_fill);
    data->tx_packets++;
    data->tx_bytes += length;
    return NX_IPA_OK;
}

void nx729j_ipa_data_poll(struct Nx729jIpaData *data)
{
    struct Nx729jGsi *g;
    if (!data || !data->gsi || !data->open || !data->rx) return;
    g = data->gsi;
    if (g->ieob_pending & (1u << data->rx->evt_ring)) {
        g->ieob_pending &= ~(1u << data->rx->evt_ring);
        (void)nx729j_ipa_data_rx_poll(data->rx);
    }
    if (g->ieob_pending & (1u << data->tx_evt_ring)) {
        g->ieob_pending &= ~(1u << data->tx_evt_ring);
        (void)nx729j_ipa_data_tx_poll(data);
    }
}
