/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Portable NX729J SM8550 IPA v5.5 decisions, ported from Linux mainline
 * drivers/net/ipa (pinned commit 741be8d29b7ed4f9410ff8e70589e93b816f150a) and
 * the QcomBaseband Coachz IPA v4.2 model.  All numeric register/mask values
 * come from the generated Nx729jIpaV55.h table; nothing here invents offsets.
 *
 * Board facts from the NX729J vendor DTS (package/firmware/nx729j.dts) and the
 * matching mainline sm8550.dtsi layout:
 *   vendor ipa@3e00000 : ipa-base 0x3e00000/0x84000, qcom,ipa-cfg-offset 0x140000
 *   mainline ipa-reg    : 0x3f40000/0x10000 (vendor base + cfg offset)
 *   mainline ipa-shared : 0x3f50000/0x5000 (25-region table ends at 0x4fe8)
 *   gsi-base            : 0x3e04000/0xfc000
 *   interrupts          : IPA SPI 0x28e, GSI SPI 0x1b0
 *   apps SMMU stream    : 0x4a0 (WLAN 0x4a1, uC 0x4a2, 11AD 0x4a4)
 *   ipa_fws PAS ID      : 0x0f
 *   ipa_fw_region       : 0x9b080000/0x10000
 *   ipa_gsi_region      : 0x9b090000/0xa000
 *   q6 smem size        : 0xb000
 *   qcom,ipa-hw-ver     : 0x18 (IPA v5.5)
 */
#ifndef NX729J_IPA_PROTO_H
#define NX729J_IPA_PROTO_H

#include <stddef.h>
#include <stdint.h>
#include "Nx729jIpaV55.h"

/* ------------------------------------------------------------------ NX729J board / DTS facts */
#define NX729J_IPA_VENDOR_PA        0x03e00000u
#define NX729J_IPA_VENDOR_BYTES     0x00084000u
#define NX729J_IPA_CFG_OFFSET       0x00140000u
#define NX729J_IPA_REG_PA           0x03f40000u
#define NX729J_IPA_REG_BYTES        0x00010000u
#define NX729J_IPA_SHARED_PA        0x03f50000u
#define NX729J_IPA_SHARED_BYTES     0x00005000u
#define NX729J_IPA_GSI_PA           0x03e04000u
#define NX729J_IPA_GSI_BYTES        0x000fc000u
#define NX729J_IPA_IRQ_SPI         0x28eu
#define NX729J_GSI_IRQ_SPI         0x1b0u
#define NX729J_IPA_SMMU_AP_STREAM  0x4a0u
#define NX729J_IPA_SMMU_WLAN_STREAM 0x4a1u
#define NX729J_IPA_SMMU_UC_STREAM  0x4a2u
#define NX729J_IPA_SMMU_11AD_STREAM 0x4a4u
#define NX729J_IPA_FWS_PAS_ID      0x0fu
#define NX729J_IPA_FW_REGION_PA     0x9b080000u
#define NX729J_IPA_FW_REGION_BYTES  0x00010000u
#define NX729J_IPA_GSI_REGION_PA    0x9b090000u
#define NX729J_IPA_GSI_REGION_BYTES 0x0000a000u
#define NX729J_IPA_Q6_SMEM_BYTES    0x0000b000u
#define NX729J_IPA_HW_VERSION       0x18u

/* Negative errno values used without pulling kernel headers into host builds. */
enum {
    NX_IPA_OK = 0,
    NX_IPA_EIO = -5,
    NX_IPA_ENXIO = -6,
    NX_IPA_E2BIG = -7,
    NX_IPA_EAGAIN = -11,
    NX_IPA_ENOMEM = -12,
    NX_IPA_EBUSY = -16,
    NX_IPA_EINVAL = -22,
    NX_IPA_ENOSPC = -28,
    NX_IPA_ETIMEDOUT = -110
};

static inline uint32_t nx_ipa_encode(uint32_t mask, uint32_t value)
{
    return (value << __builtin_ctz(mask)) & mask;
}

static inline uint32_t nx_ipa_decode(uint32_t mask, uint32_t reg)
{
    return (reg & mask) >> __builtin_ctz(mask);
}

static inline uint64_t nx_ipa_encode64(uint64_t mask, uint64_t value)
{
    return (value << __builtin_ctzll(mask)) & mask;
}

static inline uint64_t nx_ipa_decode64(uint64_t mask, uint64_t reg)
{
    return (reg & mask) >> __builtin_ctzll(mask);
}

/* ------------------------------------------------------------------ IPA local memory ids (ipa_mem.h) */
enum nx_ipa_mem_id {
    NX_IPA_MEM_UC_SHARED = 0,
    NX_IPA_MEM_UC_INFO = 1,
    NX_IPA_MEM_V4_FILTER_HASHED = 2,
    NX_IPA_MEM_V4_FILTER = 3,
    NX_IPA_MEM_V6_FILTER_HASHED = 4,
    NX_IPA_MEM_V6_FILTER = 5,
    NX_IPA_MEM_V4_ROUTE_HASHED = 6,
    NX_IPA_MEM_V4_ROUTE = 7,
    NX_IPA_MEM_V6_ROUTE_HASHED = 8,
    NX_IPA_MEM_V6_ROUTE = 9,
    NX_IPA_MEM_MODEM_HEADER = 10,
    NX_IPA_MEM_AP_HEADER = 11,
    NX_IPA_MEM_MODEM_PROC_CTX = 12,
    NX_IPA_MEM_AP_PROC_CTX = 13,
    NX_IPA_MEM_MODEM = 14,
    NX_IPA_MEM_UC_EVENT_RING = 15,
    NX_IPA_MEM_PDN_CONFIG = 16,
    NX_IPA_MEM_STATS_QUOTA_MODEM = 17,
    NX_IPA_MEM_STATS_QUOTA_AP = 18,
    NX_IPA_MEM_STATS_TETHERING = 19,
    NX_IPA_MEM_STATS_DROP = 20,
    NX_IPA_MEM_STATS_V4_FILTER = 21,
    NX_IPA_MEM_STATS_V6_FILTER = 22,
    NX_IPA_MEM_STATS_V4_ROUTE = 23,
    NX_IPA_MEM_STATS_V6_ROUTE = 24,
    NX_IPA_MEM_AP_V4_FILTER = 25,
    NX_IPA_MEM_AP_V6_FILTER = 26,
    NX_IPA_MEM_STATS_FILTER_ROUTE = 27,
    NX_IPA_MEM_NAT_TABLE = 28,
    NX_IPA_MEM_END_MARKER = 29,
    NX_IPA_MEM_ID_COUNT = 30
};

#define NX_IPA_MEM_MAX 0x2000u             /* IPA_MEM_MAX = 2 * PAGE_SIZE (4 KiB pages) */
#define NX_IPA_MEM_CANARY 0xdeadbeefu
#define NX_IPA_UC_EVENT_RING_ALIGN 1024u

static inline const struct cipa_mem *nx_ipa_mem_find(const struct cipa_mem *mem, unsigned count, uint32_t id)
{
    for (unsigned i = 0; i < count; i++)
        if (mem[i].id == id) return &mem[i];
    return NULL;
}

static inline const struct cipa_mem *nx_ipa_mem_find_default(uint32_t id)
{
    return nx_ipa_mem_find(cipa_mem, CIPA_MEM_COUNT, id);
}

/* ipa_mem_id_valid for IPA v5.5 */
static inline int nx_ipa_mem_id_valid(uint32_t id)
{
    if (id <= NX_IPA_MEM_STATS_DROP) return 1;
    if (id >= NX_IPA_MEM_AP_V4_FILTER && id <= NX_IPA_MEM_END_MARKER) return 1;
    return 0;
}

/* ipa_mem_id_required for IPA v5.5 (>= v4.0, != v5.0 for tethering) */
static inline int nx_ipa_mem_id_required(uint32_t id)
{
    switch (id) {
    case NX_IPA_MEM_UC_SHARED:
    case NX_IPA_MEM_UC_INFO:
    case NX_IPA_MEM_V4_FILTER_HASHED:
    case NX_IPA_MEM_V4_FILTER:
    case NX_IPA_MEM_V6_FILTER_HASHED:
    case NX_IPA_MEM_V6_FILTER:
    case NX_IPA_MEM_V4_ROUTE_HASHED:
    case NX_IPA_MEM_V4_ROUTE:
    case NX_IPA_MEM_V6_ROUTE_HASHED:
    case NX_IPA_MEM_V6_ROUTE:
    case NX_IPA_MEM_MODEM_HEADER:
    case NX_IPA_MEM_MODEM_PROC_CTX:
    case NX_IPA_MEM_AP_PROC_CTX:
    case NX_IPA_MEM_MODEM:
    case NX_IPA_MEM_PDN_CONFIG:
    case NX_IPA_MEM_STATS_QUOTA_MODEM:
    case NX_IPA_MEM_STATS_TETHERING:
        return 1;
    default:
        return 0;
    }
}

/* ipa_mem_valid + ipa_mem_valid_one for the 25-region v5.5 layout */
static inline int nx_ipa_mem_table_valid(const struct cipa_mem *mem, unsigned count)
{
    uint32_t seen = 0;
    if (!mem || !count || count > NX_IPA_MEM_ID_COUNT) return 0;
    for (unsigned i = 0; i < count; i++) {
        const struct cipa_mem *m = &mem[i];
        uint32_t multiple;
        if (m->id >= NX_IPA_MEM_ID_COUNT || (seen & (1u << m->id))) return 0;
        seen |= 1u << m->id;
        if (!nx_ipa_mem_id_valid(m->id)) return 0;
        if (!m->size && !m->canaries) return 0;
        multiple = m->id == NX_IPA_MEM_MODEM ? 4u : 8u;
        if (m->size % multiple || m->offset % 8u) return 0;
        if (m->offset < m->canaries * 4u) return 0;
        if (m->id == NX_IPA_MEM_END_MARKER && m->size) return 0;
    }
    for (unsigned id = 0; id < NX_IPA_MEM_ID_COUNT; id++)
        if (nx_ipa_mem_id_required(id) && !(seen & (1u << id))) return 0;
    return 1;
}

static inline int nx_ipa_mem_table_valid_default(void)
{
    return nx_ipa_mem_table_valid(cipa_mem, CIPA_MEM_COUNT);
}

/* ipa_mem_size_valid: every region ends within mem_size */
static inline int nx_ipa_mem_size_valid(const struct cipa_mem *mem, unsigned count, uint32_t mem_size)
{
    for (unsigned i = 0; i < count; i++) {
        if ((uint64_t)mem[i].offset + mem[i].size > mem_size) return 0;
    }
    return 1;
}

struct nx_ipa_mem_layout { uint32_t mem_offset, mem_size; };

/* SHARED_MEM_SIZE: BADDR and SIZE in 8-byte units; a smaller reported size limits the region. */
static inline struct nx_ipa_mem_layout nx_ipa_mem_layout(uint32_t shared_mem_size_reg, uint32_t mapped_size)
{
    struct nx_ipa_mem_layout m;
    const uint32_t size = 8u * nx_ipa_decode(CIPA_SHARED_MEM_SIZE_MEM_SIZE, shared_mem_size_reg);
    m.mem_offset = 8u * nx_ipa_decode(CIPA_SHARED_MEM_SIZE_MEM_BADDR, shared_mem_size_reg);
    if ((uint64_t)m.mem_offset + size < mapped_size) m.mem_size = size;
    else m.mem_size = mapped_size;
    return m;
}

/* The canaries sit in the words just below a region: offsets mem_offset + offset - 4, - 8, ... */
static inline uint32_t nx_ipa_canary_offset(uint32_t mem_offset, uint32_t region_offset, unsigned k)
{
    return mem_offset + region_offset - 4u * (k + 1u);
}

/* ------------------------------------------------------------------ IPA endpoint data (v5.5) */
#define NX_IPA_ENDPOINT_MAX 36u            /* IPA_ENDPOINT_MAX; v5.0+ hardware limit is 256 */
#define NX_IPA_ENDPOINT_BAD_LIMIT (NX_IPA_ENDPOINT_MAX + 1u)
#define NX_IPA_NET_SKB_PAD 64u
#define NX_IPA_RX_BUFFER_OVERHEAD 384u
#define NX_IPA_MTU 1500u
#define NX_IPA_AGGR_GRANULARITY_US 500u

/* ipa_gsi_endpoint_data_empty: AP entry with no TLVs is a hole; modem entries carry an EE id. */
static inline int nx_ipa_endpoint_defined(const struct cipa_endpoint *e)
{
    return e->ee != 0 || e->tlv_count != 0;
}

struct nx_ipa_flavor { uint32_t tx_count, rx_count, rx_base, limit; };

static inline struct nx_ipa_flavor nx_ipa_flavor_decode(uint32_t reg)
{
    struct nx_ipa_flavor f;
    f.tx_count = nx_ipa_decode(CIPA_FLAVOR_0_MAX_CONS_PIPES, reg);
    f.rx_count = nx_ipa_decode(CIPA_FLAVOR_0_MAX_PROD_PIPES, reg);
    f.rx_base = nx_ipa_decode(CIPA_FLAVOR_0_PROD_LOWEST, reg);
    f.limit = f.rx_base + f.rx_count;
    return f;
}

/* ipa_endpoint_config: 0 valid, or endpoint id + 1 that fails, or NX_IPA_ENDPOINT_BAD_LIMIT. */
static inline unsigned nx_ipa_endpoint_check(const struct cipa_endpoint *all, unsigned count, uint32_t flavor_reg)
{
    const struct nx_ipa_flavor f = nx_ipa_flavor_decode(flavor_reg);
    if (f.limit > NX_IPA_ENDPOINT_MAX || f.limit > 256u) return NX_IPA_ENDPOINT_BAD_LIMIT;
    for (unsigned i = 0; i < count; i++) {
        const struct cipa_endpoint *e = &all[i];
        const uint32_t id = e->endpoint;
        int available;
        if (!nx_ipa_endpoint_defined(e)) continue;
        available = id < f.tx_count || (id >= f.rx_base && id < f.limit);
        if (id >= f.limit || !available) return id + 1u;
        if (e->toward_ipa ? id >= f.tx_count : id < f.rx_base) return id + 1u;
    }
    return 0;
}

static inline unsigned nx_ipa_endpoint_check_default(uint32_t flavor_reg)
{
    return nx_ipa_endpoint_check(cipa_endpoints, CIPA_EP_COUNT, flavor_reg);
}

static inline uint32_t nx_ipa_aggr_size_kb(uint32_t buffer_size, int hard_limit)
{
    uint32_t size = buffer_size - NX_IPA_NET_SKB_PAD;
    if (!hard_limit) size -= NX_IPA_MTU + NX_IPA_RX_BUFFER_OVERHEAD;
    return size / 1024u;
}

/* v4.5+ aggregation timer: Qtime pulse generator selection; granularity is configured in ipa_qtime_config. */
static inline uint32_t nx_ipa_qtime_val(uint32_t microseconds, uint32_t max, uint32_t *select)
{
    uint32_t ticks = (microseconds + 50u) / 100u;   /* pulse generator 0: 100 us */
    if (ticks <= max) { *select = 0; return ticks; }
    ticks = (microseconds + 500u) / 1000u;          /* pulse generator 1: 1 ms */
    if (ticks <= max) { *select = 1; return ticks; }
    *select = 2;                                    /* pulse generator 2: 10 ms (v5.0+) */
    return (microseconds + 5000u) / 10000u;
}

static inline uint32_t nx_ipa_aggr_time_limit_encoded(uint32_t microseconds)
{
    uint32_t select;
    uint32_t ticks;
    if (!microseconds) return 0;
    ticks = nx_ipa_qtime_val(microseconds,
                             nx_ipa_decode(CIPA_ENDP_INIT_AGGR_TIME_LIMIT, CIPA_ENDP_INIT_AGGR_TIME_LIMIT), &select);
    return nx_ipa_encode(CIPA_ENDP_INIT_AGGR_TIME_LIMIT, ticks) |
           nx_ipa_encode(CIPA_ENDP_INIT_AGGR_AGGR_GRAN_SEL, select);
}

static inline uint32_t nx_ipa_endpoint_id(const struct cipa_endpoint *all, unsigned count, unsigned name)
{
    return name < count ? all[name].endpoint : 0;
}

static inline uint32_t nx_ipa_filtered_mask(const struct cipa_endpoint *all, unsigned count)
{
    uint32_t f = 0;
    for (unsigned i = 0; i < count; i++)
        if (nx_ipa_endpoint_defined(&all[i]) && all[i].filter && all[i].endpoint < 32u)
            f |= 1u << all[i].endpoint;
    return f;
}

static inline uint32_t nx_ipa_filtered_mask_default(void)
{
    return nx_ipa_filtered_mask(cipa_endpoints, CIPA_EP_COUNT);
}

/* ipa_endpoint_max / ipa_endpoint_data_valid_one for v5.5.  1 valid, 0 invalid. */
static inline int nx_ipa_endpoint_data_valid(const struct cipa_endpoint *all, unsigned count, unsigned *bad_name)
{
    static const unsigned required[4] = {
        CIPA_EP_AP_COMMAND_TX, CIPA_EP_AP_LAN_RX, CIPA_EP_AP_MODEM_TX, CIPA_EP_AP_MODEM_RX
    };
    if (!all || count > CIPA_EP_COUNT) { if (bad_name) *bad_name = count; return 0; }
    for (unsigned i = 0; i < 4; i++) {
        if (!nx_ipa_endpoint_defined(&all[required[i]])) {
            if (bad_name) *bad_name = required[i];
            return 0;
        }
    }
    for (unsigned name = 0; name < count; name++) {
        const struct cipa_endpoint *e = &all[name];
        if (!nx_ipa_endpoint_defined(e)) continue;
        if (!e->toward_ipa) {
            uint32_t limit;
            if (e->filter) { if (bad_name) *bad_name = name; return 0; }
            if (e->ee != 0) continue;    /* only AP RX endpoints are configured here */
            if (e->rx_buffer_size < NX_IPA_MTU + NX_IPA_RX_BUFFER_OVERHEAD) { if (bad_name) *bad_name = name; return 0; }
            if (!e->aggregation) {
                if (e->rx_aggr_time_limit || e->rx_aggr_hard_limit || e->rx_aggr_close_eof) {
                    if (bad_name) *bad_name = name;
                    return 0;
                }
                continue;
            }
            limit = nx_ipa_decode(CIPA_ENDP_INIT_AGGR_BYTE_LIMIT, CIPA_ENDP_INIT_AGGR_BYTE_LIMIT);
            if (nx_ipa_aggr_size_kb(e->rx_buffer_size, e->rx_aggr_hard_limit) > limit) {
                if (bad_name) *bad_name = name;
                return 0;
            }
            continue;
        }
        if (e->tx_seq_rep_type) { if (bad_name) *bad_name = name; return 0; }   /* v4.5+ has no replication */
        if (e->status_enable) {
            unsigned other = e->tx_status_endpoint;
            if (other >= count || !nx_ipa_endpoint_defined(&all[other]) || all[other].toward_ipa) {
                if (bad_name) *bad_name = name;
                return 0;
            }
            if (all[other].ee == 0 && !all[other].status_enable) {
                if (bad_name) *bad_name = name;
                return 0;
            }
        }
        if (e->dma_mode) {
            unsigned other = e->dma_endpoint;
            if (other >= count || !nx_ipa_endpoint_defined(&all[other])) {
                if (bad_name) *bad_name = name;
                return 0;
            }
        }
    }
    return 1;
}

static inline int nx_ipa_endpoint_data_valid_default(void)
{
    return nx_ipa_endpoint_data_valid(cipa_endpoints, CIPA_EP_COUNT, NULL);
}

/* ------------------------------------------------------------------ ipa_endpoint_program register writes (v5.5) */
struct nx_ipa_write { uint32_t offset, value; };
#define NX_IPA_ENDPOINT_WRITES_MAX 16u

static inline uint32_t nx_ipa_header_size_encode(uint32_t size)
{
    return nx_ipa_encode(CIPA_ENDP_INIT_HDR_HDR_LEN, size & 0x3fu) |
           nx_ipa_encode(CIPA_ENDP_INIT_HDR_HDR_LEN_MSB, size >> 6);
}

/* Program one AP endpoint in mainline ipa_endpoint_program order.  Returns write count, or 0 on bad input/room. */
static inline unsigned nx_ipa_endpoint_program(const struct cipa_endpoint *all, unsigned count, unsigned name,
                                               struct nx_ipa_write *w, unsigned room)
{
    const struct cipa_endpoint *e;
    uint32_t id, v;
    unsigned n = 0;
    if (!all || name >= count || !w) return 0;
    e = &all[name];
    if (!nx_ipa_endpoint_defined(e) || e->ee != 0) return 0;
    id = e->endpoint;
#define NX_IPA_W(reg, val) do { \
        if (n >= room) return 0; \
        w[n].offset = CIPA_##reg + id * CIPA_##reg##_STRIDE; \
        w[n].value = (uint32_t)(val); \
        n++; \
    } while (0)
    v = 0;
    if (e->checksum) {
        if (e->toward_ipa)
            v = nx_ipa_encode(CIPA_ENDP_INIT_CFG_CS_METADATA_HDR_OFFSET, 4u / 4u) |
                nx_ipa_encode(CIPA_ENDP_INIT_CFG_CS_OFFLOAD_EN, 1u);   /* v4.5+ inline in both directions */
        else
            v = nx_ipa_encode(CIPA_ENDP_INIT_CFG_CS_OFFLOAD_EN, 1u);
    }
    NX_IPA_W(ENDP_INIT_CFG, v);
    if (e->toward_ipa)
        NX_IPA_W(ENDP_INIT_NAT, nx_ipa_encode(CIPA_ENDP_INIT_NAT_NAT_EN, 0));   /* bypass */
    v = 0;
    if (e->qmap) {
        const uint32_t size = 4u + (e->checksum ? 4u : 0u);   /* MAP header + v5 checksum header */
        v = nx_ipa_header_size_encode(size);
        if (!e->toward_ipa) {
            const uint32_t mux_off = 1u;   /* offsetof(struct rmnet_map_header, mux_id) */
            const uint32_t len_off = 2u;   /* offsetof(struct rmnet_map_header, pkt_len) */
            v |= nx_ipa_encode(CIPA_ENDP_INIT_HDR_HDR_OFST_METADATA, mux_off & 0x3fu) |
                 nx_ipa_encode(CIPA_ENDP_INIT_HDR_HDR_OFST_METADATA_MSB, mux_off >> 6) |
                 CIPA_ENDP_INIT_HDR_HDR_OFST_PKT_SIZE_VALID |
                 nx_ipa_encode(CIPA_ENDP_INIT_HDR_HDR_OFST_PKT_SIZE, len_off & 0x3fu);
        }
        v |= CIPA_ENDP_INIT_HDR_HDR_OFST_METADATA_VALID;
    }
    NX_IPA_W(ENDP_INIT_HDR, v);
    v = 0;
    if (e->qmap) {
        v |= CIPA_ENDP_INIT_HDR_EXT_HDR_ENDIANNESS;
        if (!e->toward_ipa) {
            const uint32_t len_off_msb = 2u >> 6;   /* HDR_OFST_PKT_SIZE field is 6 bits */
            v |= CIPA_ENDP_INIT_HDR_EXT_HDR_TOTAL_LEN_OR_PAD_VALID |
                 CIPA_ENDP_INIT_HDR_EXT_HDR_PAYLOAD_LEN_INC_PADDING;
            if (len_off_msb)
                v |= nx_ipa_encode(CIPA_ENDP_INIT_HDR_EXT_HDR_OFST_PKT_SIZE_MSB, len_off_msb);
        }
    }
    if (!e->toward_ipa)
        v |= nx_ipa_encode(CIPA_ENDP_INIT_HDR_EXT_HDR_PAD_TO_ALIGNMENT, e->rx_pad_align);
    NX_IPA_W(ENDP_INIT_HDR_EXT, v);
    if (!e->toward_ipa)
        NX_IPA_W(ENDP_INIT_HDR_METADATA_MASK, e->qmap ? __builtin_bswap32(0xffu) : 0u);
    if (e->toward_ipa) {
        v = 0;
        if (e->dma_mode) {
            const uint32_t dma_id = nx_ipa_endpoint_id(all, count, e->dma_endpoint);
            v = nx_ipa_encode(CIPA_ENDP_INIT_MODE_ENDP_MODE, 3u) |      /* IPA_DMA */
                nx_ipa_encode(CIPA_ENDP_INIT_MODE_DEST_PIPE_INDEX, dma_id);
        }
        NX_IPA_W(ENDP_INIT_MODE, v);
    }
    v = 0;
    if (e->aggregation) {
        if (!e->toward_ipa) {
            v = nx_ipa_encode(CIPA_ENDP_INIT_AGGR_AGGR_EN, 1u) |       /* IPA_ENABLE_AGGR */
                nx_ipa_encode(CIPA_ENDP_INIT_AGGR_AGGR_TYPE, 4u) |      /* IPA_GENERIC */
                nx_ipa_encode(CIPA_ENDP_INIT_AGGR_BYTE_LIMIT,
                              nx_ipa_aggr_size_kb(e->rx_buffer_size, e->rx_aggr_hard_limit));
            v |= nx_ipa_aggr_time_limit_encoded(e->rx_aggr_time_limit);
            if (e->rx_aggr_close_eof) v |= CIPA_ENDP_INIT_AGGR_SW_EOF_ACTIVE;
        } else {
            v = nx_ipa_encode(CIPA_ENDP_INIT_AGGR_AGGR_EN, 2u) |       /* IPA_ENABLE_DEAGGR */
                nx_ipa_encode(CIPA_ENDP_INIT_AGGR_AGGR_TYPE, 6u);       /* IPA_QCMAP */
        }
    }
    NX_IPA_W(ENDP_INIT_AGGR, v);
    if (!e->toward_ipa)
        NX_IPA_W(ENDP_INIT_HOL_BLOCK_EN, 0);
    if (e->toward_ipa)
        NX_IPA_W(ENDP_INIT_DEAGGR, 0);
    NX_IPA_W(ENDP_INIT_RSRC_GRP, nx_ipa_encode(CIPA_ENDP_INIT_RSRC_GRP_ENDP_RSRC_GRP, e->resource_group));
    if (e->toward_ipa)   /* v5.5 has no SEQ_REP_TYPE field */
        NX_IPA_W(ENDP_INIT_SEQ, nx_ipa_encode(CIPA_ENDP_INIT_SEQ_SEQ_TYPE, e->tx_seq_type));
    v = 0;
    if (e->status_enable) {
        v = CIPA_ENDP_STATUS_STATUS_EN;
        if (e->toward_ipa)
            v |= nx_ipa_encode(CIPA_ENDP_STATUS_STATUS_ENDP,
                               nx_ipa_endpoint_id(all, count, e->tx_status_endpoint));
    }
    NX_IPA_W(ENDP_STATUS, v);
#undef NX_IPA_W
    return n;
}

/* ------------------------------------------------------------------ ipa_resource_config (v5.5 multi-group) */
#define NX_IPA_RSRC_SRC_TYPES (sizeof(cipa_resource_src) / sizeof(cipa_resource_src[0]))
#define NX_IPA_RSRC_DST_TYPES (sizeof(cipa_resource_dst) / sizeof(cipa_resource_dst[0]))

static inline int nx_ipa_resource_valid(const uint32_t (*limits)[8][2], unsigned types, unsigned groups)
{
    if (!groups || groups > 8u) return 0;
    for (unsigned i = 0; i < types; i++)
        for (unsigned g = groups; g < 8u; g++)
            if (limits[i][g][0] || limits[i][g][1]) return 0;
    return 1;
}

static inline uint32_t nx_ipa_resource_pair_value(const uint32_t (*limits)[8][2], unsigned type,
                                                  unsigned pair, unsigned groups)
{
    uint32_t v = nx_ipa_encode(CIPA_SRC_RSRC_GRP_01_RSRC_TYPE_X_MIN_LIM, limits[type][2 * pair][0]) |
                 nx_ipa_encode(CIPA_SRC_RSRC_GRP_01_RSRC_TYPE_X_MAX_LIM, limits[type][2 * pair][1]);
    if (groups > 2 * pair + 1)
        v |= nx_ipa_encode(CIPA_SRC_RSRC_GRP_01_RSRC_TYPE_Y_MIN_LIM, limits[type][2 * pair + 1][0]) |
             nx_ipa_encode(CIPA_SRC_RSRC_GRP_01_RSRC_TYPE_Y_MAX_LIM, limits[type][2 * pair + 1][1]);
    return v;
}

/* Generate every SRC/DST group-pair register write for v5.5 (6 src groups, 7 dst groups). */
static inline unsigned nx_ipa_resource_writes(struct nx_ipa_write *w, unsigned room)
{
    unsigned n = 0;
    const unsigned src_groups = CIPA_RSRC_GROUP_SRC_COUNT;
    const unsigned dst_groups = CIPA_RSRC_GROUP_DST_COUNT;
    const unsigned src_pairs = (src_groups + 1u) / 2u;
    const unsigned dst_pairs = (dst_groups + 1u) / 2u;
    for (unsigned t = 0; t < NX_IPA_RSRC_SRC_TYPES; t++) {
        for (unsigned p = 0; p < src_pairs; p++) {
            if (n >= room) return 0;
            w[n].offset = CIPA_SRC_RSRC_GRP_01_RSRC_TYPE + p * 4u + t * CIPA_SRC_RSRC_GRP_01_RSRC_TYPE_STRIDE;
            w[n].value = nx_ipa_resource_pair_value(cipa_resource_src, t, p, src_groups);
            n++;
        }
    }
    for (unsigned t = 0; t < NX_IPA_RSRC_DST_TYPES; t++) {
        for (unsigned p = 0; p < dst_pairs; p++) {
            if (n >= room) return 0;
            w[n].offset = CIPA_DST_RSRC_GRP_01_RSRC_TYPE + p * 4u + t * CIPA_DST_RSRC_GRP_01_RSRC_TYPE_STRIDE;
            w[n].value = nx_ipa_resource_pair_value(cipa_resource_dst, t, p, dst_groups);
            n++;
        }
    }
    return n;
}

/* ------------------------------------------------------------------ ipa_hardware_config for v5.5 */
/* v4.5+ has no BCR, no PA_MASK TX workaround, no CLKON workaround, no COUNTER_CFG, no FILT_ROUT_HASH_EN. */
static inline uint32_t nx_ipa_comp_cfg(uint32_t reg)
{
    /* v4.5+: no GSI_MULTI_AXI_MASTERS_DIS; FULL_FLUSH_WAIT_RS_CLOSURE_EN stays 0. */
    return reg | CIPA_COMP_CFG_GSI_MULTI_INORDER_RD_DIS | CIPA_COMP_CFG_GSI_MULTI_INORDER_WR_DIS;
}

static inline uint32_t nx_ipa_qsb_writes_cfg(void)
{
    const unsigned count = sizeof(cipa_qsb) / sizeof(cipa_qsb[0]);
    uint32_t v = nx_ipa_encode(CIPA_QSB_MAX_WRITES_GEN_QMB_0_MAX_WRITES, cipa_qsb[0].max_writes);
    if (count > 1u)
        v |= nx_ipa_encode(CIPA_QSB_MAX_WRITES_GEN_QMB_1_MAX_WRITES, cipa_qsb[1].max_writes);
    return v;
}

static inline uint32_t nx_ipa_qsb_reads_cfg(void)
{
    const unsigned count = sizeof(cipa_qsb) / sizeof(cipa_qsb[0]);
    uint32_t v = nx_ipa_encode(CIPA_QSB_MAX_READS_GEN_QMB_0_MAX_READS, cipa_qsb[0].max_reads) |
                 nx_ipa_encode(CIPA_QSB_MAX_READS_GEN_QMB_0_MAX_READS_BEATS, cipa_qsb[0].max_reads_beats);
    if (count > 1u)
        v |= nx_ipa_encode(CIPA_QSB_MAX_READS_GEN_QMB_1_MAX_READS, cipa_qsb[1].max_reads) |
             nx_ipa_encode(CIPA_QSB_MAX_READS_GEN_QMB_1_MAX_READS_BEATS, cipa_qsb[1].max_reads_beats);
    return v;
}

/* ipa_qtime_config: Qtime tag/NAT timestamp shifts and pulse generators for v5.5. */
#define NX_IPA_TAG_TIMESTAMP_SHIFT 14u
#define NX_IPA_NAT_TIMESTAMP_SHIFT 24u
#define NX_IPA_XO_CLOCK_DIVIDER 192u
enum {
    NX_IPA_GRAN_100_US = 0x3u,
    NX_IPA_GRAN_1_MS = 0x4u,
    NX_IPA_GRAN_10_MS = 0x5u
};

static inline uint32_t nx_ipa_qtime_timestamp_cfg(void)
{
    return nx_ipa_encode(CIPA_QTIME_TIMESTAMP_CFG_TAG_TIMESTAMP_LSB, NX_IPA_TAG_TIMESTAMP_SHIFT) |
           nx_ipa_encode(CIPA_QTIME_TIMESTAMP_CFG_NAT_TIMESTAMP_LSB, NX_IPA_NAT_TIMESTAMP_SHIFT);
}

static inline uint32_t nx_ipa_timers_pulse_gran_cfg(void)
{
    return nx_ipa_encode(CIPA_TIMERS_PULSE_GRAN_CFG_PULSE_GRAN_0, NX_IPA_GRAN_100_US) |
           nx_ipa_encode(CIPA_TIMERS_PULSE_GRAN_CFG_PULSE_GRAN_1, NX_IPA_GRAN_1_MS) |
           nx_ipa_encode(CIPA_TIMERS_PULSE_GRAN_CFG_PULSE_GRAN_2, NX_IPA_GRAN_10_MS) |
           nx_ipa_encode(CIPA_TIMERS_PULSE_GRAN_CFG_PULSE_GRAN_3, NX_IPA_GRAN_10_MS);
}

static inline uint32_t nx_ipa_timers_xo_clk_div_cfg(int enable)
{
    uint32_t v = nx_ipa_encode(CIPA_TIMERS_XO_CLK_DIV_CFG_DIV_VALUE, NX_IPA_XO_CLOCK_DIVIDER - 1u);
    if (enable) v |= CIPA_TIMERS_XO_CLK_DIV_CFG_DIV_ENABLE;
    return v;
}

static inline uint32_t nx_ipa_idle_indication_cfg(void)
{
    return nx_ipa_encode(CIPA_IDLE_INDICATION_CFG_ENTER_IDLE_DEBOUNCE_THRESH, 256u);
}

/* ------------------------------------------------------------------ ipa_interrupt / ipa_uc */
#define NX_IPA_IRQ_UC_0 2u
#define NX_IPA_IRQ_UC_1 3u
#define NX_IPA_IRQ_TX_SUSPEND 14u
#define NX_IPA_UC_COMMAND 0x00u
#define NX_IPA_UC_COMMAND_PARAM 0x04u
#define NX_IPA_UC_COMMAND_PARAM_HI 0x08u
#define NX_IPA_UC_RESPONSE 0x0cu
#define NX_IPA_UC_RESPONSE_PARAM 0x10u
#define NX_IPA_UC_EVENT 0x14u
#define NX_IPA_UC_RESPONSE_INIT_COMPLETED 1u
#define NX_IPA_UC_EVENT_ERROR 1u
#define NX_IPA_UC_EVENT_LOG_INFO 2u
#define NX_IPA_UC_COMMAND_ERR_FATAL 4u

static inline int nx_ipa_uc_response_loads(uint32_t response_word, int uc_powered)
{
    return (response_word & 0xffu) == NX_IPA_UC_RESPONSE_INIT_COMPLETED && uc_powered;
}

/* ------------------------------------------------------------------ ipa_table (v5.5, hashed tables supported) */
#define NX_IPA_ZERO_RULE_SIZE 8u

static inline uint32_t nx_ipa_filter_count(const struct cipa_mem *mem, unsigned count)
{
    const struct cipa_mem *f4 = nx_ipa_mem_find(mem, count, NX_IPA_MEM_V4_FILTER);
    return f4 ? f4->size / 8u - 1u : 0;
}

static inline uint32_t nx_ipa_route_count(const struct cipa_mem *mem, unsigned count)
{
    const struct cipa_mem *r4 = nx_ipa_mem_find(mem, count, NX_IPA_MEM_V4_ROUTE);
    return r4 ? r4->size / 8u : 0;
}

static inline int nx_ipa_table_mem_valid(const struct cipa_mem *mem, unsigned count, uint32_t mem_offset)
{
    static const uint32_t ids[4] = {
        NX_IPA_MEM_V4_FILTER, NX_IPA_MEM_V6_FILTER, NX_IPA_MEM_V4_ROUTE, NX_IPA_MEM_V6_ROUTE
    };
    static const uint32_t hids[4] = {
        NX_IPA_MEM_V4_FILTER_HASHED, NX_IPA_MEM_V6_FILTER_HASHED,
        NX_IPA_MEM_V4_ROUTE_HASHED, NX_IPA_MEM_V6_ROUTE_HASHED
    };
    const uint32_t filtered = nx_ipa_filtered_mask_default();
    for (unsigned i = 0; i < 4; i++) {
        const struct cipa_mem *m = nx_ipa_mem_find(mem, count, ids[i]);
        const struct cipa_mem *h = nx_ipa_mem_find(mem, count, hids[i]);
        const int filter = i < 2;
        uint32_t entries, size, offset_max, size_max;
        if (!m || !h || !m->size || m->size != h->size || m->size % 8u) return 0;
        entries = m->size / 8u;
        if (entries < 2u || entries < (filter ? 1u + (uint32_t)__builtin_popcount(filtered)
                                              : CIPA_MODEM_ROUTE_COUNT + 1u)) return 0;
        size = (filter ? 1u + (uint32_t)__builtin_popcount(filtered) : entries) * 8u;
        size_max = nx_ipa_decode(0x0fffu, 0x0fffu);
        offset_max = nx_ipa_decode(0xffffu, 0xffffu);
        if (size > size_max) return 0;
        if (m->offset > offset_max || mem_offset > offset_max - m->offset) return 0;
        if (h->offset > offset_max || mem_offset > offset_max - h->offset) return 0;
    }
    return 1;
}

static inline int nx_ipa_table_mem_valid_default(uint32_t mem_offset)
{
    return nx_ipa_table_mem_valid(cipa_mem, CIPA_MEM_COUNT, mem_offset);
}

static inline uint32_t nx_ipa_table_bytes(const struct cipa_mem *mem, unsigned count)
{
    const uint32_t f = nx_ipa_filter_count(mem, count);
    const uint32_t r = nx_ipa_route_count(mem, count);
    const uint32_t n = f > r ? f : r;
    return NX_IPA_ZERO_RULE_SIZE + (1u + n) * 8u;
}

/* ipa_table_init for v5.5: bitmap is NOT shifted (v5.0+ removed global filter bit). */
static inline void nx_ipa_table_init(uint8_t *table, uint64_t table_addr, const struct cipa_mem *mem, unsigned count)
{
    const uint32_t f = nx_ipa_filter_count(mem, count);
    const uint32_t r = nx_ipa_route_count(mem, count);
    const uint32_t n = f > r ? f : r;
    const uint64_t filtered = (uint32_t)nx_ipa_filtered_mask_default();
    for (unsigned i = 0; i < 8u; i++) table[i] = 0;
    for (unsigned i = 0; i < 8u; i++) table[8u + i] = (uint8_t)(filtered >> (8u * i));
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *p = table + 16u + 8u * i;
        for (unsigned k = 0; k < 8u; k++) p[k] = (uint8_t)(table_addr >> (8u * k));
    }
}

/* ------------------------------------------------------------------ immediate commands (ipa_cmd.c v5.5) */
#define NX_IPA_CMD_NONE 0x00u
#define NX_IPA_CMD_IP_V4_FILTER_INIT 0x03u
#define NX_IPA_CMD_IP_V6_FILTER_INIT 0x04u
#define NX_IPA_CMD_IP_V4_ROUTING_INIT 0x07u
#define NX_IPA_CMD_IP_V6_ROUTING_INIT 0x08u
#define NX_IPA_CMD_HDR_INIT_LOCAL 0x09u
#define NX_IPA_CMD_REGISTER_WRITE 0x0cu
#define NX_IPA_CMD_IP_PACKET_INIT 0x10u
#define NX_IPA_CMD_DMA_SHARED_MEM 0x13u
#define NX_IPA_CMD_IP_PACKET_TAG_STATUS 0x14u

struct nx_ipa_imm_cmd { uint32_t opcode; uint8_t len; uint8_t payload[24]; };

static inline void nx_ipa_put_le16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void nx_ipa_put_le32(uint8_t *p, uint32_t v) { nx_ipa_put_le16(p, v); nx_ipa_put_le16(p + 2, v >> 16); }
static inline void nx_ipa_put_le64(uint8_t *p, uint64_t v) { nx_ipa_put_le32(p, (uint32_t)v); nx_ipa_put_le32(p + 4, (uint32_t)(v >> 32)); }
static inline uint32_t nx_ipa_rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint64_t nx_ipa_rd64(const uint8_t *p) { return nx_ipa_rd32(p) | (uint64_t)nx_ipa_rd32(p + 4) << 32; }

static inline struct nx_ipa_imm_cmd nx_ipa_cmd_zero(uint32_t opcode, uint8_t len)
{
    struct nx_ipa_imm_cmd c;
    c.opcode = opcode;
    c.len = len;
    for (unsigned i = 0; i < sizeof(c.payload); i++) c.payload[i] = 0;
    return c;
}

static inline struct nx_ipa_imm_cmd nx_ipa_cmd_hdr_init_local(uint32_t mem_offset, uint32_t offset, uint32_t size, uint64_t addr)
{
    struct nx_ipa_imm_cmd c = nx_ipa_cmd_zero(NX_IPA_CMD_HDR_INIT_LOCAL, 16);
    nx_ipa_put_le64(c.payload, addr);
    nx_ipa_put_le32(c.payload + 8, (size & 0xfffu) | (((mem_offset + offset) & 0xffffu) << 12));
    return c;
}

static inline struct nx_ipa_imm_cmd nx_ipa_cmd_dma_shared_mem(uint32_t mem_offset, uint32_t offset, uint32_t size,
                                                              uint64_t addr, int toward_ipa)
{
    struct nx_ipa_imm_cmd c = nx_ipa_cmd_zero(NX_IPA_CMD_DMA_SHARED_MEM, 16);
    nx_ipa_put_le16(c.payload + 2, size);
    nx_ipa_put_le16(c.payload + 4, (mem_offset + offset) & 0xffffu);
    nx_ipa_put_le16(c.payload + 6, toward_ipa ? 0u : 1u);
    nx_ipa_put_le64(c.payload + 8, addr);
    return c;
}

static inline struct nx_ipa_imm_cmd nx_ipa_cmd_register_write(uint32_t offset, uint32_t value, uint32_t mask, int clear_full)
{
    struct nx_ipa_imm_cmd c = nx_ipa_cmd_zero(NX_IPA_CMD_REGISTER_WRITE | (clear_full ? 2u : 0u) << 9, 16);
    nx_ipa_put_le16(c.payload, (uint16_t)(((offset >> 16) & 0xfu) << 11));
    nx_ipa_put_le16(c.payload + 2, offset & 0xffffu);
    nx_ipa_put_le32(c.payload + 4, value);
    nx_ipa_put_le32(c.payload + 8, mask);
    return c;
}

/* v5.5 table init carries both non-hashed and hashed table offsets/sizes. */
static inline struct nx_ipa_imm_cmd nx_ipa_cmd_table_init(uint32_t opcode, uint32_t mem_offset,
    uint32_t offset, uint32_t size, uint64_t addr, uint32_t hash_offset, uint32_t hash_size, uint64_t hash_addr)
{
    struct nx_ipa_imm_cmd c = nx_ipa_cmd_zero(opcode, 24);
    uint64_t flags = nx_ipa_encode64(0x0000000000000fffull, hash_size) |
                     nx_ipa_encode64(0x000000000ffff000ull, mem_offset + hash_offset) |
                     nx_ipa_encode64(0x000000fff0000000ull, size) |
                     nx_ipa_encode64(0x00ffff0000000000ull, mem_offset + offset);
    if (hash_size) nx_ipa_put_le64(c.payload, hash_addr);
    nx_ipa_put_le64(c.payload + 8, flags);
    nx_ipa_put_le64(c.payload + 16, addr);
    return c;
}

static inline struct nx_ipa_imm_cmd nx_ipa_cmd_ip_packet_init(uint32_t endpoint_id)
{
    struct nx_ipa_imm_cmd c = nx_ipa_cmd_zero(NX_IPA_CMD_IP_PACKET_INIT, 8);
    c.payload[0] = (uint8_t)(endpoint_id & 0xffu);   /* v5.0+: full 8-bit endpoint field */
    return c;
}

static inline struct nx_ipa_imm_cmd nx_ipa_cmd_ip_packet_tag_status(void)
{
    return nx_ipa_cmd_zero(NX_IPA_CMD_IP_PACKET_TAG_STATUS, 8);
}

static inline struct nx_ipa_imm_cmd nx_ipa_cmd_transfer(void)
{
    return nx_ipa_cmd_zero(NX_IPA_CMD_NONE, 24);
}

/* ipa_cmd_init_valid: header and table init command field bounds for v5.5. */
static inline int nx_ipa_cmd_init_valid(uint32_t mem_offset, const struct cipa_mem *mem, unsigned count)
{
    const struct cipa_mem *mh = nx_ipa_mem_find(mem, count, NX_IPA_MEM_MODEM_HEADER);
    const struct cipa_mem *ah = nx_ipa_mem_find(mem, count, NX_IPA_MEM_AP_HEADER);
    uint32_t size;
    if (!mh) return 0;
    if (mh->offset > 0xffffu || mem_offset > 0xffffu - mh->offset) return 0;
    size = mh->size + (ah ? ah->size : 0u);
    if (size > 0xfffu) return 0;
    if (!nx_ipa_table_mem_valid(mem, count, mem_offset)) return 0;
    for (unsigned i = 0; i < CIPA_EP_COUNT; i++) {
        const struct cipa_endpoint *e = &cipa_endpoints[i];
        uint32_t off;
        if (!nx_ipa_endpoint_defined(e)) continue;
        off = CIPA_ENDP_STATUS + e->endpoint * CIPA_ENDP_STATUS_STRIDE;
        if (off > 0xfffffu || mem_offset > 0xfffffu - off) return 0;
    }
    return 1;
}

static inline int nx_ipa_cmd_init_valid_default(uint32_t mem_offset)
{
    return nx_ipa_cmd_init_valid(mem_offset, cipa_mem, CIPA_MEM_COUNT);
}

/* ipa_mem_setup: header (modem+AP) init, then zero modem/AP proc ctx and modem memory. */
static inline unsigned nx_ipa_mem_setup_cmds(uint32_t mem_offset, uint64_t zero_addr,
                                             struct nx_ipa_imm_cmd *out, unsigned room)
{
    const struct cipa_mem *mh = nx_ipa_mem_find_default(NX_IPA_MEM_MODEM_HEADER);
    const struct cipa_mem *ah = nx_ipa_mem_find_default(NX_IPA_MEM_AP_HEADER);
    static const uint32_t zero_ids[3] = { NX_IPA_MEM_MODEM_PROC_CTX, NX_IPA_MEM_AP_PROC_CTX, NX_IPA_MEM_MODEM };
    unsigned n = 0;
    if (!mh || !out || room < 4u) return 0;
    out[n++] = nx_ipa_cmd_hdr_init_local(mem_offset, mh->offset, mh->size + (ah ? ah->size : 0u), zero_addr);
    for (unsigned i = 0; i < 3; i++) {
        const struct cipa_mem *m = nx_ipa_mem_find_default(zero_ids[i]);
        if (!m) return 0;
        if (m->size) out[n++] = nx_ipa_cmd_dma_shared_mem(mem_offset, m->offset, m->size, zero_addr, 1);
    }
    return n;
}

static inline uint32_t nx_ipa_local_pkt_proc_cntxt(uint32_t mem_offset)
{
    const struct cipa_mem *m = nx_ipa_mem_find_default(NX_IPA_MEM_MODEM_PROC_CTX);
    return nx_ipa_encode(CIPA_LOCAL_PKT_PROC_CNTXT_IPA_BASE_ADDR, mem_offset + (m ? m->offset : 0u));
}

/* ipa_table_setup: route v4/v6 (hashed+nonhashed), filter v4/v6 + zero unused filter/hash space (8 TREs max). */
static inline unsigned nx_ipa_table_setup_cmds(uint32_t mem_offset, uint64_t table_addr, uint64_t zero_addr,
                                               struct nx_ipa_imm_cmd *out, unsigned room)
{
    struct {
        uint32_t opcode, nonhash_id, hash_id;
        int filter;
    } t[4] = {
        { NX_IPA_CMD_IP_V4_ROUTING_INIT, NX_IPA_MEM_V4_ROUTE, NX_IPA_MEM_V4_ROUTE_HASHED, 0 },
        { NX_IPA_CMD_IP_V6_ROUTING_INIT, NX_IPA_MEM_V6_ROUTE, NX_IPA_MEM_V6_ROUTE_HASHED, 0 },
        { NX_IPA_CMD_IP_V4_FILTER_INIT, NX_IPA_MEM_V4_FILTER, NX_IPA_MEM_V4_FILTER_HASHED, 1 },
        { NX_IPA_CMD_IP_V6_FILTER_INIT, NX_IPA_MEM_V6_FILTER, NX_IPA_MEM_V6_FILTER_HASHED, 1 },
    };
    const uint32_t filtered = nx_ipa_filtered_mask_default();
    const uint32_t fpop = (uint32_t)__builtin_popcount(filtered);
    unsigned n = 0;
    for (unsigned i = 0; i < 4; i++) {
        const struct cipa_mem *m = nx_ipa_mem_find_default(t[i].nonhash_id);
        const struct cipa_mem *h = nx_ipa_mem_find_default(t[i].hash_id);
        uint32_t count, size, hash_count, hash_size, skip;
        uint64_t addr;
        if (!m || !h) return 0;
        count = t[i].filter ? 1u + fpop : m->size / 8u;
        size = count * 8u;
        hash_count = h->size ? count : 0;
        hash_size = hash_count * 8u;
        skip = t[i].filter ? 1u : 2u;
        addr = table_addr + skip * 8u;
        if (n + 3u > room) return 0;
        out[n++] = nx_ipa_cmd_table_init(t[i].opcode, mem_offset, m->offset, size, addr,
                                         h->offset, hash_size, hash_size ? addr : 0);
        if (t[i].filter) {
            out[n++] = nx_ipa_cmd_dma_shared_mem(mem_offset, m->offset + size, m->size - size, zero_addr, 1);
            if (hash_size)
                out[n++] = nx_ipa_cmd_dma_shared_mem(mem_offset, h->offset + hash_size, h->size - hash_size, zero_addr, 1);
        }
    }
    return n;
}

/* ------------------------------------------------------------------ GSI v5.5 (gsi_reg-v5.0.c) */
#define NX_GSI_CHANNEL_COUNT_MAX 28u
#define NX_GSI_EVT_RING_COUNT_MAX 28u
#define NX_GSI_TLV_MAX 64u
#define NX_GSI_ELEMENT 16u
#define NX_GSI_COMMAND_TRE_MAX 8u
#define NX_GSI_INT_MODT 32u
#define NX_GSI_CMD_TIMEOUT_US 50000u
#define NX_GSI_EE_AP 0u
#define NX_GSI_EE_MODEM 1u
#define NX_GSI_TYPE_GPI 2u

#define NX_GSI_STATE_NOT_ALLOCATED 0u
#define NX_GSI_STATE_ALLOCATED 1u
#define NX_GSI_STATE_STARTED 2u
#define NX_GSI_STATE_STOPPED 3u
#define NX_GSI_STATE_STOP_IN_PROC 4u
#define NX_GSI_STATE_ERROR 0xfu

#define NX_GSI_CH_ALLOCATE 0x0u
#define NX_GSI_CH_START 0x1u
#define NX_GSI_CH_STOP 0x2u
#define NX_GSI_CH_RESET 0x9u
#define NX_GSI_CH_DE_ALLOC 0xau
#define NX_GSI_EVT_ALLOCATE 0x0u
#define NX_GSI_EVT_RESET 0x9u
#define NX_GSI_EVT_DE_ALLOC 0xau
#define NX_GSI_GENERIC_HALT_CHANNEL 0x1u
#define NX_GSI_GENERIC_ALLOCATE_CHANNEL 0x2u
#define NX_GSI_GENERIC_ENABLE_FLOW_CONTROL 0x3u
#define NX_GSI_GENERIC_DISABLE_FLOW_CONTROL 0x4u

#define NX_GSI_IRQ_CH_CTRL 0x01u
#define NX_GSI_IRQ_EV_CTRL 0x02u
#define NX_GSI_IRQ_GLOB_EE 0x04u
#define NX_GSI_IRQ_IEOB 0x08u
#define NX_GSI_IRQ_GENERAL 0x40u
#define NX_GSI_ERROR_INT 0x1u
#define NX_GSI_GP_INT1 0x2u
#define NX_GSI_BUS_ERROR 0x2u
#define NX_GSI_CMD_FIFO_OVRFLOW 0x4u
#define NX_GSI_MCS_STACK_OVRFLOW 0x8u
#define NX_GSI_ISR_MAX_ITER 50u
#define NX_GSI_ERR_TYPE_CHAN 2u
#define NX_GSI_ERR_TYPE_EVT 3u
#define NX_GSI_OUT_OF_RESOURCES 3u
#define NX_GSI_GENERIC_SUCCESS 1u
#define NX_GSI_GENERIC_INCORRECT_CHANNEL_STATE 2u
#define NX_GSI_GENERIC_RETRY 6u

struct nx_gsi_channel {
    uint8_t defined, command, toward_ipa, evt_ring;
    uint16_t tre_count, event_count, tre_limit;
    uint8_t trans_tre_max;
};
struct nx_gsi_table {
    struct nx_gsi_channel ch[NX_GSI_CHANNEL_COUNT_MAX];
    uint32_t modem_channels;
    uint32_t event_bitmap;
    unsigned bad;
};
struct nx_gsi_counts { uint32_t channels, evt_rings; };
struct nx_gsi_ring_place {
    uint32_t offset[NX_GSI_CHANNEL_COUNT_MAX], evt_offset[NX_GSI_EVT_RING_COUNT_MAX];
};

static inline uint32_t nx_gsi_event_bitmap_init(uint32_t evt_ring_max)
{
    uint32_t bitmap = evt_ring_max >= 32u ? 0u : ~0u << evt_ring_max;
    for (unsigned i = 10; i <= 16; i++) bitmap |= 1u << i;
    return bitmap;
}

static inline int nx_gsi_pow2(uint32_t v) { return v && !(v & (v - 1u)); }

static inline int nx_gsi_channel_valid(const struct cipa_endpoint *e, int command)
{
    if (e->channel >= NX_GSI_CHANNEL_COUNT_MAX) return 0;
    if (e->ee != NX_GSI_EE_AP && e->ee != NX_GSI_EE_MODEM) return 0;
    if (command && !e->toward_ipa) return 0;
    if (!e->tlv_count || e->tlv_count > NX_GSI_TLV_MAX) return 0;
    if (command && NX_GSI_COMMAND_TRE_MAX > e->tlv_count) return 0;
    if (e->tre_count < 2u * e->tlv_count - 1u) return 0;
    return nx_gsi_pow2(e->tre_count) && nx_gsi_pow2(e->event_count);
}

/* gsi_channel_init for v5.5: modern modem entries don't allocate channels on the AP's behalf. */
static inline int nx_gsi_channel_table_fill(const struct cipa_endpoint *eps, unsigned count, struct nx_gsi_table *t)
{
    if (!t) return NX_IPA_EINVAL;
    __builtin_memset(t, 0, sizeof(*t));
    t->event_bitmap = nx_gsi_event_bitmap_init(NX_GSI_EVT_RING_COUNT_MAX);
    if (count > CIPA_EP_COUNT) return NX_IPA_EINVAL;
    for (unsigned i = 0; i < count; i++) {
        const struct cipa_endpoint *e = &eps[i];
        const int command = i == CIPA_EP_AP_COMMAND_TX;
        unsigned id;
        struct nx_gsi_channel *c;
        if (!nx_ipa_endpoint_defined(e)) continue;
        if (e->ee == NX_GSI_EE_MODEM) continue;   /* v5.5: modem owns its channels */
        if (!nx_gsi_channel_valid(e, command)) { t->bad = i + 1u; return NX_IPA_EINVAL; }
        if (t->event_bitmap == ~0u) { t->bad = i + 1u; return NX_IPA_ENOSPC; }
        id = (unsigned)__builtin_ctz(~t->event_bitmap);
        t->event_bitmap |= 1u << id;
        c = &t->ch[e->channel];
        c->defined = 1;
        c->command = (uint8_t)command;
        c->toward_ipa = e->toward_ipa;
        c->evt_ring = (uint8_t)id;
        c->tre_count = e->tre_count;
        c->event_count = e->event_count;
        c->tre_limit = e->tre_count > e->event_count ? e->event_count : e->tre_count;
        c->trans_tre_max = e->tlv_count;
    }
    return NX_IPA_OK;
}

static inline int nx_gsi_channel_table(struct nx_gsi_table *t)
{
    return nx_gsi_channel_table_fill(cipa_endpoints, CIPA_EP_COUNT, t);
}

static inline uint32_t nx_gsi_tre_max(const struct nx_gsi_channel *c)
{
    return c->tre_limit - (c->trans_tre_max - 1u);
}

/* v5.5 GSI: HW_PARAM_2 has NUM_CH_PER_EE; HW_PARAM_4 has EV_PER_EE. */
static inline struct nx_gsi_counts nx_gsi_ring_counts(uint32_t hw_param_2, uint32_t hw_param_4)
{
    struct nx_gsi_counts c;
    c.channels = nx_ipa_decode(CGSI_HW_PARAM_2_NUM_CH_PER_EE, hw_param_2);
    c.evt_rings = nx_ipa_decode(CGSI_HW_PARAM_4_EV_PER_EE, hw_param_4);
    if (c.channels > NX_GSI_CHANNEL_COUNT_MAX) c.channels = NX_GSI_CHANNEL_COUNT_MAX;
    if (c.evt_rings > NX_GSI_EVT_RING_COUNT_MAX) c.evt_rings = NX_GSI_EVT_RING_COUNT_MAX;
    return c;
}

/* Event ring programming (gsi_evt_ring_program) */
static inline uint32_t nx_gsi_ev_cntxt_0(void)
{
    return nx_ipa_encode(CGSI_EV_CH_E_CNTXT_0_EV_CHTYPE, NX_GSI_TYPE_GPI) |
           CGSI_EV_CH_E_CNTXT_0_EV_INTYPE |
           nx_ipa_encode(CGSI_EV_CH_E_CNTXT_0_EV_ELEMENT_SIZE, NX_GSI_ELEMENT);
}
static inline uint32_t nx_gsi_ev_cntxt_1(uint32_t count)
{
    return nx_ipa_encode(CGSI_EV_CH_E_CNTXT_1_R_LENGTH, count * NX_GSI_ELEMENT);
}
static inline uint32_t nx_gsi_ev_cntxt_8(void)
{
    return nx_ipa_encode(CGSI_EV_CH_E_CNTXT_8_EV_MODT, NX_GSI_INT_MODT) |
           nx_ipa_encode(CGSI_EV_CH_E_CNTXT_8_EV_MODC, 1u);
}

/* Channel programming for v5.5: ERINDEX moves to CH_C_CNTXT_1; QOS uses PREFETCH_MODE and DB_IN_BYTES. */
static inline uint32_t nx_gsi_ch_cntxt_0(const struct nx_gsi_channel *c)
{
    uint32_t v = nx_ipa_encode(CGSI_CH_C_CNTXT_0_CHTYPE_PROTOCOL, NX_GSI_TYPE_GPI);
    if (c->toward_ipa) v |= CGSI_CH_C_CNTXT_0_CHTYPE_DIR;
    return v | nx_ipa_encode(CGSI_CH_C_CNTXT_0_ELEMENT_SIZE, NX_GSI_ELEMENT);
}
static inline uint32_t nx_gsi_ch_cntxt_1(const struct nx_gsi_channel *c)
{
    return nx_ipa_encode(CGSI_CH_C_CNTXT_1_CH_R_LENGTH, c->tre_count * NX_GSI_ELEMENT) |
           nx_ipa_encode(CGSI_CH_C_CNTXT_1_CH_ERINDEX, c->evt_ring);
}
static inline uint32_t nx_gsi_ch_qos(const struct nx_gsi_channel *c)
{
    uint32_t v = nx_ipa_encode(CGSI_CH_C_QOS_WRR_WEIGHT, c->command ? 0xfu : 0u);
    if (!c->command) v |= nx_ipa_encode(CGSI_CH_C_QOS_PREFETCH_MODE, 1u);   /* ESCAPE_BUF_ONLY */
    v |= CGSI_CH_C_QOS_DB_IN_BYTES;                                         /* IPA v4.9+ */
    return v;
}
static inline uint32_t nx_gsi_ch_scratch_2(const struct nx_gsi_channel *c)
{
    return (uint32_t)c->trans_tre_max * NX_GSI_ELEMENT << 16;
}
static inline uint32_t nx_gsi_ch_scratch_3(uint32_t reg)
{
    return (2u * NX_GSI_ELEMENT) << 16 | (reg & 0xffffu);
}

static inline uint32_t nx_gsi_ch_cmd(uint32_t channel, uint32_t opcode)
{
    return nx_ipa_encode(CGSI_CH_CMD_CH_CHID, channel) | nx_ipa_encode(CGSI_CH_CMD_CH_OPCODE, opcode);
}
static inline uint32_t nx_gsi_ev_cmd(uint32_t ring, uint32_t opcode)
{
    return nx_ipa_encode(CGSI_EV_CH_CMD_EV_CHID, ring) | nx_ipa_encode(CGSI_EV_CH_CMD_EV_OPCODE, opcode);
}
static inline uint32_t nx_gsi_generic_cmd(uint32_t channel, uint32_t opcode, uint32_t ee, uint32_t params)
{
    return nx_ipa_encode(CGSI_GENERIC_CMD_GENERIC_OPCODE, opcode) |
           nx_ipa_encode(CGSI_GENERIC_CMD_GENERIC_CHID, channel) |
           nx_ipa_encode(CGSI_GENERIC_CMD_GENERIC_EE, ee) |
           nx_ipa_encode(CGSI_GENERIC_CMD_GENERIC_PARAMS, params);   /* v4.11+ */
}
static inline int nx_gsi_generic_result(uint32_t scratch_0)
{
    const uint32_t r = nx_ipa_decode(CGSI_CNTXT_SCRATCH_0_GENERIC_EE_RESULT, scratch_0);
    if (r == NX_GSI_GENERIC_SUCCESS || r == NX_GSI_GENERIC_INCORRECT_CHANNEL_STATE) return NX_IPA_OK;
    return r == NX_GSI_GENERIC_RETRY ? NX_IPA_EAGAIN : NX_IPA_EIO;
}
static inline uint32_t nx_gsi_state(uint32_t cntxt_0) { return nx_ipa_decode(CGSI_CH_C_CNTXT_0_CHSTATE, cntxt_0); }
static inline uint32_t nx_gsi_ev_state(uint32_t cntxt_0) { return nx_ipa_decode(CGSI_EV_CH_E_CNTXT_0_EV_CHSTATE, cntxt_0); }

/* Ring placement in one DMA block, largest first so every 2^n ring is naturally aligned. */
static inline uint32_t nx_gsi_place_rings(const struct nx_gsi_table *t, uint32_t room, struct nx_gsi_ring_place *p)
{
    uint32_t used = 0;
    if (!t || !p) return 0;
    __builtin_memset(p, 0, sizeof(*p));
    for (uint32_t size = 0x10000u; size >= NX_GSI_ELEMENT; size >>= 1) {
        for (unsigned i = 0; i < NX_GSI_CHANNEL_COUNT_MAX; i++) {
            const struct nx_gsi_channel *c = &t->ch[i];
            if (!c->defined) continue;
            if (c->tre_count * NX_GSI_ELEMENT == size) { p->offset[i] = used; used += size; }
            if (c->event_count * NX_GSI_ELEMENT == size) { p->evt_offset[c->evt_ring] = used; used += size; }
        }
    }
    return used <= room ? used : 0;
}

/* TRE/event encoding (gsi_trans.c) */
#define NX_IPA_TRE_CHAIN 0x1u
#define NX_IPA_TRE_IEOT 0x200u
#define NX_IPA_TRE_BEI 0x400u
#define NX_IPA_RE_XFER 0x2u
#define NX_IPA_RE_IMMD_CMD 0x3u

static inline void nx_ipa_cmd_tre(uint8_t tre[16], uint64_t addr, uint32_t len, uint32_t opcode, int last, int bei)
{
    uint32_t flags;
    nx_ipa_put_le64(tre, addr);
    nx_ipa_put_le16(tre + 8, opcode == NX_IPA_CMD_NONE ? len : opcode);
    nx_ipa_put_le16(tre + 10, 0);
    flags = (uint32_t)(opcode == NX_IPA_CMD_NONE ? NX_IPA_RE_XFER : NX_IPA_RE_IMMD_CMD) << 16;
    flags |= last ? NX_IPA_TRE_IEOT | (bei ? NX_IPA_TRE_BEI : 0u) : NX_IPA_TRE_CHAIN;
    nx_ipa_put_le32(tre + 12, flags);
}
static inline uint32_t nx_ipa_event_tre(const uint8_t ev[16]) { return nx_ipa_rd32(ev); }
static inline uint32_t nx_ipa_event_len(const uint8_t ev[16]) { return ev[8] | (uint32_t)ev[9] << 8; }
static inline uint32_t nx_ipa_event_code(const uint8_t ev[16]) { return ev[11]; }
static inline uint32_t nx_ipa_event_chid(const uint8_t ev[16]) { return ev[15]; }

/* ------------------------------------------------------------------ QMI INIT_DRIVER / handshake (ipa_qmi*) */
#define NX_QMI_REQUEST 0u
#define NX_QMI_RESPONSE 2u
#define NX_QMI_INDICATION 4u
#define NX_QMI_HDR 7u
#define NX_IPA_SERVICE 0x31u
#define NX_IPA_VERSION 1u
#define NX_HOST_INSTANCE 1u
#define NX_MODEM_INSTANCE 2u
#define NX_QMI_QRTR_INSTANCE(inst) (NX_IPA_VERSION | ((uint32_t)(inst) << 8))
#define NX_QMI_INDICATION_REGISTER 0x20u
#define NX_QMI_INIT_DRIVER 0x21u
#define NX_QMI_INIT_COMPLETE 0x22u
#define NX_QMI_DRIVER_INIT_COMPLETE 0x35u
#define NX_QMI_INIT_DRIVER_REQ_MAX 192u
#define NX_IPA_FNR_IDX_CNT 52u
#define NX_IPA_FNR_IDX_START 128u
#define NX_QMI_INIT_DRIVER_TIMEOUT_MS 60000u
#define NX_QMI_PLATFORM_MSM_ANDROID 3u

struct nx_qmi_buf { uint8_t *p; size_t room, len; int overflow; };
static inline void nx_qmi_put(struct nx_qmi_buf *b, const void *src, size_t n)
{
    if (b->len + n > b->room) { b->overflow = 1; return; }
    for (size_t i = 0; i < n; i++) b->p[b->len + i] = ((const uint8_t *)src)[i];
    b->len += n;
}
static inline void nx_qmi_u8(struct nx_qmi_buf *b, uint8_t v) { nx_qmi_put(b, &v, 1); }
static inline void nx_qmi_u16(struct nx_qmi_buf *b, uint16_t v)
{
    uint8_t x[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    nx_qmi_put(b, x, 2);
}
static inline void nx_qmi_u32(struct nx_qmi_buf *b, uint32_t v)
{
    uint8_t x[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    nx_qmi_put(b, x, 4);
}
static inline void nx_qmi_tlv_u8(struct nx_qmi_buf *b, uint8_t t, uint8_t v)
{
    nx_qmi_u8(b, t); nx_qmi_u16(b, 1); nx_qmi_u8(b, v);
}
static inline void nx_qmi_tlv_u32(struct nx_qmi_buf *b, uint8_t t, uint32_t v)
{
    nx_qmi_u8(b, t); nx_qmi_u16(b, 4); nx_qmi_u32(b, v);
}
static inline void nx_qmi_tlv_pair(struct nx_qmi_buf *b, uint8_t t, uint32_t a, uint32_t c)
{
    nx_qmi_u8(b, t); nx_qmi_u16(b, 8); nx_qmi_u32(b, a); nx_qmi_u32(b, c);
}
static inline void nx_qmi_header(struct nx_qmi_buf *b, uint8_t type, uint16_t txn, uint16_t msg)
{
    b->len = 0;
    b->overflow = 0;
    nx_qmi_u8(b, type); nx_qmi_u16(b, txn); nx_qmi_u16(b, msg); nx_qmi_u16(b, 0);
}
static inline size_t nx_qmi_finish(struct nx_qmi_buf *b)
{
    uint16_t body;
    if (b->overflow || b->len < NX_QMI_HDR) return 0;
    body = (uint16_t)(b->len - NX_QMI_HDR);
    b->p[5] = (uint8_t)body;
    b->p[6] = (uint8_t)(body >> 8);
    return b->len;
}

/* ipa_init_modem_driver_req_ei for the v5.5 25-region memory layout. */
static inline size_t nx_qmi_init_driver_req(uint8_t *out, size_t room, uint16_t txn, uint32_t mem_offset, int uc_loaded)
{
    struct nx_qmi_buf b = { out, room, 0, 0 };
    const struct cipa_mem *mh = nx_ipa_mem_find_default(NX_IPA_MEM_MODEM_HEADER);
    const struct cipa_mem *v4r = nx_ipa_mem_find_default(NX_IPA_MEM_V4_ROUTE);
    const struct cipa_mem *v6r = nx_ipa_mem_find_default(NX_IPA_MEM_V6_ROUTE);
    const struct cipa_mem *v4f = nx_ipa_mem_find_default(NX_IPA_MEM_V4_FILTER);
    const struct cipa_mem *v6f = nx_ipa_mem_find_default(NX_IPA_MEM_V6_FILTER);
    const struct cipa_mem *modem = nx_ipa_mem_find_default(NX_IPA_MEM_MODEM);
    const struct cipa_mem *proc = nx_ipa_mem_find_default(NX_IPA_MEM_MODEM_PROC_CTX);
    const struct cipa_mem *v4rh = nx_ipa_mem_find_default(NX_IPA_MEM_V4_ROUTE_HASHED);
    const struct cipa_mem *v6rh = nx_ipa_mem_find_default(NX_IPA_MEM_V6_ROUTE_HASHED);
    const struct cipa_mem *v4fh = nx_ipa_mem_find_default(NX_IPA_MEM_V4_FILTER_HASHED);
    const struct cipa_mem *v6fh = nx_ipa_mem_find_default(NX_IPA_MEM_V6_FILTER_HASHED);
    const struct cipa_mem *quota = nx_ipa_mem_find_default(NX_IPA_MEM_STATS_QUOTA_MODEM);
    const struct cipa_mem *drop = nx_ipa_mem_find_default(NX_IPA_MEM_STATS_DROP);
    const struct cipa_mem *stats = nx_ipa_mem_find_default(NX_IPA_MEM_STATS_FILTER_ROUTE);
    if (!mh || !v4r || !v6r || !v4f || !v6f || !modem || !proc || !v4rh || !v6rh ||
        !v4fh || !v6fh || !quota || !drop || !stats) return 0;
    nx_qmi_header(&b, NX_QMI_REQUEST, txn, NX_QMI_INIT_DRIVER);
    nx_qmi_u8(&b, 0x10); nx_qmi_u16(&b, 4); nx_qmi_u32(&b, NX_QMI_PLATFORM_MSM_ANDROID);
    {
        const uint32_t start = mem_offset + mh->offset;
        nx_qmi_tlv_pair(&b, 0x11, start, start + mh->size - 1u);
    }
    nx_qmi_tlv_pair(&b, 0x12, mem_offset + v4r->offset, CIPA_MODEM_ROUTE_COUNT - 1u);
    nx_qmi_tlv_pair(&b, 0x13, mem_offset + v6r->offset, CIPA_MODEM_ROUTE_COUNT - 1u);
    nx_qmi_tlv_u32(&b, 0x14, mem_offset + v4f->offset);
    nx_qmi_tlv_u32(&b, 0x15, mem_offset + v6f->offset);
    nx_qmi_tlv_pair(&b, 0x16, mem_offset + modem->offset, modem->size);
    nx_qmi_tlv_u32(&b, 0x17, cipa_endpoints[CIPA_EP_AP_MODEM_RX].endpoint);
    nx_qmi_tlv_u8(&b, 0x18, uc_loaded ? 1u : 0u);
    {
        const uint32_t ctx = mem_offset + proc->offset;
        nx_qmi_tlv_pair(&b, 0x19, ctx, ctx + proc->size - 1u);
    }
    /* no compression table (0x1a) */
    nx_qmi_tlv_pair(&b, 0x1b, mem_offset + v4rh->offset, CIPA_MODEM_ROUTE_COUNT - 1u);
    nx_qmi_tlv_pair(&b, 0x1c, mem_offset + v6rh->offset, CIPA_MODEM_ROUTE_COUNT - 1u);
    nx_qmi_tlv_u32(&b, 0x1d, mem_offset + v4fh->offset);
    nx_qmi_tlv_u32(&b, 0x1e, mem_offset + v6fh->offset);
    nx_qmi_tlv_u32(&b, 0x1f, mem_offset + quota->offset);
    nx_qmi_tlv_u32(&b, 0x20, mem_offset + quota->size);   /* matches mainline init_modem_driver_req */
    nx_qmi_tlv_u32(&b, 0x21, mem_offset + drop->offset);
    nx_qmi_tlv_u32(&b, 0x22, mem_offset + drop->size);
    /* hw_filter_stats_info (TLV 0x23): 52 FnR counters at stats region start, indices 128..179.
     * smem_info (0x24) and per_stats_smem_info (0x25) stay unset on the whole-SMEM-map path. */
    nx_qmi_u8(&b, 0x23); nx_qmi_u16(&b, 10);
    nx_qmi_u32(&b, mem_offset + stats->offset);
    nx_qmi_u32(&b, NX_IPA_FNR_IDX_CNT * 16u);
    nx_qmi_u8(&b, NX_IPA_FNR_IDX_START);
    nx_qmi_u8(&b, NX_IPA_FNR_IDX_START + NX_IPA_FNR_IDX_CNT - 1u);
    return nx_qmi_finish(&b);
}

static inline size_t nx_qmi_success_rsp(uint8_t *out, size_t room, uint16_t txn, uint16_t msg)
{
    struct nx_qmi_buf b = { out, room, 0, 0 };
    nx_qmi_header(&b, NX_QMI_RESPONSE, txn, msg);
    nx_qmi_u8(&b, 0x02); nx_qmi_u16(&b, 4); nx_qmi_u16(&b, 0); nx_qmi_u16(&b, 0);
    return nx_qmi_finish(&b);
}
static inline size_t nx_qmi_init_complete_ind(uint8_t *out, size_t room, uint16_t txn)
{
    struct nx_qmi_buf b = { out, room, 0, 0 };
    nx_qmi_header(&b, NX_QMI_INDICATION, txn, NX_QMI_INIT_COMPLETE);
    nx_qmi_u8(&b, 0x02); nx_qmi_u16(&b, 4); nx_qmi_u16(&b, 0); nx_qmi_u16(&b, 0);
    return nx_qmi_finish(&b);
}

struct nx_qmi_msg { uint8_t type; uint16_t txn, id; const uint8_t *tlv; uint16_t tlv_len; };
static inline int nx_qmi_parse(const uint8_t *p, size_t n, struct nx_qmi_msg *m)
{
    if (!p || !m || n < NX_QMI_HDR) return 0;
    m->type = p[0];
    m->txn = (uint16_t)(p[1] | p[2] << 8);
    m->id = (uint16_t)(p[3] | p[4] << 8);
    m->tlv_len = (uint16_t)(p[5] | p[6] << 8);
    m->tlv = p + NX_QMI_HDR;
    return (size_t)m->tlv_len + NX_QMI_HDR <= n;
}
static inline const uint8_t *nx_qmi_find(const struct nx_qmi_msg *m, uint8_t type, uint16_t *len)
{
    for (uint32_t at = 0; at + 3u <= m->tlv_len;) {
        const uint16_t l = (uint16_t)(m->tlv[at + 1] | m->tlv[at + 2] << 8);
        if (at + 3u + l > m->tlv_len) return NULL;
        if (m->tlv[at] == type) { *len = l; return m->tlv + at + 3; }
        at += 3u + l;
    }
    return NULL;
}
static inline uint32_t nx_qmi_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline int nx_qmi_result(const struct nx_qmi_msg *m, uint16_t *error)
{
    uint16_t l;
    const uint8_t *v = nx_qmi_find(m, 0x02, &l);
    if (!v || l < 4) { *error = 0xffff; return -1; }
    *error = (uint16_t)(v[2] | v[3] << 8);
    return (v[0] | v[1] << 8) ? -1 : 0;
}
struct nx_qmi_init_driver_rsp {
    int ok;
    uint16_t error;
    int has_ctrl, has_default, has_pending;
    uint32_t ctrl_end_pt, default_end_pt;
    uint8_t pending;
};
static inline int nx_qmi_init_driver_rsp_parse(const struct nx_qmi_msg *m, struct nx_qmi_init_driver_rsp *r)
{
    uint16_t l;
    const uint8_t *v;
    if (m->type != NX_QMI_RESPONSE || m->id != NX_QMI_INIT_DRIVER) return 0;
    r->ok = nx_qmi_result(m, &r->error) == 0;
    r->has_ctrl = (v = nx_qmi_find(m, 0x10, &l)) && l == 4;
    if (r->has_ctrl) r->ctrl_end_pt = nx_qmi_le32(v);
    r->has_default = (v = nx_qmi_find(m, 0x11, &l)) && l == 4;
    if (r->has_default) r->default_end_pt = nx_qmi_le32(v);
    r->has_pending = (v = nx_qmi_find(m, 0x12, &l)) && l == 1;
    if (r->has_pending) r->pending = v[0];
    return 1;
}

struct nx_qmi_handshake {
    int initial_boot;
    int uc_ready;
    int modem_ready;
    int indication_requested;
    int indication_sent;
    int modem_started;
};
static inline void nx_qmi_setup(struct nx_qmi_handshake *h)
{
    __builtin_memset(h, 0, sizeof(*h));
    h->initial_boot = 1;
}
/* ipa_qmi_teardown / ipa_server_bye: only per-boot flags go; uc_ready/initial_boot persist. */
static inline void nx_qmi_teardown(struct nx_qmi_handshake *h)
{
    h->modem_ready = h->indication_requested = h->indication_sent = h->modem_started = 0;
}
static inline int nx_qmi_is_modem_service(uint32_t service, uint32_t instance)
{
    return service == NX_IPA_SERVICE && instance == NX_QMI_QRTR_INSTANCE(NX_MODEM_INSTANCE);
}
struct nx_qmi_step { int send_init_complete, start_modem; };
/* ipa_qmi_ready + ipa_qmi_indication.  Loop while send_init_complete; notify indication_sent then call again. */
static inline struct nx_qmi_step nx_qmi_ready_step(struct nx_qmi_handshake *h)
{
    struct nx_qmi_step s = { 0, 0 };
    if (!h->modem_ready || !h->uc_ready) return s;
    if (h->indication_requested && !h->indication_sent) { s.send_init_complete = 1; return s; }
    if (h->initial_boot) {
        if (!h->indication_sent) return s;
        h->initial_boot = 0;
    }
    if (!h->modem_started) { h->modem_started = 1; s.start_modem = 1; }
    return s;
}
static inline void nx_qmi_indication_sent(struct nx_qmi_handshake *h) { h->indication_sent = 1; }
static inline void nx_qmi_on_indication_register_answered(struct nx_qmi_handshake *h) { h->indication_requested = 1; }
static inline void nx_qmi_on_driver_init_complete_answered(struct nx_qmi_handshake *h) { h->uc_ready = 1; }
static inline void nx_qmi_on_init_driver_success(struct nx_qmi_handshake *h) { h->modem_ready = 1; }

/* ------------------------------------------------------------------ AP_MODEM data path: v5.5 endpoint facts and QMAP MAPv4 framing
 * Ported from the QcomBaseband Coachz IPA v4.2 model (coachz_ipa_modem_proto.h) and applied to the pinned v5.5 endpoint table.
 * The endpoint ids/channels below are the SM8550 v5.5 values from Nx729jIpaV55.h; note that upstream QcomBaseband's
 * coachz_bb_data.h hardcodes v4.2 endpoints 1/9 in DPM Open Port, so a board override is required before baseband data binds. */
#define NX_IPA_AP_MODEM_TX_ENDPOINT 2u
#define NX_IPA_AP_MODEM_RX_ENDPOINT 24u   /* Fuxi SM8550 reference: moved from 23 to 24 */
#define NX_IPA_AP_MODEM_TX_CHANNEL 11u
#define NX_IPA_AP_MODEM_RX_CHANNEL 1u
#define NX_IPA_AP_COMMAND_TX_CHANNEL 12u
#define NX_IPA_AP_LAN_RX_CHANNEL 13u
#define NX_IPA_MAP_HEADER 4u
#define NX_IPA_MAP_UL_CSUM_HEADER 4u
#define NX_IPA_MAP_DL_CSUM_TRAILER 8u
#define NX_IPA_MAP_PAD_LEN_MASK 0x3fu
#define NX_IPA_MAP_CMD_FLAG 0x80u
#define NX_IPA_MAP_MAX_MUX 255u
#define NX_IPA_MTU 1500u
#define NX_IPA_DATA_FORMAT_QMAPV4 0x0du   /* RMNET ingress deaggregation | MAP CKSUMV4 | egress MAP CKSUMV4 */

/* v5.5 AP_MODEM TX/RX endpoints must both be QMAP with checksum offload, RX aggregated closing on EOF, no RX status. */
static inline int nx_ipa_modem_format_valid_default(void)
{
    const struct cipa_endpoint *tx = &cipa_endpoints[CIPA_EP_AP_MODEM_TX];
    const struct cipa_endpoint *rx = &cipa_endpoints[CIPA_EP_AP_MODEM_RX];
    return nx_ipa_endpoint_defined(tx) && nx_ipa_endpoint_defined(rx) &&
           tx->toward_ipa && !rx->toward_ipa &&
           tx->qmap && rx->qmap && !rx->status_enable && rx->aggregation &&
           tx->checksum && rx->checksum &&
           rx->rx_aggr_close_eof && rx->rx_buffer_size >= NX_IPA_MTU + 256u;
}
static inline uint32_t nx_ipa_modem_headroom(uint32_t data_format)
{
    return NX_IPA_MAP_HEADER + (data_format & 0x08u ? NX_IPA_MAP_UL_CSUM_HEADER : 0u);
}

/* Egress MAPv4 frame: [flags=0][mux][pkt_len BE16][UL csum header zeros (if v4)][IP packet].  Returns frame length or 0. */
static inline uint32_t nx_ipa_qmap_egress(uint8_t *out, uint32_t room, const uint8_t *ip, uint32_t ip_len,
                                          uint32_t mux_id, uint32_t data_format)
{
    const uint32_t extra = data_format & 0x08u ? NX_IPA_MAP_UL_CSUM_HEADER : 0u;
    const uint32_t total = NX_IPA_MAP_HEADER + extra + ip_len;
    if (!out || !ip || !ip_len || ip_len > 0xffffu || mux_id >= NX_IPA_MAP_MAX_MUX || total > room) return 0;
    out[0] = 0;
    out[1] = (uint8_t)mux_id;
    out[2] = (uint8_t)(ip_len >> 8);
    out[3] = (uint8_t)ip_len;
    for (uint32_t i = 0; i < extra; i++) out[NX_IPA_MAP_HEADER + i] = 0;
    for (uint32_t i = 0; i < ip_len; i++) out[NX_IPA_MAP_HEADER + extra + i] = ip[i];
    return total;
}

struct nx_ipa_qmap_packet {
    uint32_t consumed;       /* 0 ends deaggregation of this buffer */
    int command;             /* MAP command: dropped unless commands are enabled (they are not in MAPv4 data format) */
    uint32_t mux_id, ip_offset, ip_len, ip_version;
};
/* Ingress MAPv4 deaggregation step: [flags][mux][pkt_len BE16][pad][IP packet][DL csum trailer]. */
static inline struct nx_ipa_qmap_packet nx_ipa_qmap_ingress_next(const uint8_t *p, uint32_t resid, uint32_t data_format)
{
    struct nx_ipa_qmap_packet r = { 0, 0, 0, 0, 0, 0 };
    if (!p || resid < NX_IPA_MAP_HEADER) return r;
    const uint32_t pkt_len = (uint32_t)p[2] << 8 | p[3];
    if (!pkt_len) return r;
    uint32_t len = pkt_len + NX_IPA_MAP_HEADER;
    if (data_format & 0x04u) len += NX_IPA_MAP_DL_CSUM_TRAILER;
    if (resid < len) return r;
    r.consumed = len;
    r.command = !!(p[0] & NX_IPA_MAP_CMD_FLAG);
    r.mux_id = p[1];
    const uint32_t pad = p[0] & NX_IPA_MAP_PAD_LEN_MASK;
    r.ip_offset = NX_IPA_MAP_HEADER;
    r.ip_len = pkt_len > pad ? pkt_len - pad : 0u;
    r.ip_version = r.ip_len ? (uint32_t)(p[NX_IPA_MAP_HEADER] >> 4) : 0u;
    return r;
}
static inline int nx_ipa_qmap_deliverable(const struct nx_ipa_qmap_packet *p, const uint8_t *mux_present)
{
    return p && !p->command && p->mux_id < NX_IPA_MAP_MAX_MUX && mux_present && mux_present[p->mux_id] && p->ip_len != 0;
}

#endif /* NX729J_IPA_PROTO_H */
