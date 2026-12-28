/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* NX729J SM8550 modem boot and QRTR transport foundation.  See Nx729jCellular.h.
 *
 * Hardware access is entirely behind Nx729jCellularOps callbacks; the small helpers below that touch mapped registers are marked
 * UNQUALIFIED because they have only been exercised by the host model, never on an NX729J modem boot. */
#include "Nx729jCellular.h"
#include "Nx729jIpaV55.h"
#include "QcomScm.h"

#include <string.h>

#if defined(__has_include)
# if __has_include("QcomBaseband.h")
#  include "QcomBaseband.h"
#  define NX_CELL_HAVE_BASEBAND_HEADER 1
# endif
# if __has_include("coachz_bb_qmux.h")
#  include "coachz_bb_qmux.h"
#  define NX_CELL_HAVE_QMUX_HEADER 1
# endif
#endif
#ifndef NX_CELL_HAVE_BASEBAND_HEADER
/* Exact prototypes from UniXNU-core-sheng-baseline/drivers/QcomBaseband/baseband/QcomBaseband.h. */
void coachz_baseband_configure(void (*send)(uint32_t, uint32_t, uint32_t, const void *, uint32_t), void (*del_client)(uint32_t));
void coachz_baseband_new_server(uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port);
void coachz_baseband_del_server(uint32_t service, uint32_t node, uint32_t port);
int coachz_baseband_qrtr(uint32_t dst_port, uint32_t src_node, uint32_t src_port, const void *body, uint32_t size);
void coachz_baseband_poll(void);
#endif
#ifndef NX_CELL_HAVE_QMUX_HEADER
#define CBQ_PORT_BASE 0x4100u
#define CBQ_MAX_CLIENTS 64u
#endif

#define NX_CELL_PORT_BASE CBQ_PORT_BASE
#define NX_CELL_PORT_COUNT CBQ_MAX_CLIENTS

enum {
    PhIdle = 0,
    PhMap,
    PhFirmware,
    PhSmp2p,
    PhGlinkInit,
    PhDoorbells,
    PhQmpOpen,
    PhQmpSendWait,
    PhRailsFind,
    PhRailsWait,
    PhDtbAuth,
    PhDtbLoad,
    PhDtbStart,
    PhMpssAuth,
    PhMpssLoad,
    PhMpssStart,
    PhWaitReady,
    PhBoardReady,
    PhGlinkWait,
    PhOperational,
    PhFailed,
};

typedef struct {
    unsigned window;
    uint64_t base, size;
    int cache;
} WindowSpec;

static const WindowSpec kWindows[NxCellWindowCount] = {
    {NxCellWindowSmem, NX729J_CELLULAR_SMEM_BASE, NX729J_CELLULAR_SMEM_SIZE, NX_CELL_MAP_DEVICE},
    {NxCellWindowMutex, NX729J_CELLULAR_MUTEX_BASE, NX729J_CELLULAR_MUTEX_SIZE, NX_CELL_MAP_DEVICE},
    {NxCellWindowIpcc, NX729J_CELLULAR_IPCC_BASE, NX729J_CELLULAR_IPCC_SIZE, NX_CELL_MAP_DEVICE},
    {NxCellWindowAoss, NX729J_CELLULAR_AOSS_BASE, NX729J_CELLULAR_AOSS_SIZE, NX_CELL_MAP_DEVICE},
    {NxCellWindowRsc, NX729J_CELLULAR_RSC_BASE, NX729J_CELLULAR_RSC_SIZE, NX_CELL_MAP_DEVICE},
    {NxCellWindowCmdDb, NX729J_CELLULAR_CMD_DB_BASE, NX729J_CELLULAR_CMD_DB_SIZE, NX_CELL_MAP_DEVICE},
    {NxCellWindowPas, NX729J_CELLULAR_PAS_BASE, NX729J_CELLULAR_PAS_SIZE, NX_CELL_MAP_DEVICE},
    {NxCellWindowMpss, NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE, NX_CELL_MAP_COPYBACK},
    {NxCellWindowDtb, NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, NX_CELL_MAP_COPYBACK},
};

static Nx729jCellular *gBasebandCell;

static void cell_state(Nx729jCellular *cell, int state)
{
    if (cell->state == state) return;
    cell->state = state;
    cell->transitions++;
    if (cell->ops.trace) cell->ops.trace(cell->ops.context, state, 0);
}

static int cell_fail(Nx729jCellular *cell, int error)
{
    cell->last_error = error;
    cell->failed_state = cell->state;
    cell->phase = PhFailed;
    cell->state = NxCellStateFailed;
    if (cell->ops.trace) cell->ops.trace(cell->ops.context, NxCellStateFailed, error);
    return NxCellStateFailed;
}

static uint32_t cell_read32(const Nx729jCellular *cell, unsigned window, uint64_t offset)
{
    return cell->ops.read32(cell->ops.context, window, cell->window[window], offset);
}

static void cell_write32(const Nx729jCellular *cell, unsigned window, uint64_t offset, uint32_t value)
{
    cell->ops.write32(cell->ops.context, window, cell->window[window], offset, value);
}

/* ---- small hardware helpers; unqualified on NX729J until a real modem boot ---- */

/* UNQUALIFIED: rings one IPCC doorbell through QCOM_IPCC_SEND. */
static void cell_ipcc_send(Nx729jCellular *cell, uint32_t client, uint32_t signal)
{
    cell_write32(cell, NxCellWindowIpcc, QCOM_IPCC_SEND, qcom_ipcc_id(client, signal));
    cell->ipcc_kicks++;
}

/* UNQUALIFIED: enables receipt of one IPCC client/signal pair through QCOM_IPCC_RECV_ENABLE. */
static void cell_ipcc_enable(Nx729jCellular *cell, uint32_t client, uint32_t signal)
{
    cell_write32(cell, NxCellWindowIpcc, QCOM_IPCC_RECV_ENABLE, qcom_ipcc_id(client, signal));
    cell->ipcc_enables++;
}

/* UNQUALIFIED: TCSR hardware mutex 3 taken around SMEM allocations, as AdspProbe does. */
static int cell_smem_lock(Nx729jCellular *cell)
{
    const uint64_t offset = (uint64_t)NX729J_CELLULAR_MUTEX_INDEX * NX729J_CELLULAR_MUTEX_STRIDE;
    for (unsigned i = 0; i < 1000; ++i) {
        cell_write32(cell, NxCellWindowMutex, offset, 1);
        if (cell_read32(cell, NxCellWindowMutex, offset) == 1) return 0;
        if (cell->ops.delay_us) cell->ops.delay_us(cell->ops.context, 10);
    }
    return NxCellErrSmemAlloc;
}

static void cell_smem_unlock(Nx729jCellular *cell)
{
    cell_write32(cell, NxCellWindowMutex, (uint64_t)NX729J_CELLULAR_MUTEX_INDEX * NX729J_CELLULAR_MUTEX_STRIDE, 0);
}

static int cell_smem_alloc(Nx729jCellular *cell, uint32_t item, uint32_t bytes)
{
    int rc = cell_smem_lock(cell);
    if (rc) return rc;
    rc = qcom_smem_alloc(&cell->smem, &cell->part, (uint16_t)item, bytes);
    cell_smem_unlock(cell);
    return rc == QcomSmemExists ? NxCellOk : rc;
}

static volatile uint8_t *cell_smem_item(Nx729jCellular *cell, uint32_t item, uint32_t *size)
{
    uint32_t offset = 0, bytes = 0;
    if (qcom_smem_find(&cell->smem, &cell->part, (uint16_t)item, &offset, &bytes)) return NULL;
    if (size) *size = bytes;
    return cell->window[NxCellWindowSmem] + offset;
}

/* UNQUALIFIED: reads a 32-bit register in the mapped PAS window. */
uint32_t nx729j_cellular_pas_read(const Nx729jCellular *cell, uint32_t offset)
{
    return cell_read32(cell, NxCellWindowPas, offset);
}

/* UNQUALIFIED: writes a 32-bit register in the mapped PAS window. */
void nx729j_cellular_pas_write(const Nx729jCellular *cell, uint32_t offset, uint32_t value)
{
    cell_write32(cell, NxCellWindowPas, offset, value);
}

static void cell_qmp_kick(void *context)
{
    Nx729jCellular *cell = context;
    cell_ipcc_send(cell, NX729J_CELLULAR_IPCC_CLIENT_AOP, NX729J_CELLULAR_IPCC_SIGNAL_GLINK_QMP);
}

static void cell_smp2p_kick(Nx729jCellular *cell)
{
    cell_ipcc_send(cell, NX729J_CELLULAR_IPCC_CLIENT_MPSS, NX729J_CELLULAR_IPCC_SIGNAL_SMP2P);
}

static void cell_glink_kick(void *context)
{
    Nx729jCellular *cell = context;
    cell_ipcc_send(cell, NX729J_CELLULAR_IPCC_CLIENT_MPSS, NX729J_CELLULAR_IPCC_SIGNAL_GLINK_QMP);
}

static void cell_irq_ipcc(void *argument)
{
    Nx729jCellular *cell = argument;
    if (!cell) return;
    for (unsigned n = 0; n < 32; ++n) {
        const uint32_t id = cell_read32(cell, NxCellWindowIpcc, QCOM_IPCC_RECV_ID);
        if (id == QCOM_IPCC_NONE) break;
        cell_write32(cell, NxCellWindowIpcc, QCOM_IPCC_RECV_CLEAR, id);
        nx729j_cellular_doorbell(cell, id >> 16, id & 0xffffu);
    }
}

static void cell_irq_wdog(void *argument)
{
    Nx729jCellular *cell = argument;
    if (cell) cell->wdog_irqs++;
}

static void cell_irq_rsc(void *argument)
{
    Nx729jCellular *cell = argument;
    if (!cell || !cell->rsc_layout.irq_status) return;
    const uint64_t at = (uint64_t)NX729J_CELLULAR_RSC_TCS + cell->rsc_layout.irq_status;
    const uint32_t bit = 1u << cell->config.rsc_tcs;
    const uint32_t status = cell_read32(cell, NxCellWindowRsc, at) & bit;
    if (!status) return;
    cell_write32(cell, NxCellWindowRsc, (uint64_t)NX729J_CELLULAR_RSC_TCS + cell->rsc_layout.irq_clear, status);
    cell->rsc_done |= status;
}

void nx729j_cellular_doorbell(Nx729jCellular *cell, uint32_t client, uint32_t signal)
{
    if (!cell) return;
    if (client == NX729J_CELLULAR_IPCC_CLIENT_MPSS && signal == NX729J_CELLULAR_IPCC_SIGNAL_SMP2P) cell->doorbell_smp2p++;
    else if (client == NX729J_CELLULAR_IPCC_CLIENT_MPSS && signal == NX729J_CELLULAR_IPCC_SIGNAL_GLINK_QMP) cell->doorbell_glink++;
    else if (client == NX729J_CELLULAR_IPCC_CLIENT_AOP && signal == NX729J_CELLULAR_IPCC_SIGNAL_GLINK_QMP) cell->doorbell_aop++;
}

/* ---- config, layout and IPA facts ---- */

void nx729j_cellular_config_default(Nx729jCellularConfig *config)
{
    if (!config) return;
    memset(config, 0, sizeof *config);
    config->mpss_pas_id = NX729J_CELLULAR_PAS_UNSET;
    config->dtb_pas_id = NX729J_CELLULAR_PAS_UNSET;
    config->cx_level = 0x180u;                        /* cx-uV-uA first cell of remoteproc-mss */
    config->mss_level = 0x140u;                       /* mx-uV-uA first cell of remoteproc-mss */
    config->rsc_tcs = NX729J_CELLULAR_RSC_TCS_MODEM;
    config->qrtr_local_node = NX729J_CELLULAR_QRTR_LOCAL_NODE;
    config->qmp_timeout_ms = 1000u;
    config->rails_timeout_ms = 100u;
    config->ready_timeout_ms = 5000u;
}

static int overlaps(uint64_t a, uint64_t as, uint64_t b, uint64_t bs)
{
    return a < b + bs && b < a + as;
}

int nx729j_cellular_layout_validate(void)
{
    static const struct {
        uint64_t base, size;
    } regions[] = {
        {NX729J_CELLULAR_SMEM_BASE, NX729J_CELLULAR_SMEM_SIZE},
        {NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE},
        {NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE},
        {NX729J_CELLULAR_IPA_FW_BASE, NX729J_CELLULAR_IPA_FW_SIZE},
        {NX729J_CELLULAR_IPA_GSI_REGION_BASE, NX729J_CELLULAR_IPA_GSI_REGION_SIZE},
        {NX729J_CELLULAR_PAS_BASE, NX729J_CELLULAR_PAS_SIZE},
        {NX729J_CELLULAR_MUTEX_BASE, NX729J_CELLULAR_MUTEX_SIZE},
        {NX729J_CELLULAR_IPCC_BASE, NX729J_CELLULAR_IPCC_SIZE},
        {NX729J_CELLULAR_AOSS_BASE, NX729J_CELLULAR_AOSS_SIZE},
        {NX729J_CELLULAR_RSC_BASE, NX729J_CELLULAR_RSC_SIZE},
        {NX729J_CELLULAR_CMD_DB_BASE, NX729J_CELLULAR_CMD_DB_SIZE},
    };
    const size_t count = sizeof regions / sizeof regions[0];
    for (size_t i = 0; i < count; ++i) {
        if (!regions[i].base || !regions[i].size || regions[i].base + regions[i].size < regions[i].base) return -1;
        for (size_t j = i + 1; j < count; ++j)
            if (overlaps(regions[i].base, regions[i].size, regions[j].base, regions[j].size)) return -1;
    }
    /* The GSI control block lies inside the IPA register block, as the two DTS reg entries declare. */
    if (!overlaps(NX729J_CELLULAR_IPA_BASE, NX729J_CELLULAR_IPA_SIZE, NX729J_CELLULAR_IPA_GSI_BASE,
                  NX729J_CELLULAR_IPA_GSI_SIZE))
        return -1;
    if (NX729J_CELLULAR_RSC_TCS + NX729J_CELLULAR_RSC_TCS_MODEM * 672u + 0x400u > NX729J_CELLULAR_RSC_SIZE) return -1;
    if (NX729J_CELLULAR_SMEM_SIZE < 0x2000u) return -1;
    return 0;
}

void nx729j_cellular_ipa_facts(Nx729jCellularIpaFacts *facts)
{
    if (!facts) return;
    memset(facts, 0, sizeof *facts);
    /* Reference the generated tables so a change in Nx729jIpaV55.h is linked into this module. */
    (void)sizeof cipa_qsb;
    (void)sizeof cipa_endpoints;
    (void)sizeof cipa_resource_src;
    (void)sizeof cipa_resource_dst;
    facts->version = CIPA_VERSION;
    facts->mem_count = CIPA_MEM_COUNT;
    facts->smem_size = CIPA_SMEM_SIZE;
    facts->core_clock_hz = CIPA_CORE_CLOCK_RATE;
    facts->imem_addr = CIPA_IMEM_ADDR;
    facts->imem_size = CIPA_IMEM_SIZE;
    facts->ep_ap_modem_tx = CIPA_EP_AP_MODEM_TX;
    facts->ep_ap_modem_rx = CIPA_EP_AP_MODEM_RX;
}

/* ---- firmware validation ---- */

int nx729j_cellular_firmware_validate(const Nx729jCellularFirmware *firmware, uint64_t region_base, uint64_t region_size,
                                      QcomMdtImage *image, uint64_t *span_out, uint32_t *segments_out)
{
    if (!firmware || !firmware->read || !firmware->size || !image || !region_base || !region_size) return NxCellErrArgument;
    int rc = qcom_mdt_parse(image, firmware->size, firmware->read, firmware->context);
    if (rc) return rc;
    const uint64_t span = qcom_mdt_span(image);
    if (image->relocatable && (!span || span > region_size)) return NxCellErrFirmwareLayout;
    uint32_t segments = 0;
    for (unsigned i = 0; i < image->count; ++i) {
        if (!image->segment[i].load) continue;
        uint64_t at = 0;
        if (qcom_mdt_place(image, i, region_base, region_size, &at)) return NxCellErrFirmwareLayout;
        ++segments;
    }
    if (!segments) return NxCellErrFirmwareLayout;
    if (span_out) *span_out = span;
    if (segments_out) *segments_out = segments;
    return NxCellOk;
}

/* ---- SCM / PAS helpers (the board supplies the actual SMC transport) ---- */

static int cell_scm(Nx729jCellular *cell, uint32_t command, uint32_t argument_info, uint64_t a, uint64_t b, uint64_t c)
{
    uint64_t x0 = ~0ull, x1 = ~0ull;
    cell->scm_calls++;
    int rc = cell->ops.scm(cell->ops.context, QCOM_SCM_SVC_PIL, command, argument_info, a, b, c, &x0, &x1);
    cell->scm_last_x0 = x0;
    cell->scm_last_x1 = x1;
    if (rc || x0 || x1) return -1;
    return 0;
}

static int cell_scm_init_image(Nx729jCellular *cell, uint32_t pas, uint64_t phys)
{
    cell->scm_init_image_calls++;
    return cell_scm(cell, QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), pas, phys, 0);
}

static int cell_scm_mem_setup(Nx729jCellular *cell, uint32_t pas, uint64_t base, uint64_t span)
{
    cell->scm_mem_setup_calls++;
    return cell_scm(cell, QCOM_SCM_PAS_MEM_SETUP, qcom_scm_args(3, 0, 0, 0), pas, base, span);
}

static int cell_scm_auth_and_reset(Nx729jCellular *cell, uint32_t pas)
{
    cell->scm_auth_reset_calls++;
    return cell_scm(cell, QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), pas, 0, 0);
}

static int cell_scm_shutdown(Nx729jCellular *cell, uint32_t pas)
{
    cell->scm_shutdown_calls++;
    return cell_scm(cell, QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), pas, 0, 0);
}

static void cell_release_meta(Nx729jCellular *cell, unsigned region)
{
    if (cell->meta_va[region] && cell->meta_phys[region]) {
        cell->ops.dma_free(cell->ops.context, cell->meta_phys[region], cell->meta_va[region], cell->meta_size[region]);
    }
    cell->meta_phys[region] = 0;
    cell->meta_va[region] = NULL;
    cell->meta_size[region] = 0;
}

static int cell_authenticate(Nx729jCellular *cell, unsigned region)
{
    const Nx729jCellularFirmware *fw = region == NxCellRegionDtb ? &cell->dtb_fw : &cell->mpss_fw;
    const QcomMdtImage *image = region == NxCellRegionDtb ? &cell->dtb_image : &cell->mpss_image;
    const uint32_t pas = region == NxCellRegionDtb ? cell->config.dtb_pas_id : cell->config.mpss_pas_id;
    const uint64_t base = region == NxCellRegionDtb ? NX729J_CELLULAR_MPSS_DTB_BASE : NX729J_CELLULAR_MPSS_BASE;
    const uint64_t span = region == NxCellRegionDtb ? cell->dtb_span : cell->mpss_span;

    const uint64_t bytes = qcom_mdt_metadata_size(image);
    if (!bytes || bytes > UINT32_MAX) return NxCellErrMdtMetadata;
    const uint32_t size = (uint32_t)bytes;
    uint64_t phys = 0;
    uint8_t *va = NULL;
    if (cell->ops.dma_alloc(cell->ops.context, size, &phys, &va) || !phys || !va) return NxCellErrDma;
    cell->meta_phys[region] = phys;
    cell->meta_va[region] = va;
    cell->meta_size[region] = size;
    if (qcom_mdt_metadata(image, fw->read, fw->context, va, bytes)) {
        cell_release_meta(cell, region);
        return NxCellErrMdtMetadata;
    }
    if (cell->ops.cache_clean) cell->ops.cache_clean(cell->ops.context, va, size);
    if (cell_scm_init_image(cell, pas, phys)) {
        cell_release_meta(cell, region);
        return NxCellErrScmInit;
    }
    if (image->relocatable && cell_scm_mem_setup(cell, pas, base, span)) {
        cell_release_meta(cell, region);
        return NxCellErrScmMemSetup;
    }
    return NxCellOk;
}

static int cell_load_segments(Nx729jCellular *cell, unsigned region)
{
    const Nx729jCellularFirmware *fw = region == NxCellRegionDtb ? &cell->dtb_fw : &cell->mpss_fw;
    const QcomMdtImage *image = region == NxCellRegionDtb ? &cell->dtb_image : &cell->mpss_image;
    const uint64_t base = region == NxCellRegionDtb ? NX729J_CELLULAR_MPSS_DTB_BASE : NX729J_CELLULAR_MPSS_BASE;
    const uint64_t size = region == NxCellRegionDtb ? NX729J_CELLULAR_MPSS_DTB_SIZE : NX729J_CELLULAR_MPSS_SIZE;
    uint8_t buffer[4096];
    uint64_t total = 0;
    for (unsigned i = 0; i < image->count; ++i) {
        const QcomMdtSegment *segment = &image->segment[i];
        if (!segment->load) continue;
        uint64_t at = 0;
        if (qcom_mdt_place(image, i, base, size, &at)) return NxCellErrLoad;
        for (uint64_t done = 0; done < segment->file_size;) {
            const uint64_t left = segment->file_size - done;
            const uint32_t n = (uint32_t)(left > sizeof buffer ? sizeof buffer : left);
            if (fw->read(fw->context, segment->file_offset + done, buffer, n)) return NxCellErrLoad;
            if (cell->ops.memory_write(cell->ops.context, region, at + done, buffer, n)) return NxCellErrLoad;
            done += n;
        }
        for (uint64_t done = segment->file_size; done < segment->memory_size;) {
            const uint64_t left = segment->memory_size - done;
            const uint32_t n = (uint32_t)(left > UINT32_MAX ? UINT32_MAX : left);
            if (cell->ops.memory_zero(cell->ops.context, region, at + done, n)) return NxCellErrLoad;
            done += n;
        }
        if (cell->ops.memory_clean) {
            for (uint64_t done = 0; done < segment->memory_size;) {
                const uint64_t left = segment->memory_size - done;
                const uint32_t n = (uint32_t)(left > UINT32_MAX ? UINT32_MAX : left);
                cell->ops.memory_clean(cell->ops.context, region, at + done, n);
                done += n;
            }
        }
        total += segment->memory_size;
    }
    if (region == NxCellRegionDtb) cell->dtb_written = total;
    else cell->mpss_written = total;
    return NxCellOk;
}

/* ---- SMEM / SMP2P / GLINK / QRTR / baseband hooks ---- */

static int cell_smp2p_attach(Nx729jCellular *cell)
{
    if (cell->smp2p.in) return NxCellOk;
    uint32_t size = 0;
    volatile uint8_t *item = cell_smem_item(cell, NX729J_CELLULAR_SMP2P_IN_ITEM, &size);
    if (!item) return NxCellOk;  /* the modem may not have published it yet */
    if (size < QCOM_SMP2P_ITEM_BYTES) return NxCellErrSmp2p;
    cell->smp2p.in = (volatile uint32_t *)item;
    cell->smp2p_in_ready = 1;
    if (qcom_smp2p_check_in(cell->smp2p.in, NX729J_CELLULAR_LOCAL_PID, NX729J_CELLULAR_REMOTE_PID)) return NxCellErrSmp2p;
    cell->slave_entry = qcom_smp2p_find_in(&cell->smp2p, "slave-kernel");
    cell->ipa_in_entry = qcom_smp2p_find_in(&cell->smp2p, "ipa");
    cell->smp2p_in_checked = 1;
    /* Tell the modem the AP has attached to its inbound item, as upstream/Hakios does before
     * servicing the handshake. */
    cell_smp2p_kick(cell);
    return NxCellOk;
}

static int cell_smp2p_service(Nx729jCellular *cell)
{
    int rc = cell_smp2p_attach(cell);
    if (rc) return rc;
    cell->slave_value = 0;
    cell->slave_changed = 0;
    cell->ipa_value = 0;
    cell->ipa_changed = 0;
    if (!cell->smp2p.in) return NxCellOk;
    uint32_t value = 0, changed = 0;
    int ring = qcom_smp2p_service(&cell->smp2p, "slave-kernel", &value, &changed);
    cell->slave_value = value;
    cell->slave_changed = changed;
    /* The modem's "ipa" entry: bit 0 is ipa-clock-query (answer with our outbound "ipa" entry valid|enabled = 3,
     * as mainline ipa_smp2p_notify does) and bit 1 is ipa-setup-ready (read by Nx729jIpaModem.c). */
    if (cell->ipa_in_entry >= 0) {
        uint32_t ivalue = 0, ichanged = 0;
        if (qcom_smp2p_service(&cell->smp2p, "ipa", &ivalue, &ichanged)) ring = 1;
        cell->ipa_value = ivalue;
        cell->ipa_changed = ichanged;
        if ((ivalue & 1u) && !cell->ipa_clock_answered) {
            if (cell->ipa_entry >= 0 && qcom_smp2p_update(&cell->smp2p, cell->ipa_entry, 0xffffffffu, 3u)) ring = 1;
            cell->ipa_clock_answered = 1;
        } else if (!(ivalue & 1u)) {
            cell->ipa_clock_answered = 0;
        }
    }
    if (ring) cell_smp2p_kick(cell);
    return NxCellOk;
}

static int cell_setup_smp2p(Nx729jCellular *cell)
{
    cell->smem.base = cell->window[NxCellWindowSmem];
    cell->smem.size = NX729J_CELLULAR_SMEM_SIZE;
    int rc = qcom_smem_partition(&cell->smem, QCOM_SMEM_HOST_APPS, NX729J_CELLULAR_REMOTE_PID, &cell->part);
    if (rc) return NxCellErrSmemTable;
    rc = cell_smem_alloc(cell, NX729J_CELLULAR_SMP2P_OUT_ITEM, QCOM_SMP2P_ITEM_BYTES);
    if (rc) return NxCellErrSmemAlloc;
    uint32_t size = 0;
    volatile uint8_t *out = cell_smem_item(cell, NX729J_CELLULAR_SMP2P_OUT_ITEM, &size);
    if (!out || size < QCOM_SMP2P_ITEM_BYTES) return NxCellErrSmp2p;
    qcom_smp2p_init_out(&cell->smp2p, (volatile uint32_t *)out, NX729J_CELLULAR_LOCAL_PID, NX729J_CELLULAR_REMOTE_PID);
    cell->stop_entry = qcom_smp2p_add_entry(&cell->smp2p, "master-kernel");
    cell->ipa_entry = qcom_smp2p_add_entry(&cell->smp2p, "ipa");
    if (cell->stop_entry < 0 || cell->ipa_entry < 0) return NxCellErrSmp2p;
    rc = cell_smp2p_attach(cell);
    if (rc) return rc;
    return NxCellOk;
}

static void cell_glink_state(void *context, QcomGlinkChannel *channel, int up);
static void cell_glink_receive(void *context, QcomGlinkChannel *channel, const uint8_t *data, uint32_t length);

static int cell_glink_setup(Nx729jCellular *cell)
{
    int rc = cell_smem_alloc(cell, NX729J_CELLULAR_GLINK_DESC_ITEM, NX729J_CELLULAR_GLINK_DESC_SIZE);
    if (rc) return NxCellErrGlink;
    rc = cell_smem_alloc(cell, NX729J_CELLULAR_GLINK_TX_ITEM, NX729J_CELLULAR_GLINK_TX_SIZE);
    if (rc) return NxCellErrGlink;
    uint32_t desc_size = 0, tx_size = 0;
    volatile uint8_t *desc = cell_smem_item(cell, NX729J_CELLULAR_GLINK_DESC_ITEM, &desc_size);
    volatile uint8_t *tx = cell_smem_item(cell, NX729J_CELLULAR_GLINK_TX_ITEM, &tx_size);
    if (!desc || desc_size < NX729J_CELLULAR_GLINK_DESC_SIZE || !tx || tx_size < NX729J_CELLULAR_GLINK_TX_SIZE)
        return NxCellErrGlink;
    volatile uint32_t *d = (volatile uint32_t *)desc;
    uint32_t rx_size = 0;
    volatile uint8_t *rx = cell_smem_item(cell, NX729J_CELLULAR_GLINK_RX_ITEM, &rx_size);
    if (!rx) rx_size = 0;
    if (cell->config.board_stage_only) {
        /* Upstream QcomSdx70Baseband owns qcom_glink_init/channel setup in its worker.  The board stage only
         * publishes the AP's GLINK SMEM items and leaves their indices zeroed before MPSS starts.
         * SMEM is mapped uncached/device: XNU's bulk memset uses dc zva and faults on it, so clear bytewise. */
        for (uint32_t i = 0; i < NX729J_CELLULAR_GLINK_DESC_SIZE; ++i) desc[i] = 0;
        for (uint32_t i = 0; i < NX729J_CELLULAR_GLINK_TX_SIZE; ++i) tx[i] = 0;
        if (rx && rx_size)
            for (uint32_t i = 0; i < rx_size; ++i) rx[i] = 0;
#if defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#endif
        cell->glink_initialized = 0;
        return NxCellOk;
    }
    const QcomGlinkFifo txf = {&d[1], &d[0], tx, tx_size};
    const QcomGlinkFifo rxf = {&d[3], &d[2], rx, rx_size};
    qcom_glink_init(&cell->glink, txf, rxf, cell_glink_kick, cell);
    cell->glink_initialized = 1;
    const QcomGlinkClient client = {cell_glink_state, cell_glink_receive};
    cell->ch_qrtr = qcom_glink_channel(&cell->glink, NX729J_CELLULAR_GLINK_CHANNEL_QRTR, NX729J_CELLULAR_QRTR_INTENT_SIZE,
                                      NX729J_CELLULAR_QRTR_INTENT_COUNT, cell->qrtr_rx_storage, &client, cell, 0);
    cell->ch_ds = qcom_glink_channel(&cell->glink, NX729J_CELLULAR_GLINK_CHANNEL_DS, NX729J_CELLULAR_DS_INTENT_SIZE,
                                    NX729J_CELLULAR_DS_INTENT_COUNT, cell->ds_rx_storage, &client, cell, 0);
    if (!cell->ch_qrtr || !cell->ch_ds) return NxCellErrGlink;
    return NxCellOk;
}

static void cell_glink_sync_rx(Nx729jCellular *cell)
{
    if (cell->glink.rx.data) return;
    uint32_t size = 0;
    volatile uint8_t *rx = cell_smem_item(cell, NX729J_CELLULAR_GLINK_RX_ITEM, &size);
    if (rx && size) qcom_glink_set_rx(&cell->glink, rx, size);
}

static int cell_qrtr_send(void *context, const uint8_t *packet, uint32_t length)
{
    Nx729jCellular *cell = context;
    if (!cell->glink_initialized || !cell->ch_qrtr || !cell->ch_qrtr->up) return -1;
    return qcom_glink_send(&cell->glink, cell->ch_qrtr, packet, length) == QcomGlinkOk ? 0 : -1;
}

static void cell_baseband_send(uint32_t local_port, uint32_t node, uint32_t port, const void *message, uint32_t length);
static void cell_baseband_del_client(uint32_t local_port);

static void cell_qrtr_link_up(Nx729jCellular *cell)
{
    if (!cell->qrtr_initialized) {
        qcom_qrtr_init(&cell->qrtr, cell->config.qrtr_local_node, cell_qrtr_send, cell);
        cell->qrtr_initialized = 1;
    } else {
        cell->qrtr.hello_sent = 0;
        cell->qrtr.hello_received = 0;
        cell->qrtr.remote_count = 0;
        cell->qrtr.remote_node = QCOM_QRTR_NODE_BROADCAST;
    }
    cell->qrtr_link_up = 1;
    qcom_qrtr_start(&cell->qrtr);
    if (cell->config.on_qrtr_up && !cell->qrtr_services_added) {
        cell->qrtr_services_added = 1;
        cell->config.on_qrtr_up(cell->config.qrtr_context, cell);
    }
    if (!cell->baseband_configured) {
        gBasebandCell = cell;
        coachz_baseband_configure(cell_baseband_send, cell_baseband_del_client);
        cell->baseband_configure_calls++;
        cell->baseband_configured = 1;
    }
}

static uint32_t qrtr_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

typedef struct {
    uint32_t service, instance, node, port;
} CellQrtrServer;

static void cell_forward_server_changes(Nx729jCellular *cell, const CellQrtrServer *old, uint32_t old_count)
{
    /* Removed announcements. */
    for (uint32_t i = 0; i < old_count; ++i) {
        int found = 0;
        for (uint32_t j = 0; j < cell->qrtr.remote_count; ++j) {
            if (cell->qrtr.remote[j].node == old[i].node && cell->qrtr.remote[j].port == old[i].port &&
                cell->qrtr.remote[j].service == old[i].service) {
                found = 1;
                break;
            }
        }
        if (!found) {
            coachz_baseband_del_server(old[i].service, old[i].node, old[i].port);
            cell->baseband_del_servers++;
        }
    }
    /* New or changed announcements. */
    for (uint32_t j = 0; j < cell->qrtr.remote_count; ++j) {
        const uint32_t service = cell->qrtr.remote[j].service, instance = cell->qrtr.remote[j].instance;
        const uint32_t node = cell->qrtr.remote[j].node, port = cell->qrtr.remote[j].port;
        int same = 0;
        for (uint32_t i = 0; i < old_count; ++i)
            if (old[i].service == service && old[i].instance == instance && old[i].node == node && old[i].port == port) {
                same = 1;
                break;
            }
        if (same) continue;
        coachz_baseband_new_server(service, instance, node, port);
        cell->baseband_new_servers++;
        if (cell->config.modem.new_server) {
            cell->config.modem.new_server(cell->config.modem.context, service, instance, node, port);
            cell->modem_new_servers++;
        }
    }
}

static void cell_qrtr_receive(Nx729jCellular *cell, const uint8_t *packet, uint32_t length)
{
    if (!cell->qrtr_initialized) return;
    CellQrtrServer old[QCOM_QRTR_MAX_REMOTE];
    const uint32_t old_count = cell->qrtr.remote_count > QCOM_QRTR_MAX_REMOTE ? QCOM_QRTR_MAX_REMOTE : cell->qrtr.remote_count;
    for (uint32_t i = 0; i < old_count; ++i) {
        old[i].service = cell->qrtr.remote[i].service;
        old[i].instance = cell->qrtr.remote[i].instance;
        old[i].node = cell->qrtr.remote[i].node;
        old[i].port = cell->qrtr.remote[i].port;
    }
    if (qcom_qrtr_receive(&cell->qrtr, packet, length)) {
        cell->qrtr_bad++;
        return;
    }
    cell_forward_server_changes(cell, old, old_count);
    if (cell->state == NxCellStateQrtrUp && cell->qrtr.hello_received) cell_state(cell, NxCellStateBasebandUp);

    if (length < QCOM_QRTR_HEADER || qrtr_le32(packet) != 1 || qrtr_le32(packet + 4) != QCOM_QRTR_DATA) return;
    const uint32_t src_node = qrtr_le32(packet + 8), src_port = qrtr_le32(packet + 12);
    const uint32_t size = qrtr_le32(packet + 20), dst_port = qrtr_le32(packet + 28);
    if (size > length - QCOM_QRTR_HEADER) return;
    const uint8_t *body = packet + QCOM_QRTR_HEADER;
    /* Baseband data ports must reach QcomBaseband regardless of the optional QRTR data hook (TFTP transfer
     * ACKs). Routing by destination port, not by whether qcom_qrtr_receive counted the packet unrouted. */
    if (dst_port >= NX_CELL_PORT_BASE && dst_port < NX_CELL_PORT_BASE + NX_CELL_PORT_COUNT) {
        cell->qrtr_forwarded++;
        cell->baseband_qrtr_packets++;
        if (coachz_baseband_qrtr(dst_port, src_node, src_port, body, size)) {}
        if (cell->config.modem.qmi) {
            cell->config.modem.qmi(cell->config.modem.context, dst_port, src_node, src_port, body, size);
            cell->modem_qmis++;
        }
    } else if (cell->config.modem.qmi) {
        cell->config.modem.qmi(cell->config.modem.context, dst_port, src_node, src_port, body, size);
        cell->modem_qmis++;
    }
}

static void cell_glink_state(void *context, QcomGlinkChannel *channel, int up)
{
    Nx729jCellular *cell = context;
    if (!channel) return;
    if (!strcmp(channel->name, NX729J_CELLULAR_GLINK_CHANNEL_QRTR)) {
        if (up) {
            cell_qrtr_link_up(cell);
        } else {
            cell->qrtr_link_up = 0;
            if (cell->qrtr_initialized) {
                cell->qrtr.hello_sent = 0;
                cell->qrtr.hello_received = 0;
                cell->qrtr.remote_count = 0;
                cell->qrtr.remote_node = QCOM_QRTR_NODE_BROADCAST;
            }
        }
    }
}

static void cell_glink_receive(void *context, QcomGlinkChannel *channel, const uint8_t *data, uint32_t length)
{
    Nx729jCellular *cell = context;
    if (!channel || !data) return;
    if (!strcmp(channel->name, NX729J_CELLULAR_GLINK_CHANNEL_QRTR)) cell_qrtr_receive(cell, data, length);
    else if (!strcmp(channel->name, NX729J_CELLULAR_GLINK_CHANNEL_DS)) {
        cell->ds_rx_packets++;
        cell->ds_rx_bytes += length;
    }
}

static void cell_baseband_send(uint32_t local_port, uint32_t node, uint32_t port, const void *message, uint32_t length)
{
    Nx729jCellular *cell = gBasebandCell;
    if (!cell) return;
    cell->baseband_sends++;
    if (!message && length) {
        cell->baseband_send_failures++;
        return;
    }
    if (qcom_qrtr_send_data(&cell->qrtr, local_port, node, port, (const uint8_t *)message, length))
        cell->baseband_send_failures++;
}

static void cell_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* af_qrtr.c qrtr_port_remove / Coachz wb_del_client: tell the remote node our client port is gone, payload {cmd=6, node, port, 0, 0}.
 * QcomQrtr has no public control-send API, so the 32-byte QRTR header is built here and sent through the same GLINK IPCRTR path. */
static void cell_baseband_del_client(uint32_t local_port)
{
    Nx729jCellular *cell = gBasebandCell;
    uint8_t packet[QCOM_QRTR_HEADER + 20];
    if (!cell) return;
    cell->baseband_del_clients++;
    if (!cell->qrtr_initialized || !cell->qrtr_link_up) {
        cell->baseband_del_failures++;
        return;
    }
    memset(packet, 0, sizeof packet);
    cell_put32(packet + 0, 1);
    cell_put32(packet + 4, QCOM_QRTR_DEL_CLIENT);
    cell_put32(packet + 8, cell->config.qrtr_local_node);
    cell_put32(packet + 12, QCOM_QRTR_PORT_CTRL);
    cell_put32(packet + 16, 0);
    cell_put32(packet + 20, 20);
    cell_put32(packet + 24, cell->qrtr.remote_node);
    cell_put32(packet + 28, QCOM_QRTR_PORT_CTRL);
    cell_put32(packet + QCOM_QRTR_HEADER + 0, QCOM_QRTR_DEL_CLIENT);
    cell_put32(packet + QCOM_QRTR_HEADER + 4, cell->config.qrtr_local_node);
    cell_put32(packet + QCOM_QRTR_HEADER + 8, local_port);
    if (cell_qrtr_send(cell, packet, sizeof packet)) cell->baseband_del_failures++;
    else cell->baseband_del_sends++;
}

/* ---- RPMh votes (cx.lvl and mss.lvl from cmd-db) ---- */

static int cell_read_cmd_db(Nx729jCellular *cell)
{
    if (!cell->config.cmd_db_buffer || cell->config.cmd_db_buffer_size < NX729J_CELLULAR_CMD_DB_SIZE) return NxCellErrConfig;
    for (uint32_t offset = 0; offset < NX729J_CELLULAR_CMD_DB_SIZE; offset += 4) {
        const uint32_t word = cell_read32(cell, NxCellWindowCmdDb, offset);
        cell->config.cmd_db_buffer[offset] = (uint8_t)word;
        cell->config.cmd_db_buffer[offset + 1] = (uint8_t)(word >> 8);
        cell->config.cmd_db_buffer[offset + 2] = (uint8_t)(word >> 16);
        cell->config.cmd_db_buffer[offset + 3] = (uint8_t)(word >> 24);
    }
    return NxCellOk;
}

static void cell_rsc_write_request(Nx729jCellular *cell, const QcomRpmhWrite *writes, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        cell_write32(cell, NxCellWindowRsc, (uint64_t)NX729J_CELLULAR_RSC_TCS + writes[i].offset, writes[i].value);
}

static int cell_rails_request(Nx729jCellular *cell, uint32_t cx, uint32_t mss)
{
    const uint32_t addresses[2] = {cell->cx_resource.address, cell->mss_resource.address};
    const uint32_t values[2] = {cx, mss};
    QcomRpmhWrite writes[32];
    const unsigned n = qcom_rpmh_active_request(&cell->rsc_layout, cell->config.rsc_tcs, addresses, values, 2, writes,
                                                (unsigned)(sizeof writes / sizeof writes[0]));
    if (!n) return NxCellErrRails;
    cell_rsc_write_request(cell, writes, n);
    return NxCellOk;
}

static void cell_rsc_finish(Nx729jCellular *cell)
{
    QcomRpmhWrite writes[8];
    const unsigned n = qcom_rpmh_finish(&cell->rsc_layout, cell->config.rsc_tcs, writes,
                                        (unsigned)(sizeof writes / sizeof writes[0]));
    cell_rsc_write_request(cell, writes, n);
}

static void cell_vote_off(Nx729jCellular *cell)
{
    if (!cell->cx_resource.address || !cell->mss_resource.address) return;
    if (!cell->rails_requested) return;
    if (!cell_rails_request(cell, 0, 0)) cell_rsc_finish(cell);
    cell->rails_voted = 0;
}

static void cell_power_down(Nx729jCellular *cell)
{
    if (cell->mpss_started) {
        (void)cell_scm_shutdown(cell, cell->config.mpss_pas_id);
        cell->mpss_started = 0;
    }
    if (cell->dtb_started) {
        (void)cell_scm_shutdown(cell, cell->config.dtb_pas_id);
        cell->dtb_started = 0;
    }
    /* Any still-retained PAS metadata is released on the way down (also covers failures before the ready state). */
    cell_release_meta(cell, NxCellRegionDtb);
    cell_release_meta(cell, NxCellRegionMpss);
    if (!cell->handed_over) cell_vote_off(cell);
}

void nx729j_cellular_shutdown(Nx729jCellular *cell)
{
    if (cell) cell_power_down(cell);
}

/* ---- operational transport servicing ---- */

static int cell_operational(Nx729jCellular *cell)
{
    int rc = cell_smp2p_service(cell);
    if (rc) return cell_fail(cell, rc);
    if (cell->smp2p_in_ready && (cell->slave_changed & cell->slave_value & NX729J_CELLULAR_SMP2P_FATAL)) {
        cell_power_down(cell);
        return cell_fail(cell, NxCellErrSmp2pFatal);
    }
    if (cell->smp2p_in_ready && (cell->slave_changed & cell->slave_value & NX729J_CELLULAR_SMP2P_HANDOVER) && !cell->handed_over) {
        cell_vote_off(cell);
        cell->handed_over = 1;
    }
    cell_glink_sync_rx(cell);
    const int polled = qcom_glink_poll(&cell->glink);
    if (polled == QcomGlinkCorrupt) {
        cell_power_down(cell);
        return cell_fail(cell, NxCellErrGlink);
    }
    if (!cell->qrtr_link_up && cell->ch_qrtr && cell->ch_qrtr->up) cell_qrtr_link_up(cell);
    /* qcom_qrtr_start can fail with no remote intent yet; retry HELLO whenever it was not queued, and flush any
     * NEW_SERVER announcements whose earlier sends were refused. */
    if (cell->qrtr_initialized && cell->qrtr_link_up && !cell->qrtr.hello_sent && cell->ch_qrtr && cell->ch_qrtr->up)
        qcom_qrtr_start(&cell->qrtr);
    if (cell->qrtr_initialized && cell->qrtr_link_up) qcom_qrtr_flush(&cell->qrtr);
    if (cell->baseband_configured) {
        coachz_baseband_poll();
        cell->baseband_poll_calls++;
    }
    if (cell->qrtr.hello_received) cell_state(cell, NxCellStateBasebandUp);
    return cell->state;
}

/* ---- step machine ---- */

static int cell_map_windows(Nx729jCellular *cell)
{
    for (unsigned i = 0; i < NxCellWindowCount; ++i) {
        const WindowSpec *spec = &kWindows[i];
        volatile uint8_t *mapped = NULL;
        int rc = cell->ops.map_window(cell->ops.context, spec->window, spec->base, spec->size, spec->cache, &mapped);
        if (rc || !mapped) {
            for (unsigned j = 0; j < i; ++j)
                if (cell->window[j] && cell->ops.unmap_window) cell->ops.unmap_window(cell->ops.context, j);
            memset(cell->window, 0, sizeof cell->window);
            return NxCellErrMap;
        }
        cell->window[spec->window] = mapped;
    }
    return NxCellOk;
}

int nx729j_cellular_init(Nx729jCellular *cell, const Nx729jCellularConfig *config, const Nx729jCellularOps *ops,
                         const Nx729jCellularFirmware *mpss, const Nx729jCellularFirmware *dtb)
{
    if (!cell || !config || !ops || !mpss || !dtb) return NxCellErrArgument;
    if (!ops->map_window || !ops->read32 || !ops->write32 || !ops->memory_write || !ops->memory_zero || !ops->memory_clean ||
        !ops->dma_alloc || !ops->dma_free || !ops->cache_clean || !ops->scm)
        return NxCellErrArgument;
    if (!mpss->read || !mpss->size || !dtb->read || !dtb->size) return NxCellErrArgument;
    if (config->mpss_pas_id == NX729J_CELLULAR_PAS_UNSET || config->dtb_pas_id == NX729J_CELLULAR_PAS_UNSET)
        return NxCellErrConfig;
    if (!config->qrtr_local_node || config->qrtr_local_node == QCOM_QRTR_NODE_BROADCAST) return NxCellErrConfig;
    if (config->rsc_tcs > 2u) return NxCellErrConfig;
    if (!config->qmp_timeout_ms || !config->rails_timeout_ms || !config->ready_timeout_ms) return NxCellErrConfig;
    if (!config->cmd_db_buffer || config->cmd_db_buffer_size < NX729J_CELLULAR_CMD_DB_SIZE) return NxCellErrConfig;
    if (nx729j_cellular_layout_validate()) return NxCellErrConfig;

    memset(cell, 0, sizeof *cell);
    cell->config = *config;
    cell->ops = *ops;
    cell->mpss_fw = *mpss;
    cell->dtb_fw = *dtb;
    cell->phase = PhMap;
    cell->state = NxCellStateIdle;
    cell->last_error = NxCellOk;
    cell->failed_state = NxCellStateIdle;
    return NxCellOk;
}

int nx729j_cellular_step(Nx729jCellular *cell, uint64_t now_ms)
{
    if (!cell) return NxCellStateFailed;
    if (cell->phase == PhFailed) return NxCellStateFailed;
    if (cell->phase == PhOperational) return cell_operational(cell);

    for (unsigned guard = 0; guard < 64; ++guard) {
        switch (cell->phase) {
        case PhMap: {
            const int rc = cell_map_windows(cell);
            if (rc) return cell_fail(cell, rc);
            if (cell->config.on_windows_mapped && cell->config.on_windows_mapped(cell->config.windows_context, cell))
                return cell_fail(cell, NxCellErrConfig);
            cell_state(cell, NxCellStateMapped);
            cell->phase = PhFirmware;
            continue;
        }
        case PhFirmware: {
            int rc = nx729j_cellular_firmware_validate(&cell->mpss_fw, NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE,
                                                       &cell->mpss_image, &cell->mpss_span, &cell->mpss_segments);
            if (rc) return cell_fail(cell, rc);
            rc = nx729j_cellular_firmware_validate(&cell->dtb_fw, NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE,
                                                   &cell->dtb_image, &cell->dtb_span, &cell->dtb_segments);
            if (rc) return cell_fail(cell, rc);
            cell_state(cell, NxCellStateFirmware);
            cell->phase = PhSmp2p;
            continue;
        }
        case PhSmp2p: {
            const int rc = cell_setup_smp2p(cell);
            if (rc) return cell_fail(cell, rc);
            cell_state(cell, NxCellStateSmp2p);
            cell->phase = PhGlinkInit;
            continue;
        }
        case PhGlinkInit: {
            const int rc = cell_glink_setup(cell);
            if (rc) return cell_fail(cell, rc);
            cell_state(cell, NxCellStateGlinkSetup);
            cell->phase = PhDoorbells;
            continue;
        }
        case PhDoorbells: {
            if (cell->ops.attach_irq) {
                const struct {uint32_t irq; void (*handler)(void *);} slots[] = {
                    {NX729J_CELLULAR_IPCC_SPI, cell_irq_ipcc},
                    {NX729J_CELLULAR_MODEM_WDOG_SPI, cell_irq_wdog},
                    {NX729J_CELLULAR_RSC_SPI, cell_irq_rsc},
                };
                for (unsigned i = 0; i < sizeof slots / sizeof slots[0]; ++i) {
                    cell->irq_attach_calls++;
                    if (cell->ops.attach_irq(cell->ops.context, slots[i].irq, 1u, slots[i].handler, cell) ||
                        !slots[i].handler) {
                        if (i == 0) {
                            cell->irq_attach_failures++;
                            return cell_fail(cell, NxCellErrIrq);
                        }
                        cell->irq_attach_failures++;
                    }
                }
            }
            cell_ipcc_enable(cell, NX729J_CELLULAR_IPCC_CLIENT_MPSS, NX729J_CELLULAR_IPCC_SIGNAL_SMP2P);
            cell_ipcc_enable(cell, NX729J_CELLULAR_IPCC_CLIENT_MPSS, NX729J_CELLULAR_IPCC_SIGNAL_GLINK_QMP);
            cell_ipcc_enable(cell, NX729J_CELLULAR_IPCC_CLIENT_AOP, NX729J_CELLULAR_IPCC_SIGNAL_GLINK_QMP);
            cell_smp2p_kick(cell);
            cell_state(cell, NxCellStateDoorbells);
            cell->phase = PhRailsFind;
            if (!cell->qmp_initialized) {
                qcom_qmp_init(&cell->qmp, (volatile uint32_t *)cell->window[NxCellWindowAoss], NX729J_CELLULAR_AOSS_SIZE,
                              cell_qmp_kick, cell);
                cell->qmp_initialized = 1;
            }
            continue;
        }
        case PhQmpOpen: {
            const int s = qcom_qmp_step(&cell->qmp);
            if (s == QcomQmpOpen) {
                if (qcom_qmp_send(&cell->qmp, NX729J_CELLULAR_QMP_LOAD_ON) != QcomQmpSending) {
                    cell_power_down(cell);
                    return cell_fail(cell, NxCellErrQmp);
                }
                cell->qmp_deadline_ms = now_ms + cell->config.qmp_timeout_ms;
                cell->phase = PhQmpSendWait;
                continue;
            }
            if (s < 0) {
                cell_power_down(cell);
                return cell_fail(cell, NxCellErrQmp);
            }
            if (now_ms >= cell->qmp_deadline_ms) {
                cell_power_down(cell);
                return cell_fail(cell, NxCellErrQmpTimeout);
            }
            cell_state(cell, NxCellStateLoadState);
            return cell->state;
        }
        case PhQmpSendWait: {
            const int s = qcom_qmp_step(&cell->qmp);
            if (s == QcomQmpOpen) {
                cell->qmp_loaded = 1;
                cell_state(cell, NxCellStateLoadState);
                cell->phase = PhDtbStart;
                continue;
            }
            if (s < 0) {
                cell_power_down(cell);
                return cell_fail(cell, NxCellErrQmp);
            }
            if (now_ms >= cell->qmp_deadline_ms) {
                qcom_qmp_abandon(&cell->qmp);
                cell_power_down(cell);
                return cell_fail(cell, NxCellErrQmpTimeout);
            }
            cell_state(cell, NxCellStateLoadState);
            return cell->state;
        }
        case PhRailsFind: {
            int rc = cell_read_cmd_db(cell);
            if (rc) return cell_fail(cell, rc);
            rc = qcom_cmd_db_find(cell->config.cmd_db_buffer, NX729J_CELLULAR_CMD_DB_SIZE, "cx.lvl", &cell->cx_resource);
            if (rc) return cell_fail(cell, NxCellErrCmdDb);
            rc = qcom_cmd_db_find(cell->config.cmd_db_buffer, NX729J_CELLULAR_CMD_DB_SIZE, "mss.lvl", &cell->mss_resource);
            if (rc) return cell_fail(cell, NxCellErrCmdDb);
            if (qcom_rpmh_level_index(&cell->cx_resource, cell->config.cx_level, &cell->cx_index) ||
                qcom_rpmh_level_index(&cell->mss_resource, cell->config.mss_level, &cell->mss_index))
                return cell_fail(cell, NxCellErrRails);
            const uint32_t drv_id = cell_read32(cell, NxCellWindowRsc, 0);
            cell->rsc_layout = nx729j_cellular_rsc_layout(drv_id);
            if (!cell->rsc_layout.tcs_stride || !cell->rsc_layout.control) return cell_fail(cell, NxCellErrRails);
            const uint32_t bit = 1u << cell->config.rsc_tcs;
            const uint64_t enable_at = (uint64_t)NX729J_CELLULAR_RSC_TCS;
            cell_write32(cell, NxCellWindowRsc, enable_at, cell_read32(cell, NxCellWindowRsc, enable_at) | bit);
            if (cell_rails_request(cell, cell->cx_index, cell->mss_index)) return cell_fail(cell, NxCellErrRails);
            cell->rails_requested = 1;
            cell->rails_deadline_ms = now_ms + cell->config.rails_timeout_ms;
            cell_state(cell, NxCellStateRails);
            cell->phase = PhRailsWait;
            continue;
        }
        case PhRailsWait: {
            const uint32_t bit = 1u << cell->config.rsc_tcs;
            const uint32_t status = cell_read32(cell, NxCellWindowRsc,
                                                (uint64_t)NX729J_CELLULAR_RSC_TCS + cell->rsc_layout.irq_status);
            if (((status | cell->rsc_done) & bit) != 0) {
                cell_rsc_finish(cell);
                cell->rsc_done &= ~bit;
                cell->rails_voted = 1;
                cell_state(cell, NxCellStateRails);
                cell->phase = PhDtbAuth;
                continue;
            }
            if (now_ms >= cell->rails_deadline_ms) {
                cell_vote_off(cell);
                return cell_fail(cell, NxCellErrRailsTimeout);
            }
            cell_state(cell, NxCellStateRails);
            return cell->state;
        }
        case PhDtbAuth: {
            /* qcom,pil-force-shutdown / Linux qcom_pas_start stops any stale image before loading. */
            (void)cell_scm_shutdown(cell, cell->config.mpss_pas_id);
            (void)cell_scm_shutdown(cell, cell->config.dtb_pas_id);
            cell->mpss_started = 0;
            cell->dtb_started = 0;
            const int rc = cell_authenticate(cell, NxCellRegionDtb);
            if (rc) {
                cell_power_down(cell);
                return cell_fail(cell, rc);
            }
            cell_state(cell, NxCellStateDtbAuthenticated);
            cell->phase = PhDtbLoad;
            continue;
        }
        case PhDtbLoad: {
            const int rc = cell_load_segments(cell, NxCellRegionDtb);
            if (rc) {
                cell_release_meta(cell, NxCellRegionDtb);
                (void)cell_scm_shutdown(cell, cell->config.dtb_pas_id);
                cell_power_down(cell);
                return cell_fail(cell, rc);
            }
            cell_state(cell, NxCellStateDtbLoaded);
            /* Linux qcom_pas_start: the AOP load-state message goes after the DTB segment load and
             * before the DTB reset. */
            cell->qmp_deadline_ms = now_ms + cell->config.qmp_timeout_ms;
            cell->phase = PhQmpOpen;
            continue;
        }
        case PhDtbStart: {
            if (cell_scm_auth_and_reset(cell, cell->config.dtb_pas_id)) {
                cell_release_meta(cell, NxCellRegionDtb);
                (void)cell_scm_shutdown(cell, cell->config.dtb_pas_id);
                cell_power_down(cell);
                return cell_fail(cell, NxCellErrScmAuth);
            }
            cell->dtb_started = 1;
            /* Keep the metadata page until the modem reaches ready (Linux releases after
             * qcom_q6v5_wait_for_start); the MPSS metadata gets the second low-metadata slot. */
            cell_state(cell, NxCellStateDtbStarted);
            cell->phase = PhMpssAuth;
            continue;
        }
        case PhMpssAuth: {
            const int rc = cell_authenticate(cell, NxCellRegionMpss);
            if (rc) {
                cell_power_down(cell);
                return cell_fail(cell, rc);
            }
            cell_state(cell, NxCellStateMpssAuthenticated);
            cell->phase = PhMpssLoad;
            continue;
        }
        case PhMpssLoad: {
            const int rc = cell_load_segments(cell, NxCellRegionMpss);
            if (rc) {
                cell_release_meta(cell, NxCellRegionMpss);
                cell_power_down(cell);
                return cell_fail(cell, rc);
            }
            cell_state(cell, NxCellStateMpssLoaded);
            cell->phase = PhMpssStart;
            continue;
        }
        case PhMpssStart: {
            /* ipa_smp2p_notify_reset: our outbound "ipa" entry is cleared when the modem (re)starts and is answered fresh
             * when the modem raises ipa-clock-query. */
            if (cell->ipa_entry >= 0 && qcom_smp2p_update(&cell->smp2p, cell->ipa_entry, 0xffffffffu, 0)) cell_smp2p_kick(cell);
            cell->ipa_clock_answered = 0;
            cell->ipa_value = 0;
            cell->ipa_changed = 0;
            if (cell_scm_auth_and_reset(cell, cell->config.mpss_pas_id)) {
                cell_release_meta(cell, NxCellRegionMpss);
                cell_power_down(cell);
                return cell_fail(cell, NxCellErrScmAuth);
            }
            /* Keep the MPSS metadata until the modem reaches ready, as Linux does. */
            cell->mpss_started = 1;
            cell->started_ms = now_ms;
            cell_state(cell, NxCellStateMpssStarted);
            cell->phase = PhWaitReady;
            continue;
        }
        case PhWaitReady: {
            const int rc = cell_smp2p_service(cell);
            if (rc) {
                cell_power_down(cell);
                return cell_fail(cell, rc);
            }
            if (cell->smp2p_in_ready && (cell->slave_changed & cell->slave_value & NX729J_CELLULAR_SMP2P_FATAL)) {
                cell_power_down(cell);
                return cell_fail(cell, NxCellErrSmp2pFatal);
            }
            if (cell->smp2p_in_ready && (cell->slave_value & NX729J_CELLULAR_SMP2P_READY)) {
                cell_release_meta(cell, NxCellRegionDtb);
                cell_release_meta(cell, NxCellRegionMpss);
                cell_state(cell, NxCellStateReady);
                cell->phase = cell->config.board_stage_only ? PhBoardReady : PhGlinkWait;
                continue;
            }
            if (now_ms >= cell->started_ms + cell->config.ready_timeout_ms) {
                cell_power_down(cell);
                return cell_fail(cell, NxCellErrTimeout);
            }
            cell_state(cell, NxCellStateWaitingReady);
            return cell->state;
        }
        case PhBoardReady: {
            /* Board-stage owner keeps SMP2P alive (fatal, handover vote-off and the modem's ipa clock query)
             * while the upstream QcomSdx70Baseband worker owns GLINK, QRTR, IPA and CommCenter. */
            const int rc = cell_smp2p_service(cell);
            if (rc) return cell_fail(cell, rc);
            if (cell->smp2p_in_ready && (cell->slave_changed & cell->slave_value & NX729J_CELLULAR_SMP2P_FATAL)) {
                cell_power_down(cell);
                return cell_fail(cell, NxCellErrSmp2pFatal);
            }
            if (cell->smp2p_in_ready && (cell->slave_changed & cell->slave_value & NX729J_CELLULAR_SMP2P_HANDOVER) &&
                !cell->handed_over) {
                cell_vote_off(cell);
                cell->handed_over = 1;
            }
            cell_state(cell, NxCellStateReady);
            return cell->state;
        }
        case PhGlinkWait: {
            cell_glink_sync_rx(cell);
            const int rc = qcom_glink_poll(&cell->glink);
            if (rc == QcomGlinkCorrupt) {
                cell_power_down(cell);
                return cell_fail(cell, NxCellErrGlink);
            }
            if (!cell->qrtr_link_up && cell->ch_qrtr && cell->ch_qrtr->up) cell_qrtr_link_up(cell);
            if (cell->qrtr_initialized && cell->qrtr_link_up) {
                cell_state(cell, NxCellStateQrtrUp);
                cell->phase = PhOperational;
                continue;
            }
            cell_state(cell, NxCellStateReady);
            return cell->state;
        }
        case PhOperational:
            return cell_operational(cell);
        case PhFailed:
        default:
            return NxCellStateFailed;
        }
    }
    return cell->state;
}

const char *nx729j_cellular_state_name(int state)
{
    switch (state) {
    case NxCellStateIdle: return "idle";
    case NxCellStateMapped: return "mapped";
    case NxCellStateFirmware: return "firmware";
    case NxCellStateSmp2p: return "smp2p";
    case NxCellStateGlinkSetup: return "glink-setup";
    case NxCellStateDoorbells: return "doorbells";
    case NxCellStateLoadState: return "load-state";
    case NxCellStateRails: return "rails";
    case NxCellStateDtbAuthenticated: return "dtb-authenticated";
    case NxCellStateDtbLoaded: return "dtb-loaded";
    case NxCellStateDtbStarted: return "dtb-started";
    case NxCellStateMpssAuthenticated: return "mpss-authenticated";
    case NxCellStateMpssLoaded: return "mpss-loaded";
    case NxCellStateMpssStarted: return "mpss-started";
    case NxCellStateWaitingReady: return "waiting-ready";
    case NxCellStateReady: return "ready";
    case NxCellStateQrtrUp: return "qrtr-up";
    case NxCellStateBasebandUp: return "baseband-up";
    case NxCellStateFailed: return "failed";
    default: return "unknown";
    }
}

const char *nx729j_cellular_error_name(int error)
{
    switch (error) {
    case NxCellOk: return "ok";
    case NxCellErrArgument: return "argument";
    case NxCellErrConfig: return "config";
    case NxCellErrMap: return "map";
    case QcomMdtReadError: return "mdt-read";
    case QcomMdtNotElf: return "mdt-not-elf";
    case QcomMdtBadHeaders: return "mdt-bad-headers";
    case QcomMdtNoHash: return "mdt-no-hash";
    case QcomMdtTooMany: return "mdt-too-many-segments";
    case QcomMdtNoSegments: return "mdt-no-segments";
    case QcomMdtOutside: return "mdt-outside";
    case QcomMdtTooSmall: return "mdt-too-small";
    case NxCellErrFirmwareLayout: return "firmware-layout";
    case NxCellErrSmemTable: return "smem-table";
    case NxCellErrSmemAlloc: return "smem-alloc";
    case NxCellErrSmp2p: return "smp2p";
    case NxCellErrGlink: return "glink";
    case NxCellErrIrq: return "irq";
    case NxCellErrQmp: return "qmp";
    case NxCellErrQmpTimeout: return "qmp-timeout";
    case NxCellErrCmdDb: return "cmd-db";
    case NxCellErrRails: return "rails";
    case NxCellErrRailsTimeout: return "rails-timeout";
    case NxCellErrDma: return "dma";
    case NxCellErrMdtMetadata: return "mdt-metadata";
    case NxCellErrScmInit: return "scm-init-image";
    case NxCellErrScmMemSetup: return "scm-mem-setup";
    case NxCellErrScmAuth: return "scm-auth-and-reset";
    case NxCellErrLoad: return "firmware-load";
    case NxCellErrTimeout: return "ready-timeout";
    case NxCellErrSmp2pFatal: return "modem-fatal";
    case NxCellErrQrtr: return "qrtr";
    default: return "unknown";
    }
}
