/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * NX729J SM8550 IPA v5.5 / QRTR board bridge.
 *
 * Portable, host-testable C layer between Nx729jCellular (modem PAS + GLINK +
 * QRTR transport) and Nx729jIpaCore (IPA/GSI configuration and command TX).
 * Hardware access is through callbacks; the kernel glue maps the IPA mainline
 * windows (0x3f40000 ipa-reg, 0x3f50000 ipa-shared, 0x3e04000 gsi), installs
 * the IPA/GSI SPI handlers (0x28e, 0x1b0) and supplies DMA/cache operations.
 *
 * Data-path caveat: ipa_fws PAS load/authentication is implemented in
 * Nx729jIpaFirmware.{h,inc} (included by this translation unit) and wired in
 * the board kernel glue before IPA configure.  IPA clocks/interconnect,
 * mask/unmask, AP SMMU stream 0x4a0 mappings and the AP_MODEM/QMAP TX/RX
 * rings are not implemented in this foundation (host-testable QMAP MAPv4
 * framing helpers are in Nx729jIpaProto.h).  Until they are, this bridge only
 * brings up the register configuration, GSI rings, command channel and the
 * IPA QMI INIT_DRIVER/INIT_COMPLETE handshake.
 */
#ifndef NX729J_IPA_MODEM_H
#define NX729J_IPA_MODEM_H

#include <stddef.h>
#include <stdint.h>

#include "Nx729jCellular.h"
#include "Nx729jIpaCore.h"
#include "QcomQrtr.h"

#ifdef __cplusplus
extern "C" {
#endif


enum Nx729jIpaModemWindow {
    NxIpaWindowReg = 0,
    NxIpaWindowShared,
    NxIpaWindowGsi,
    NxIpaWindowCount
};

enum {
    NxIpaModemOk = 0,
    NxIpaModemErrArgument = -200,
    NxIpaModemErrOrder = -201,
    NxIpaModemErrMap = -202,
    NxIpaModemErrIrq = -203,
    NxIpaModemErrDma = -204,
    NxIpaModemErrConfigure = -205,
    NxIpaModemErrGsiInit = -206,
    NxIpaModemErrGsiSetup = -207,
    NxIpaModemErrCmdInit = -208,
    NxIpaModemErrCmdSetup = -209,
    NxIpaModemErrSetupTimeout = -210,
    NxIpaModemErrQmiTimeout = -211,
    NxIpaModemErrQmi = -212,
    NxIpaModemErrSend = -213
};

enum Nx729jIpaModemState {
    NxIpaModemStateOff = 0,
    NxIpaModemStateMapped,
    NxIpaModemStateConfigured,
    NxIpaModemStateWaitingSetupReady,
    NxIpaModemStateGsiReady,
    NxIpaModemStateSetup,
    NxIpaModemStateQmiWaitService,
    NxIpaModemStateQmiInitDriverSent,
    NxIpaModemStateQmiModemReady,
    NxIpaModemStateStarted,
    NxIpaModemStateFailed = -1
};

#define NX729J_IPA_MODEM_LOCAL_PORT 0x4000u
#define NX729J_IPA_MODEM_SETUP_TIMEOUT_MS 30000u
#define NX729J_IPA_MODEM_RING_BYTES 0x10000u
#define NX729J_IPA_MODEM_CMD_BYTES 0x4000u
#define NX729J_IPA_MODEM_ZERO_BYTES NX_IPA_MEM_MAX

typedef struct {
    uint32_t local_port;
    uint32_t setup_timeout_ms;
    uint32_t qmi_timeout_ms;
    uint32_t ring_bytes;
    uint32_t cmd_bytes;
    uint32_t zero_bytes;
    void (*on_modem_started)(void *context);
    void *callback_context;
} Nx729jIpaModemConfig;

typedef struct {
    void *context;
    int (*map_window)(void *ctx, unsigned window, uint64_t base, uint64_t size, volatile uint8_t **mapped);
    void (*unmap_window)(void *ctx, unsigned window);
    uint32_t (*read32)(void *ctx, unsigned window, const volatile uint8_t *base, uint64_t offset);
    void (*write32)(void *ctx, unsigned window, volatile uint8_t *base, uint64_t offset, uint32_t value);
    int (*dma_alloc)(void *ctx, uint32_t size, uint32_t alignment, uint64_t *physical, uint8_t **virtual_address);
    void (*dma_free)(void *ctx, uint64_t physical, uint8_t *virtual_address, uint32_t size);
    void (*cache_clean)(void *ctx, void *address, uint32_t size);
    void (*delay_us)(void *ctx, uint32_t microseconds);
    int (*attach_irq)(void *ctx, uint32_t spi, void (*handler)(void *), void *argument);
    void (*wake)(void *ctx);
    void (*trace)(void *ctx, int state, int error);
} Nx729jIpaModemOps;

struct Nx729jIpaModem {
    Nx729jIpaModemConfig config;
    Nx729jIpaModemOps ops;
    Nx729jCellular *cell;
    struct Nx729jIpa ipa;
    struct Nx729jGsi gsi;
    struct Nx729jIpaCmd cmd;
    volatile uint8_t *window[NxIpaWindowCount];
    int state;
    int last_error;
    int last_native_error;
    int failed_state;
    uint64_t ring_phys, cmd_phys, zero_phys;
    uint8_t *ring_virt, *cmd_virt, *zero_virt;
    uint32_t ring_bytes, cmd_bytes, zero_bytes;
    struct nx_qmi_handshake hs;
    uint16_t txn;
    uint32_t local_port;
    int local_service_added;
    int modem_service_known;
    uint32_t modem_node, modem_port;
    int peer_known;
    uint32_t peer_node, peer_port;
    uint64_t last_now_ms;
    uint64_t setup_deadline_ms;
    uint64_t qmi_deadline_ms;
    uint64_t retry_after_ms;
    int setup_ready_seen;
    int init_driver_sent;
    uint32_t init_driver_attempts;
    uint32_t init_complete_sent;
    volatile uint32_t irq_pending;
    uint32_t ipa_irqs, gsi_irqs;
    uint32_t qmi_messages, qmi_bad, qmi_responses, qmi_requests;
    uint32_t qmi_send_failures;
    uint32_t start_calls, start_failures;
    int trace_armed;
    int trace_state, trace_error;
};

void nx729j_ipa_modem_config_defaults(Nx729jIpaModemConfig *config);
int nx729j_ipa_modem_init(struct Nx729jIpaModem *bridge, const Nx729jIpaModemConfig *config,
                          const Nx729jIpaModemOps *ops, Nx729jCellular *cell);
/* Maps the three IPA windows, installs SPIs and runs nx729j_ipa_configure(). */
int nx729j_ipa_modem_configure(struct Nx729jIpaModem *bridge);
/* Runs GSI init/setup, command channel init/setup and resets the QMI handshake. */
int nx729j_ipa_modem_setup(struct Nx729jIpaModem *bridge);
/* Advances setup-ready detection, QMI timeout handling and interrupt dispatch. */
int nx729j_ipa_modem_step(struct Nx729jIpaModem *bridge, uint64_t now_ms);
void nx729j_ipa_modem_new_server(void *context, uint32_t service, uint32_t instance, uint32_t node, uint32_t port);
void nx729j_ipa_modem_qmi(void *context, uint32_t dst_port, uint32_t src_node, uint32_t src_port,
                          const uint8_t *body, uint32_t size);
void nx729j_ipa_modem_interrupt(struct Nx729jIpaModem *bridge, uint32_t spi);
void nx729j_ipa_modem_teardown(struct Nx729jIpaModem *bridge);
const char *nx729j_ipa_modem_state_name(int state);
const char *nx729j_ipa_modem_error_name(int error);

#ifdef __cplusplus
}
#endif
#endif
