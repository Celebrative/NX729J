/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * NX729J SM8550 IPA v5.5 core: probe-time configuration, GSI setup primitives and
 * the command TX channel.  All hardware access goes through Nx729jIpaIo callbacks
 * so the same code runs on device memory and on synthetic host fixtures.
 *
 * Register offsets are relative to the mainline "ipa-reg" mapping (0x3f40000 on
 * SM8550, i.e. the vendor ipa-base 0x3e00000 + qcom,ipa-cfg-offset 0x140000),
 * "ipa-shared" (0x3f50000/0x5000) and "gsi" (0x3e04000/0xfc000).
 */
#ifndef NX729J_IPA_CORE_H
#define NX729J_IPA_CORE_H

#include "Nx729jIpaProto.h"

struct Nx729jIpaIo {
    uint32_t (*reg_read)(void *ctx, uint32_t offset);
    void (*reg_write)(void *ctx, uint32_t offset, uint32_t value);
    uint32_t (*shared_read)(void *ctx, uint32_t offset);
    void (*shared_write)(void *ctx, uint32_t offset, uint32_t value);
    uint32_t (*gsi_read)(void *ctx, uint32_t offset);
    void (*gsi_write)(void *ctx, uint32_t offset, uint32_t value);
    void (*delay_us)(void *ctx, uint32_t usec);
    void *ctx;
};

struct Nx729jIpa {
    struct Nx729jIpaIo io;
    uint32_t shared_bytes;        /* mapped "ipa-shared" size; 0 uses NX729J_IPA_SHARED_BYTES */
    uint32_t mem_offset, mem_size;
    uint32_t available_tx, available_rx_base, available_limit;
    uint32_t irq_enabled;         /* ipa_interrupt.enabled */
    uint64_t suspend_enabled;     /* endpoints with TX_SUSPEND on (36 endpoint bits) */
    int uc_powered, uc_loaded, uc_power_held_once;
    uint32_t last_uc_event, last_uc_response, uc_load_count;
    int (*retention)(void *ctx, int enable);
    void *retention_ctx;
    void *zero_virt;              /* NX_IPA_MEM_MAX zeroed DMA buffer for ipa_mem_setup/table_setup */
    uint64_t zero_addr;
};

struct Nx729jGsi {
    struct Nx729jIpaIo io;
    struct nx_gsi_table t;
    struct nx_gsi_counts n;
    struct nx_gsi_ring_place place;
    uint8_t *ring_virt;
    uint64_t ring_phys;
    uint32_t ring_bytes;
    uint32_t type_enabled, ieob_enabled;
    uint32_t ch_index[NX_GSI_CHANNEL_COUNT_MAX];
    uint32_t evt_index[NX_GSI_EVT_RING_COUNT_MAX];
    volatile int completed;
    int result;
    uint32_t ieob_pending;
    uint32_t cmd_timeout_us;
};

struct Nx729jIpaCmd {
    struct Nx729jIpa *ipa;
    struct Nx729jGsi *gsi;
    uint8_t *dma_virt;
    uint64_t dma_phys;
    uint32_t channel, tre_count, evt_ring;
    uint32_t dma_bytes;
};

/* ipa_config order: hardware, memory, interrupt, uC, endpoint, table, resource. */
int nx729j_ipa_configure(struct Nx729jIpa *ipa);

/* ipa_setup: program AP endpoints, start command TX, ipa_mem_setup and ipa_table_setup. */
int nx729j_ipa_endpoint_setup(struct Nx729jIpa *ipa);
void nx729j_ipa_modem_starting(struct Nx729jIpa *ipa);
void nx729j_ipa_interrupt(struct Nx729jIpa *ipa);
void nx729j_ipa_uc_panic(struct Nx729jIpa *ipa);
void nx729j_ipa_suspend_enable(struct Nx729jIpa *ipa, uint32_t endpoint, int enable);

int nx729j_gsi_init(struct Nx729jGsi *gsi, struct Nx729jIpaIo io, void *ring_virt, uint64_t ring_phys, uint32_t ring_bytes);
int nx729j_gsi_setup(struct Nx729jGsi *gsi);
void nx729j_gsi_interrupt(struct Nx729jGsi *gsi);
int nx729j_gsi_channel_start(struct Nx729jGsi *gsi, uint32_t channel);
int nx729j_gsi_generic_command(struct Nx729jGsi *gsi, uint32_t channel, uint32_t opcode, uint32_t params, int *result);
void nx729j_gsi_channel_doorbell(struct Nx729jGsi *gsi, uint32_t channel, uint32_t index);
void nx729j_gsi_evt_ring_doorbell(struct Nx729jGsi *gsi, uint32_t ring, uint32_t index);
void *nx729j_gsi_ring_entry(struct Nx729jGsi *gsi, uint32_t channel, int event, uint32_t index);
void nx729j_gsi_ieob_enable_one(struct Nx729jGsi *gsi, uint32_t ring);

int nx729j_ipa_cmd_init(struct Nx729jIpaCmd *c, struct Nx729jIpa *ipa, struct Nx729jGsi *gsi,
                        void *dma_virt, uint64_t dma_phys, uint32_t bytes);
int nx729j_ipa_cmd_run(struct Nx729jIpaCmd *c, const struct nx_ipa_imm_cmd *cmds, unsigned count);
int nx729j_ipa_setup_commands(struct Nx729jIpaCmd *c);

#endif /* NX729J_IPA_CORE_H */
