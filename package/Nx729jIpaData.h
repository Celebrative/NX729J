/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * NX729J SM8550 IPA v5.5 AP_MODEM data path: portable RX/TX GSI engines and
 * QMAP MAPv4 framing over the existing Nx729jIpaCore / Nx729jIpaProto
 * primitives.  Ported from the host-tested QcomBaseband Coachz IPA v4.2 model
 * (coachz_ipa_rx.c / coachz_ipa_modem.c) and applied to the pinned v5.5
 * endpoints: AP_MODEM_TX endpoint 2 channel 11, AP_MODEM_RX endpoint 24
 * channel 1 (Nx729jIpaV55.h).  All hardware access goes through the
 * Nx729jIpa/Nx729jGsi callbacks; buffers are supplied by the board glue.
 *
 * The AP_MODEM RX endpoint has no status element (status_enable = 0): one
 * completed buffer is one aggregated QMAP stream, deaggregated into IP packets
 * and delivered per mux id.  TX copies each QMAP MAPv4 frame into a DMA bounce
 * slot and commits it with one TRE (IEOT|BEI) and a doorbell.  QMAPv4 here
 * means the rmnet MAPv4 data format 0x0d: QMAP header, zeroed 4-byte UL
 * checksum header on egress, 8-byte DL checksum trailer ignored on ingress.
 *
 * Hardware assumptions remain unqualified until a real modem boot with an
 * active data call: apps-SMMU bypass must let GSI reach the physical buffers,
 * the modem must accept QMAPv4 through WDA Set Data Format (coachz_bb_data.h
 * asks QMAPv4 then QMAP), and TRE/event address low-32 arithmetic requires the
 * board allocator to place rings and data buffers below 4 GiB.
 */
#ifndef NX729J_IPA_DATA_H
#define NX729J_IPA_DATA_H

#include <stdint.h>
#include "Nx729jIpaCore.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_IPA_DATA_SLOT_BYTES 2048u
#define NX_IPA_DATA_RX_BATCH 16u
#define NX_IPA_DATA_MAX_BUFFERS 256u
#define NX_IPA_DATA_RX_PAD NX_IPA_NET_SKB_PAD
#define NX_IPA_DATA_MUX_MAX NX_IPA_MAP_MAX_MUX
#define NX_IPA_DATA_DEFAULT_MUX_FIRST 1u
#define NX_IPA_DATA_DEFAULT_MUX_LAST 4u

struct Nx729jIpaRx {
    struct Nx729jIpa *ipa;
    struct Nx729jGsi *gsi;
    const struct cipa_endpoint *e;
    uint32_t channel, evt_ring, tre_count, capacity, outstanding, replenish_count, fill;
    uint32_t buffer_size, dma_len, dma_offset, buffers, free_count;
    uint8_t *buf_virt;
    uint64_t buf_phys;
    uint16_t free_list[NX_IPA_DATA_MAX_BUFFERS];
    uint16_t tre_buffer[NX_IPA_DATA_MAX_BUFFERS];
    uint64_t packets, delivered, dropped, bytes, bad_events;
    void (*deliver)(void *context, const uint8_t *data, uint32_t length, uint32_t metadata);
    void *context;
};

struct Nx729jIpaData {
    struct Nx729jIpa *ipa;
    struct Nx729jGsi *gsi;
    struct Nx729jIpaRx *rx;
    uint32_t started, open, data_format;
    uint32_t tx_channel, tx_evt_ring, tx_tre_count, tx_capacity, tx_fill, tx_outstanding;
    uint8_t *slot_virt;
    uint64_t slot_phys;
    uint32_t slots;
    uint8_t mux_present[NX_IPA_DATA_MUX_MAX];
    void (*mux_deliver)(void *context, uint32_t mux_id, const uint8_t *ip, uint32_t length, uint32_t version);
    void *mux_context;
    uint64_t tx_packets, tx_bytes, tx_dropped, tx_busy, tx_bad_events;
    uint64_t rx_frames, rx_packets, rx_bytes, rx_dropped;
};

/* AP RX engine (status_enable = 0 endpoint such as AP_MODEM_RX). */
int nx729j_ipa_data_rx_init(struct Nx729jIpaRx *rx, struct Nx729jIpa *ipa, struct Nx729jGsi *gsi,
                            unsigned endpoint_name, void *buf_virt, uint64_t buf_phys, uint32_t bytes);
int nx729j_ipa_data_rx_enable(struct Nx729jIpaRx *rx);
unsigned nx729j_ipa_data_rx_poll(struct Nx729jIpaRx *rx);

/* AP_MODEM QMAPv4 data path. */
int nx729j_ipa_data_init(struct Nx729jIpaData *data, struct Nx729jIpa *ipa, struct Nx729jGsi *gsi,
                         struct Nx729jIpaRx *rx, void *slot_virt, uint64_t slot_phys, uint32_t bytes);
int nx729j_ipa_data_start(struct Nx729jIpaData *data);
int nx729j_ipa_data_open(struct Nx729jIpaData *data);
int nx729j_ipa_data_mux_add(struct Nx729jIpaData *data, uint32_t mux_id);
int nx729j_ipa_data_xmit(struct Nx729jIpaData *data, uint32_t mux_id, const uint8_t *ip, uint32_t length);
unsigned nx729j_ipa_data_tx_poll(struct Nx729jIpaData *data);
void nx729j_ipa_data_poll(struct Nx729jIpaData *data);

#ifdef __cplusplus
}
#endif
#endif /* NX729J_IPA_DATA_H */
