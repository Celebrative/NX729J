/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * NX729J SM8550 IPA v5.5 / QRTR board bridge.  See Nx729jIpaModem.h.
 *
 * Host-testable: all hardware, DMA, interrupt and QRTR transport access goes
 * through callbacks or through the Nx729jCellular state machine.  No register
 * values are synthesized here; register offsets and tables come from the
 * generated Nx729jIpaV55.h and Nx729jIpaProto.h.
 */
#include "Nx729jIpaModem.h"

#include <string.h>

/* ipa_fws PAS firmware loader lives in the same translation unit so the
 * board build (which compiles Nx729jIpaModem.c) needs no script change. */
#include "Nx729jIpaFirmware.inc"

static const struct {
    unsigned window;
    uint32_t base;
    uint32_t size;
} kIpaWindows[NxIpaWindowCount] = {
    {NxIpaWindowReg, NX729J_IPA_REG_PA, NX729J_IPA_REG_BYTES},
    {NxIpaWindowShared, NX729J_IPA_SHARED_PA, NX729J_IPA_SHARED_BYTES},
    {NxIpaWindowGsi, NX729J_IPA_GSI_PA, NX729J_IPA_GSI_BYTES},
};

static const char *state_name(int state)
{
    switch (state) {
    case NxIpaModemStateOff: return "off";
    case NxIpaModemStateMapped: return "mapped";
    case NxIpaModemStateConfigured: return "configured";
    case NxIpaModemStateWaitingSetupReady: return "waiting-setup-ready";
    case NxIpaModemStateGsiReady: return "gsi-ready";
    case NxIpaModemStateSetup: return "setup";
    case NxIpaModemStateQmiWaitService: return "qmi-wait-service";
    case NxIpaModemStateQmiInitDriverSent: return "qmi-init-driver-sent";
    case NxIpaModemStateQmiModemReady: return "qmi-modem-ready";
    case NxIpaModemStateStarted: return "started";
    case NxIpaModemStateFailed: return "failed";
    default: return "unknown";
    }
}

static const char *error_name(int error)
{
    switch (error) {
    case NxIpaModemOk: return "ok";
    case NxIpaModemErrArgument: return "argument";
    case NxIpaModemErrOrder: return "order";
    case NxIpaModemErrMap: return "map";
    case NxIpaModemErrIrq: return "irq";
    case NxIpaModemErrDma: return "dma";
    case NxIpaModemErrConfigure: return "ipa-configure";
    case NxIpaModemErrGsiInit: return "gsi-init";
    case NxIpaModemErrGsiSetup: return "gsi-setup";
    case NxIpaModemErrCmdInit: return "command-init";
    case NxIpaModemErrCmdSetup: return "command-setup";
    case NxIpaModemErrSetupTimeout: return "setup-timeout";
    case NxIpaModemErrQmiTimeout: return "qmi-init-driver-timeout";
    case NxIpaModemErrQmi: return "qmi";
    case NxIpaModemErrSend: return "send";
    default: return "unknown";
    }
}

const char *nx729j_ipa_modem_state_name(int state) { return state_name(state); }
const char *nx729j_ipa_modem_error_name(int error) { return error_name(error); }

static void bridge_state(struct Nx729jIpaModem *b, int state)
{
    if (b->state == state) return;
    b->state = state;
    if (b->ops.trace) b->ops.trace(b->ops.context, state, 0);
}

static void bridge_release_dma(struct Nx729jIpaModem *b)
{
    if (b->cmd_virt && b->cmd_phys && b->ops.dma_free) {
        b->ops.dma_free(b->ops.context, b->cmd_phys, b->cmd_virt, b->cmd_bytes);
    }
    if (b->ring_virt && b->ring_phys && b->ops.dma_free) {
        b->ops.dma_free(b->ops.context, b->ring_phys, b->ring_virt, b->ring_bytes);
    }
    if (b->zero_virt && b->zero_phys && b->ops.dma_free) {
        b->ops.dma_free(b->ops.context, b->zero_phys, b->zero_virt, b->zero_bytes);
    }
    b->cmd_virt = b->ring_virt = b->zero_virt = NULL;
    b->cmd_phys = b->ring_phys = b->zero_phys = 0;
    b->cmd_bytes = b->ring_bytes = b->zero_bytes = 0;
}

static void bridge_release_all(struct Nx729jIpaModem *b)
{
    bridge_release_dma(b);
    for (unsigned i = NxIpaWindowCount; i-- > 0;) {
        if (b->window[i] && b->ops.unmap_window) b->ops.unmap_window(b->ops.context, i);
        b->window[i] = NULL;
    }
    b->ipa.io.reg_read = NULL;
    b->ipa.io.reg_write = NULL;
    b->ipa.io.shared_read = NULL;
    b->ipa.io.shared_write = NULL;
    b->ipa.io.gsi_read = NULL;
    b->ipa.io.gsi_write = NULL;
    b->ipa.io.ctx = NULL;
    b->ipa.zero_virt = NULL;
    b->ipa.zero_addr = 0;
    b->local_service_added = 0;
    b->init_driver_sent = 0;
    b->qmi_deadline_ms = 0;
    b->setup_deadline_ms = 0;
    b->retry_after_ms = 0;
}

static int bridge_fail_cleanup(struct Nx729jIpaModem *b, int error)
{
    if (b->state != NxIpaModemStateFailed) b->failed_state = b->state;
    b->last_error = error;
    bridge_release_all(b);
    b->state = NxIpaModemStateFailed;
    if (b->ops.trace) b->ops.trace(b->ops.context, NxIpaModemStateFailed, error);
    return NxIpaModemStateFailed;
}

static int bridge_fail_runtime(struct Nx729jIpaModem *b, int error)
{
    if (b->state != NxIpaModemStateFailed) b->failed_state = b->state;
    b->last_error = error;
    bridge_release_all(b);
    b->state = NxIpaModemStateFailed;
    if (b->ops.trace) b->ops.trace(b->ops.context, NxIpaModemStateFailed, error);
    return NxIpaModemStateFailed;
}

void nx729j_ipa_modem_config_defaults(Nx729jIpaModemConfig *config)
{
    if (!config) return;
    memset(config, 0, sizeof *config);
    config->local_port = NX729J_IPA_MODEM_LOCAL_PORT;
    config->setup_timeout_ms = NX729J_IPA_MODEM_SETUP_TIMEOUT_MS;
    config->qmi_timeout_ms = NX_QMI_INIT_DRIVER_TIMEOUT_MS;
    config->ring_bytes = NX729J_IPA_MODEM_RING_BYTES;
    config->cmd_bytes = NX729J_IPA_MODEM_CMD_BYTES;
    config->zero_bytes = NX729J_IPA_MODEM_ZERO_BYTES;
}

int nx729j_ipa_modem_init(struct Nx729jIpaModem *bridge, const Nx729jIpaModemConfig *config,
                          const Nx729jIpaModemOps *ops, Nx729jCellular *cell)
{
    if (!bridge || !ops || !ops->map_window || !ops->unmap_window || !ops->read32 || !ops->write32 ||
        !ops->dma_alloc || !ops->dma_free || !ops->cache_clean)
        return NxIpaModemErrArgument;
    memset(bridge, 0, sizeof *bridge);
    if (config) bridge->config = *config;
    else nx729j_ipa_modem_config_defaults(&bridge->config);
    if (!bridge->config.local_port) bridge->config.local_port = NX729J_IPA_MODEM_LOCAL_PORT;
    if (!bridge->config.setup_timeout_ms) bridge->config.setup_timeout_ms = NX729J_IPA_MODEM_SETUP_TIMEOUT_MS;
    if (!bridge->config.qmi_timeout_ms) bridge->config.qmi_timeout_ms = NX_QMI_INIT_DRIVER_TIMEOUT_MS;
    if (!bridge->config.ring_bytes) bridge->config.ring_bytes = NX729J_IPA_MODEM_RING_BYTES;
    if (!bridge->config.cmd_bytes) bridge->config.cmd_bytes = NX729J_IPA_MODEM_CMD_BYTES;
    if (!bridge->config.zero_bytes) bridge->config.zero_bytes = NX729J_IPA_MODEM_ZERO_BYTES;
    bridge->ops = *ops;
    bridge->cell = cell;
    bridge->local_port = bridge->config.local_port;
    bridge->state = NxIpaModemStateOff;
    bridge->last_error = NxIpaModemOk;
    bridge->last_native_error = 0;
    bridge->failed_state = NxIpaModemStateOff;
    return NxIpaModemOk;
}

/* ---- register/DMA adapters into Nx729jIpaIo ---- */
static uint32_t ipa_reg_read(void *ctx, uint32_t offset)
{
    struct Nx729jIpaModem *b = ctx;
    return b->ops.read32(b->ops.context, NxIpaWindowReg, b->window[NxIpaWindowReg], offset);
}
static void ipa_reg_write(void *ctx, uint32_t offset, uint32_t value)
{
    struct Nx729jIpaModem *b = ctx;
    b->ops.write32(b->ops.context, NxIpaWindowReg, b->window[NxIpaWindowReg], offset, value);
}
static uint32_t ipa_shared_read(void *ctx, uint32_t offset)
{
    struct Nx729jIpaModem *b = ctx;
    return b->ops.read32(b->ops.context, NxIpaWindowShared, b->window[NxIpaWindowShared], offset);
}
static void ipa_shared_write(void *ctx, uint32_t offset, uint32_t value)
{
    struct Nx729jIpaModem *b = ctx;
    b->ops.write32(b->ops.context, NxIpaWindowShared, b->window[NxIpaWindowShared], offset, value);
}
static uint32_t ipa_gsi_read(void *ctx, uint32_t offset)
{
    struct Nx729jIpaModem *b = ctx;
    return b->ops.read32(b->ops.context, NxIpaWindowGsi, b->window[NxIpaWindowGsi], offset);
}
static void ipa_gsi_write(void *ctx, uint32_t offset, uint32_t value)
{
    struct Nx729jIpaModem *b = ctx;
    b->ops.write32(b->ops.context, NxIpaWindowGsi, b->window[NxIpaWindowGsi], offset, value);
}
static void ipa_delay(void *ctx, uint32_t us)
{
    struct Nx729jIpaModem *b = ctx;
    if (b->ops.delay_us) b->ops.delay_us(b->ops.context, us);
}

static void bridge_irq_ipa(void *arg)
{
    struct Nx729jIpaModem *b = arg;
    if (!b) return;
    __atomic_fetch_or(&b->irq_pending, 1u, __ATOMIC_RELEASE);
    if (b->ops.wake) b->ops.wake(b->ops.context);
}

static void bridge_irq_gsi(void *arg)
{
    struct Nx729jIpaModem *b = arg;
    if (!b) return;
    __atomic_fetch_or(&b->irq_pending, 2u, __ATOMIC_RELEASE);
    if (b->ops.wake) b->ops.wake(b->ops.context);
}

void nx729j_ipa_modem_interrupt(struct Nx729jIpaModem *b, uint32_t spi)
{
    if (!b) return;
    if (spi == NX729J_IPA_IRQ_SPI) bridge_irq_ipa(b);
    else if (spi == NX729J_GSI_IRQ_SPI) bridge_irq_gsi(b);
}

static void bridge_dispatch_irqs(struct Nx729jIpaModem *b)
{
    const uint32_t pending = __atomic_exchange_n(&b->irq_pending, 0u, __ATOMIC_ACQ_REL);
    if (pending & 1u) {
        b->ipa_irqs++;
        nx729j_ipa_interrupt(&b->ipa);
    }
    if ((pending & 2u) && b->state >= NxIpaModemStateSetup && b->state != NxIpaModemStateFailed) {
        b->gsi_irqs++;
        nx729j_gsi_interrupt(&b->gsi);
    }
}

int nx729j_ipa_modem_configure(struct Nx729jIpaModem *b)
{
    if (!b) return NxIpaModemErrArgument;
    if (b->state != NxIpaModemStateOff) return NxIpaModemErrOrder;

    for (unsigned i = 0; i < NxIpaWindowCount; ++i) {
        volatile uint8_t *mapped = NULL;
        const int rc = b->ops.map_window(b->ops.context, kIpaWindows[i].window, kIpaWindows[i].base,
                                         kIpaWindows[i].size, &mapped);
        if (rc || !mapped) {
            b->last_native_error = rc;
            return bridge_fail_cleanup(b, NxIpaModemErrMap);
        }
        b->window[kIpaWindows[i].window] = mapped;
    }
    bridge_state(b, NxIpaModemStateMapped);

    if (b->ops.attach_irq) {
        if (b->ops.attach_irq(b->ops.context, NX729J_IPA_IRQ_SPI, bridge_irq_ipa, b) ||
            b->ops.attach_irq(b->ops.context, NX729J_GSI_IRQ_SPI, bridge_irq_gsi, b)) {
            return bridge_fail_cleanup(b, NxIpaModemErrIrq);
        }
    }

    if (b->ops.dma_alloc(b->ops.context, b->config.zero_bytes, 0x1000u, &b->zero_phys, &b->zero_virt) ||
        !b->zero_phys || !b->zero_virt) {
        b->zero_virt = NULL;
        b->zero_phys = 0;
        return bridge_fail_cleanup(b, NxIpaModemErrDma);
    }
    b->zero_bytes = b->config.zero_bytes;
    memset(b->zero_virt, 0, b->zero_bytes);
    if (b->ops.cache_clean) b->ops.cache_clean(b->ops.context, b->zero_virt, b->zero_bytes);

    memset(&b->ipa, 0, sizeof b->ipa);
    b->ipa.io.reg_read = ipa_reg_read;
    b->ipa.io.reg_write = ipa_reg_write;
    b->ipa.io.shared_read = ipa_shared_read;
    b->ipa.io.shared_write = ipa_shared_write;
    b->ipa.io.gsi_read = ipa_gsi_read;
    b->ipa.io.gsi_write = ipa_gsi_write;
    b->ipa.io.delay_us = ipa_delay;
    b->ipa.io.ctx = b;
    b->ipa.shared_bytes = NX729J_IPA_SHARED_BYTES;
    b->ipa.zero_virt = b->zero_virt;
    b->ipa.zero_addr = b->zero_phys;
    const int rc = nx729j_ipa_configure(&b->ipa);
    if (rc) {
        b->last_native_error = rc;
        return bridge_fail_cleanup(b, NxIpaModemErrConfigure);
    }
    bridge_state(b, NxIpaModemStateConfigured);
    return NxIpaModemOk;
}

static void bridge_qrtr_noop(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from_port,
                             const uint8_t *data, uint32_t length)
{
    (void)context; (void)q; (void)port; (void)node; (void)from_port; (void)data; (void)length;
}

static int bridge_qrtr_send(struct Nx729jIpaModem *b, uint32_t node, uint32_t port, const void *data, uint32_t length)
{
    Nx729jCellular *cell = b->cell;
    if (!cell || !data || !length || !cell->qrtr_initialized || !cell->qrtr_link_up) {
        b->qmi_send_failures++;
        return -1;
    }
    if (!cell->ch_qrtr || !cell->ch_qrtr->up) {
        b->qmi_send_failures++;
        return -1;
    }
    if (qcom_qrtr_send_data(&cell->qrtr, b->local_port, node, port, (const uint8_t *)data, length)) {
        b->qmi_send_failures++;
        return -1;
    }
    return 0;
}

static int bridge_qmi_ready(struct Nx729jIpaModem *b)
{
    uint8_t message[48];
    for (unsigned guard = 0; guard < 4; ++guard) {
        const struct nx_qmi_step step = nx_qmi_ready_step(&b->hs);
        if (step.send_init_complete) {
            const uint32_t node = b->peer_known ? b->peer_node : b->modem_node;
            const uint32_t port = b->peer_known ? b->peer_port : b->modem_port;
            const size_t n = nx_qmi_init_complete_ind(message, sizeof message, ++b->txn);
            if (!n || bridge_qrtr_send(b, node, port, message, (uint32_t)n)) {
                b->retry_after_ms = b->last_now_ms + 1000u;
                return NxIpaModemErrSend;
            }
            b->init_complete_sent++;
            nx_qmi_indication_sent(&b->hs);
            continue;
        }
        if (step.start_modem) {
            b->start_calls++;
            if (b->config.on_modem_started) b->config.on_modem_started(b->config.callback_context);
            else b->start_failures++;
            bridge_state(b, NxIpaModemStateStarted);
            return NxIpaModemOk;
        }
        break;
    }
    return NxIpaModemOk;
}

static int bridge_send_init_driver(struct Nx729jIpaModem *b)
{
    uint8_t message[NX_QMI_INIT_DRIVER_REQ_MAX];
    if (!b->modem_service_known || b->init_driver_sent) return NxIpaModemOk;
    if (!b->local_service_added) return NxIpaModemOk;
    if (b->last_now_ms < b->retry_after_ms) return NxIpaModemOk;
    const size_t n = nx_qmi_init_driver_req(message, sizeof message, ++b->txn, b->ipa.mem_offset, b->ipa.uc_loaded);
    if (!n) {
        b->last_native_error = NX_IPA_EINVAL;
        return bridge_fail_runtime(b, NxIpaModemErrQmi);
    }
    b->init_driver_attempts++;
    if (bridge_qrtr_send(b, b->modem_node, b->modem_port, message, (uint32_t)n)) {
        b->retry_after_ms = b->last_now_ms + 1000u;
        return NxIpaModemOk;
    }
    b->init_driver_sent = 1;
    b->qmi_deadline_ms = b->last_now_ms + b->config.qmi_timeout_ms;
    bridge_state(b, NxIpaModemStateQmiInitDriverSent);
    return NxIpaModemOk;
}

int nx729j_ipa_modem_setup(struct Nx729jIpaModem *b)
{
    if (!b) return NxIpaModemErrArgument;
    if (b->state != NxIpaModemStateConfigured && b->state != NxIpaModemStateWaitingSetupReady)
        return NxIpaModemErrOrder;
    if (!b->ipa.io.reg_read || !b->ipa.io.gsi_read || !b->window[NxIpaWindowGsi]) {
        return bridge_fail_runtime(b, NxIpaModemErrConfigure);
    }

    if (b->ops.dma_alloc(b->ops.context, b->config.ring_bytes, 0x10000u, &b->ring_phys, &b->ring_virt) ||
        !b->ring_phys || !b->ring_virt || (b->ring_phys & 0xffffu)) {
        b->ring_virt = NULL;
        b->ring_phys = 0;
        return bridge_fail_runtime(b, NxIpaModemErrDma);
    }
    b->ring_bytes = b->config.ring_bytes;
    int rc = nx729j_gsi_init(&b->gsi, b->ipa.io, b->ring_virt, b->ring_phys, b->ring_bytes);
    if (rc) {
        b->last_native_error = rc;
        return bridge_fail_runtime(b, NxIpaModemErrGsiInit);
    }
    rc = nx729j_gsi_setup(&b->gsi);
    if (rc) {
        b->last_native_error = rc;
        return bridge_fail_runtime(b, NxIpaModemErrGsiSetup);
    }
    if (b->ops.cache_clean) b->ops.cache_clean(b->ops.context, b->ring_virt, b->ring_bytes);
    bridge_state(b, NxIpaModemStateGsiReady);

    if (b->ops.dma_alloc(b->ops.context, b->config.cmd_bytes, 0x1000u, &b->cmd_phys, &b->cmd_virt) ||
        !b->cmd_phys || !b->cmd_virt) {
        b->cmd_virt = NULL;
        b->cmd_phys = 0;
        return bridge_fail_runtime(b, NxIpaModemErrDma);
    }
    b->cmd_bytes = b->config.cmd_bytes;
    rc = nx729j_ipa_cmd_init(&b->cmd, &b->ipa, &b->gsi, b->cmd_virt, b->cmd_phys, b->cmd_bytes);
    if (rc) {
        b->last_native_error = rc;
        return bridge_fail_runtime(b, NxIpaModemErrCmdInit);
    }
    rc = nx729j_ipa_setup_commands(&b->cmd);
    if (rc) {
        b->last_native_error = rc;
        return bridge_fail_runtime(b, NxIpaModemErrCmdSetup);
    }
    if (b->ops.cache_clean) {
        b->ops.cache_clean(b->ops.context, b->cmd_virt, b->cmd_bytes);
        b->ops.cache_clean(b->ops.context, b->ring_virt, b->ring_bytes);
    }
    nx_qmi_setup(&b->hs);
    b->init_driver_sent = 0;
    b->setup_ready_seen = 1;
    b->qmi_deadline_ms = 0;
    b->retry_after_ms = 0;
    bridge_state(b, NxIpaModemStateSetup);
    return NxIpaModemOk;
}

static int cell_modem_ready(const Nx729jCellular *cell)
{
    if (!cell) return 0;
    return cell->state == NxCellStateReady || cell->state == NxCellStateQrtrUp || cell->state == NxCellStateBasebandUp;
}

static int cell_ipa_setup_ready(const Nx729jCellular *cell)
{
    if (!cell || !cell->smp2p.in || cell->ipa_in_entry < 0) return 0;
    /* smp2p ipa entry values (mainline ipa_smp2p.c): bit 0 = ipa-clock-query, bit 1 = ipa-setup-ready. */
    return (qcom_smp2p_in_value(&cell->smp2p, cell->ipa_in_entry) & 2u) != 0;
}

int nx729j_ipa_modem_step(struct Nx729jIpaModem *b, uint64_t now_ms)
{
    if (!b) return NxIpaModemErrArgument;
    b->last_now_ms = now_ms;
    if (b->state == NxIpaModemStateFailed || b->state == NxIpaModemStateOff) return b->state;

    bridge_dispatch_irqs(b);

    if (b->state == NxIpaModemStateConfigured || b->state == NxIpaModemStateWaitingSetupReady) {
        if (!cell_modem_ready(b->cell)) return b->state;
        if (!b->setup_deadline_ms) b->setup_deadline_ms = now_ms + b->config.setup_timeout_ms;
        if (cell_ipa_setup_ready(b->cell)) {
            bridge_state(b, NxIpaModemStateWaitingSetupReady);
            const int rc = nx729j_ipa_modem_setup(b);
            if (b->state == NxIpaModemStateFailed) return b->state;
            if (rc) return b->state;
        } else {
            bridge_state(b, NxIpaModemStateWaitingSetupReady);
            if (now_ms >= b->setup_deadline_ms) return bridge_fail_runtime(b, NxIpaModemErrSetupTimeout);
            return b->state;
        }
    }

    if (b->state >= NxIpaModemStateSetup && b->state != NxIpaModemStateFailed) {
        Nx729jCellular *cell = b->cell;
        if (cell && !b->local_service_added && cell->qrtr_initialized && cell->qrtr_link_up) {
            if (!qcom_qrtr_add_service(&cell->qrtr, NX_IPA_SERVICE, NX_QMI_QRTR_INSTANCE(NX_HOST_INSTANCE),
                                       b->local_port, bridge_qrtr_noop, b)) {
                b->local_service_added = 1;
            }
        }
        if (b->init_driver_sent && b->qmi_deadline_ms && now_ms >= b->qmi_deadline_ms &&
            !b->hs.modem_ready) {
            return bridge_fail_runtime(b, NxIpaModemErrQmiTimeout);
        }
        if (!b->init_driver_sent) {
            if (b->state == NxIpaModemStateSetup && b->modem_service_known && b->local_service_added) {
                /* Keep the state readable while waiting for the modem IPA service. */
            }
            if (b->modem_service_known && b->local_service_added) {
                const int rc = bridge_send_init_driver(b);
                if (b->state == NxIpaModemStateFailed) return b->state;
                if (rc) return rc;
            }
        }
        if (now_ms >= b->retry_after_ms) {
            const int rc = bridge_qmi_ready(b);
            if (b->state == NxIpaModemStateFailed) return b->state;
            if (rc) return rc;
        }
    }
    return b->state;
}

void nx729j_ipa_modem_new_server(void *context, uint32_t service, uint32_t instance, uint32_t node, uint32_t port)
{
    struct Nx729jIpaModem *b = context;
    if (!b) return;
    if (service != NX_IPA_SERVICE || instance != NX_QMI_QRTR_INSTANCE(NX_MODEM_INSTANCE)) return;
    b->modem_node = node;
    b->modem_port = port;
    b->modem_service_known = 1;
}

static void bridge_note_ready_state(struct Nx729jIpaModem *b)
{
    if (b->hs.modem_ready && b->state == NxIpaModemStateQmiInitDriverSent) {
        bridge_state(b, NxIpaModemStateQmiModemReady);
    }
}

void nx729j_ipa_modem_qmi(void *context, uint32_t dst_port, uint32_t src_node, uint32_t src_port,
                          const uint8_t *body, uint32_t size)
{
    struct Nx729jIpaModem *b = context;
    if (!b || b->state < NxIpaModemStateSetup || b->state == NxIpaModemStateFailed) return;
    if (dst_port != b->local_port) return;   /* baseband QRTR ports are not IPA traffic */
    b->qmi_messages++;
    struct nx_qmi_msg m;
    if (!body || !nx_qmi_parse(body, size, &m)) {
        b->qmi_bad++;
        return;
    }

    if (m.type == NX_QMI_RESPONSE && m.id == NX_QMI_INIT_DRIVER) {
        struct nx_qmi_init_driver_rsp r;
        if (!nx_qmi_init_driver_rsp_parse(&m, &r)) {
            b->qmi_bad++;
            return;
        }
        b->qmi_responses++;
        if (!r.ok) {
            b->last_native_error = r.error;
            bridge_fail_runtime(b, NxIpaModemErrQmi);
            return;
        }
        if (!b->hs.modem_ready) nx_qmi_on_init_driver_success(&b->hs);
        b->qmi_deadline_ms = 0;
        bridge_note_ready_state(b);
        (void)bridge_qmi_ready(b);
        return;
    }

    if (m.type == NX_QMI_REQUEST &&
        (m.id == NX_QMI_INDICATION_REGISTER || m.id == NX_QMI_DRIVER_INIT_COMPLETE)) {
        uint8_t response[32];
        b->qmi_requests++;
        const size_t n = nx_qmi_success_rsp(response, sizeof response, m.txn, m.id);
        if (!n || bridge_qrtr_send(b, src_node, src_port, response, (uint32_t)n)) {
            if (b->last_now_ms >= b->retry_after_ms) b->retry_after_ms = b->last_now_ms + 1000u;
            return;
        }
        b->peer_node = src_node;
        b->peer_port = src_port;
        b->peer_known = 1;
        if (m.id == NX_QMI_INDICATION_REGISTER) nx_qmi_on_indication_register_answered(&b->hs);
        else nx_qmi_on_driver_init_complete_answered(&b->hs);
        (void)bridge_qmi_ready(b);
    }
}

void nx729j_ipa_modem_teardown(struct Nx729jIpaModem *b)
{
    if (!b) return;
    bridge_release_all(b);
    b->state = NxIpaModemStateOff;
}
