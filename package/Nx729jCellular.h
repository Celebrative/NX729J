/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* NX729J SM8550 modem boot and QRTR transport foundation.
 *
 * This is the board adapter for the Kalama modem PAS (remoteproc-mss@04080000) and its GLINK/QRTR link.  It reuses the portable
 * Qualcomm cores already in this package (QcomMdt, QcomSmem, QcomSmp2p, QcomGlink, QcomQrtr, QcomQmp, QcomRpmh, QcomScm) and feeds
 * QRTR services and QMI data to the upstream QcomBaseband board hooks (coachz_baseband_*).
 *
 * Everything here is host-testable model code.  The hardware access helpers and all register addresses are UNQUALIFIED until a
 * real NX729J modem boot is performed.  The vendor devicetree's "qcom,kalama-modem-pas" node has no qcom,pas-id; the resolved
 * values 4 (modem.mdt) and 0x26 (modem_dtb.mdt) come from the Linux mainline SM8550 match data for the equivalent
 * "qcom,sm8550-mpss-pas" node (drivers/remoteproc/qcom_q6v5_pas.c, sm8550_mpss_resource) and the split names modem/modem_dtb
 * are the vendor modem_a image pieces consumed by sheng_fw_open("modem:...").  They remain boot-argument overridable until a
 * real PAS call succeeds on the device.  No firmware is embedded, generated or bypassed here: the real board adapter supplies
 * read callbacks over the device's own modem firmware partition and real SCM/PAS calls.
 *
 * MhiBoot is deliberately not used on this boot path: the SM8550 modem here is an internal PAS remoteproc booted through SCM, not
 * an MHI/PCIe endpoint.  QcomBaseband's AppleBaseband IOKit bridge still presents the MHI/PCIe interface to iOS on top of QRTR.
 */
#ifndef NX729J_CELLULAR_H
#define NX729J_CELLULAR_H

#include <stddef.h>
#include <stdint.h>

#include "QcomGlink.h"
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomQrtr.h"
#include "QcomRpmh.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- NX729J vendor devicetree facts (package/firmware/nx729j.dts) ---- */
#define NX729J_CELLULAR_PAS_BASE 0x04080000ull          /* remoteproc-mss@04080000 reg */
#define NX729J_CELLULAR_PAS_SIZE 0x00010000u
/* remoteproc-mss clocks = <0x37 0x00>, clock-names = "xo" (RPMh clock controller phandle 0x37, cell 0).  The vendor node has no
 * resets property and no iommus property; cx-supply/mx-supply resolve to cx.lvl/mss.lvl with cx-uV-uA = <0x180 0x186a0> and
 * mx-uV-uA = <0x140 0x186a0>. */
#define NX729J_CELLULAR_MODEM_CLOCK_XO_PHANDLE 0x37u
#define NX729J_CELLULAR_MODEM_CLOCK_XO_CELL 0u
#define NX729J_CELLULAR_MODEM_CX_SUPPLY_PHANDLE 0x24u     /* rpmh-regulator-cxlvl / cx.lvl */
#define NX729J_CELLULAR_MODEM_MX_SUPPLY_PHANDLE 0x7eu     /* rpmh-regulator-msslvl / mss.lvl */
#define NX729J_CELLULAR_MODEM_CX_UV_UA_LEVEL 0x180u
#define NX729J_CELLULAR_MODEM_MX_UV_UA_LEVEL 0x140u
#define NX729J_CELLULAR_MPSS_BASE 0x8a800000ull         /* mpss_region@89800000 reg */
#define NX729J_CELLULAR_MPSS_SIZE 0x10800000u
#define NX729J_CELLULAR_MPSS_DTB_BASE 0x9b000000ull     /* q6_mpss_dtb_region@9b000000 reg */
#define NX729J_CELLULAR_MPSS_DTB_SIZE 0x00080000u
#define NX729J_CELLULAR_MPSS_DSM_BASE 0xd4d00000ull     /* mpss_dsm_region@d4d00000, phandle 0x82 */
#define NX729J_CELLULAR_MPSS_DSM_SIZE 0x03300000u
#define NX729J_CELLULAR_SMEM_BASE 0x81d00000ull         /* smem_region@81d00000, hwlocks <tcsr-mutex 3> */
#define NX729J_CELLULAR_SMEM_SIZE 0x00200000u
#define NX729J_CELLULAR_SMP2P_IN_ITEM 0x1b3u            /* qcom,smp2p-modem qcom,smem = <0x1b3 0x1ac> (in, out) */
#define NX729J_CELLULAR_SMP2P_OUT_ITEM 0x1acu
#define NX729J_CELLULAR_LOCAL_PID 0u
#define NX729J_CELLULAR_REMOTE_PID 1u
#define NX729J_CELLULAR_GLINK_DESC_ITEM 478u            /* SMEM_GLINK_NATIVE_XPRT_DESCRIPTOR in the modem partition */
#define NX729J_CELLULAR_GLINK_TX_ITEM 479u              /* SMEM_GLINK_NATIVE_XPRT_FIFO_0, allocated by AP */
#define NX729J_CELLULAR_GLINK_RX_ITEM 480u              /* SMEM_GLINK_NATIVE_XPRT_FIFO_1, allocated by MPSS */
#define NX729J_CELLULAR_GLINK_DESC_SIZE 32u
#define NX729J_CELLULAR_GLINK_TX_SIZE 0x4000u           /* 16 KiB, as Linux qcom_glink_smem */
#define NX729J_CELLULAR_GLINK_CHANNEL_QRTR "IPCRTR"
#define NX729J_CELLULAR_GLINK_CHANNEL_DS "DS"
/* qcom,modem_qrtr qcom,intents = <0x800 5 0x2000 3 0x4400 2>; QcomGlink takes one uniform intent size, so use the largest size
 * with the count given for that size.  qcom,modem_ds qcom,intents = <0x4000 2>. */
#define NX729J_CELLULAR_QRTR_INTENT_SIZE 0x4400u
#define NX729J_CELLULAR_QRTR_INTENT_COUNT 2u
#define NX729J_CELLULAR_DS_INTENT_SIZE 0x4000u
#define NX729J_CELLULAR_DS_INTENT_COUNT 2u
/* modem slave-kernel entries named in the DTS interrupts-extended list. */
#define NX729J_CELLULAR_SMP2P_FATAL (1u << 0)
#define NX729J_CELLULAR_SMP2P_READY (1u << 1)
#define NX729J_CELLULAR_SMP2P_HANDOVER (1u << 2)
#define NX729J_CELLULAR_SMP2P_STOP_ACK (1u << 3)
#define NX729J_CELLULAR_SMP2P_SHUTDOWN_ACK (1u << 7)
/* Resolved modem PAS IDs and split firmware names.  Vendor compatible qcom,kalama-modem-pas has no qcom,pas-id property;
 * Linux SM8550 qcom,sm8550-mpss-pas (same MPSS hardware) uses pas_id 4 for "modem.mdt" and dtb_pas_id 0x26 for
 * "modem_dtb.mdt".  sheng_fw_open("modem:NAME") reads the split NAME.b00/.b01... pieces from image/NAME.b00 of modem_a. */
#define NX729J_CELLULAR_MPSS_PAS_ID 4u
#define NX729J_CELLULAR_DTB_PAS_ID 0x26u
#define NX729J_CELLULAR_MPSS_FIRMWARE "modem"
#define NX729J_CELLULAR_DTB_FIRMWARE "modem_dtb"
#define NX729J_CELLULAR_MPSS_MDT_NAME "modem.mdt"
#define NX729J_CELLULAR_DTB_MDT_NAME "modem_dtb.mdt"

/* TCSR mutex: syscon@1f40000, hwlock 3 at stride 0x1000 (the same register AdspProbe uses). */
#define NX729J_CELLULAR_MUTEX_BASE 0x1f40000ull
#define NX729J_CELLULAR_MUTEX_SIZE 0x00020000u
#define NX729J_CELLULAR_MUTEX_INDEX 3u
#define NX729J_CELLULAR_MUTEX_STRIDE 0x1000u
/* IPCC qcom,ipcc@408000, SPI 0xe5 = 229; mboxes cells give IPCC client MPSS = 2, signals GLINK_QMP = 0, SMP2P = 2. */
#define NX729J_CELLULAR_IPCC_BASE 0x00408000ull
#define NX729J_CELLULAR_IPCC_SIZE 0x00001000u
#define NX729J_CELLULAR_IPCC_SPI 229u
#define NX729J_CELLULAR_IPCC_CLIENT_MPSS 2u
#define NX729J_CELLULAR_IPCC_CLIENT_AOP 0u
#define NX729J_CELLULAR_IPCC_SIGNAL_GLINK_QMP 0u
#define NX729J_CELLULAR_IPCC_SIGNAL_SMP2P 2u
/* power-controller@c300000 (AOSS QMP), RSC drv@2 at 0x17a20000 with tcs-offset 0xd00 and SPI 5, cmd-db 0x81c60000. */
#define NX729J_CELLULAR_AOSS_BASE 0x0c300000ull
#define NX729J_CELLULAR_AOSS_SIZE 0x00000400u
#define NX729J_CELLULAR_RSC_BASE 0x17a20000ull
#define NX729J_CELLULAR_RSC_SIZE 0x00010000u
#define NX729J_CELLULAR_RSC_TCS 0x0d00u
#define NX729J_CELLULAR_RSC_SPI 5u
#define NX729J_CELLULAR_RSC_TCS_MODEM 2u                /* active TCS 0-2; AdspProbe uses 1 and Wi-Fi uses 0 */
#define NX729J_CELLULAR_RSC_FALLBACK_DRV_ID (3u << 16)  /* DRV2 id reads zero on SM8550; major-3 TCS layout */
static inline QcomRscLayout nx729j_cellular_rsc_layout(uint32_t drv_id)
{
    return qcom_rsc_layout(drv_id ? drv_id : NX729J_CELLULAR_RSC_FALLBACK_DRV_ID);
}
#define NX729J_CELLULAR_CMD_DB_BASE 0x81c60000ull
#define NX729J_CELLULAR_CMD_DB_SIZE 0x00020000u
#define NX729J_CELLULAR_MODEM_WDOG_SPI 264u             /* GIC_SPI 0x108 in interrupts-extended */
#define NX729J_CELLULAR_QMP_LOAD_ON "{class: image, res: load_state, name: modem, val: on}"
#define NX729J_CELLULAR_QMP_LOAD_OFF "{class: image, res: load_state, name: modem, val: off}"

/* ---- IPA v5.5 facts from the same DTS and the generated Nx729jIpaV55.h table ---- */
#define NX729J_CELLULAR_IPA_BASE 0x03e00000ull
#define NX729J_CELLULAR_IPA_SIZE 0x00084000u
#define NX729J_CELLULAR_IPA_GSI_BASE 0x03e04000ull
#define NX729J_CELLULAR_IPA_GSI_SIZE 0x000fc000u
#define NX729J_CELLULAR_IPA_HW_VER 0x18u                /* IPA v5.5 */
#define NX729J_CELLULAR_IPA_IRQ_SPI 0x28eu
#define NX729J_CELLULAR_IPA_GSI_IRQ_SPI 0x1b0u
#define NX729J_CELLULAR_IPA_PAS_ID 0x0fu
/* Vendor qcom,ipa@3e00000 firmware-names = "ipa_fws", pas-ids = <0x0f>, memory-regions = <0x2dc>.  Phandle 0x2dc is
 * ipa_gsi_region@9b090000 (size 0xa000), NOT ipa_fw_region@9b080000 (phandle 0x2db, size 0x10000); the vendor dataipa
 * ipa_firmware_load() selects the region by firmware-names index, so 0x9b090000/0xa000 is the vendor load target.  Linux
 * mainline sm8550.dtsi instead uses memory-region <&ipa_fw_mem> (0x9b080000/0x10000) with qcom,gsi-loader = "self".  The
 * loader defaults to the vendor DTS target and allows a boot-argument override until phone extraction measures ipa_fws. */
#define NX729J_CELLULAR_IPA_FW_BASE 0x9b080000ull        /* ipa_fw_region@9b080000 */
#define NX729J_CELLULAR_IPA_FW_SIZE 0x00010000u
#define NX729J_CELLULAR_IPA_GSI_REGION_BASE 0x9b090000ull
#define NX729J_CELLULAR_IPA_GSI_REGION_SIZE 0x0000a000u
#define NX729J_CELLULAR_IPA_FWS_REGION_BASE 0x9b090000ull
#define NX729J_CELLULAR_IPA_FWS_REGION_SIZE 0x0000a000u
#define NX729J_CELLULAR_IPA_FWS_FIRMWARE "ipa_fws"
#define NX729J_CELLULAR_IPA_FWS_MDT_NAME "ipa_fws.mdt"
/* ipa_smmu_ap node facts: additional mapping and IOVA pool; stream is NX729J_CELLULAR_IPA_SMMU_AP (0x4a0). */
#define NX729J_CELLULAR_IPA_SMMU_ADD_IOVA 0x146a8000ull
#define NX729J_CELLULAR_IPA_SMMU_ADD_PA 0x146a8000ull
#define NX729J_CELLULAR_IPA_SMMU_ADD_SIZE 0x00002000u
#define NX729J_CELLULAR_IPA_SMMU_AP 0x4a0u
#define NX729J_CELLULAR_IPA_SMMU_WLAN 0x4a1u
#define NX729J_CELLULAR_IPA_SMMU_UC 0x4a2u
#define NX729J_CELLULAR_IPA_SMMU_11AD 0x4a4u
#define NX729J_CELLULAR_IPA_DMA_POOL_BASE 0x20000000ull
#define NX729J_CELLULAR_IPA_DMA_POOL_SIZE 0x20000000u
#define NX729J_CELLULAR_IPA_Q6_SMEM_SIZE 0xb000u        /* ipa_smmu_ap qcom,ipa-q6-smem-size */
#define NX729J_CELLULAR_IPA_CFG_OFFSET 0x140000u        /* qcom,ipa-cfg-offset */
#define NX729J_CELLULAR_IPA_BLOCK_SIZE 0x200000u        /* qcom,entire-ipa-block-size */
#define NX729J_CELLULAR_IPA_EE 0u                       /* qcom,ee */
#define NX729J_CELLULAR_IPA_PLATFORM_TYPE 1u            /* qcom,platform-type */
#define NX729J_CELLULAR_IPA_HW_MODE 0u                  /* qcom,ipa-hw-mode */

#define NX729J_CELLULAR_PAS_UNSET 0xffffffffu
#define NX729J_CELLULAR_QRTR_LOCAL_NODE 1u             /* matches ShengQrtr; confirm the modem node id on hardware */

enum {
    NxCellOk = 0,
    NxCellErrArgument = -100,
    NxCellErrConfig = -101,
    NxCellErrMap = -102,
    NxCellErrFirmwareLayout = -103,
    NxCellErrSmemTable = -104,
    NxCellErrSmemAlloc = -105,
    NxCellErrSmp2p = -106,
    NxCellErrGlink = -107,
    NxCellErrIrq = -108,
    NxCellErrQmp = -109,
    NxCellErrQmpTimeout = -110,
    NxCellErrCmdDb = -111,
    NxCellErrRails = -112,
    NxCellErrRailsTimeout = -113,
    NxCellErrDma = -114,
    NxCellErrMdtMetadata = -115,
    NxCellErrScmInit = -116,
    NxCellErrScmMemSetup = -117,
    NxCellErrScmAuth = -118,
    NxCellErrLoad = -119,
    NxCellErrTimeout = -120,
    NxCellErrSmp2pFatal = -121,
    NxCellErrQrtr = -122,
};

enum Nx729jCellularState {
    NxCellStateIdle = 0,
    NxCellStateMapped,
    NxCellStateFirmware,
    NxCellStateSmp2p,
    NxCellStateGlinkSetup,
    NxCellStateDoorbells,
    NxCellStateLoadState,
    NxCellStateRails,
    NxCellStateDtbAuthenticated,
    NxCellStateDtbLoaded,
    NxCellStateDtbStarted,
    NxCellStateMpssAuthenticated,
    NxCellStateMpssLoaded,
    NxCellStateMpssStarted,
    NxCellStateWaitingReady,
    NxCellStateReady,
    NxCellStateQrtrUp,
    NxCellStateBasebandUp,
    NxCellStateFailed = -1,
};

enum Nx729jCellularWindow {
    NxCellWindowSmem = 0,
    NxCellWindowMutex,
    NxCellWindowIpcc,
    NxCellWindowAoss,
    NxCellWindowRsc,
    NxCellWindowCmdDb,
    NxCellWindowPas,
    NxCellWindowMpss,
    NxCellWindowDtb,
    NxCellWindowCount,
};

enum Nx729jCellularRegion {
    NxCellRegionDtb = 0,
    NxCellRegionMpss,
    NxCellRegionCount,
};

#define NX_CELL_MAP_DEVICE 0
#define NX_CELL_MAP_COPYBACK 1

typedef int (*Nx729jCellularFirmwareRead)(void *context, uint64_t offset, void *to, size_t length);

typedef struct {
    Nx729jCellularFirmwareRead read;
    void *context;
    uint64_t size;
} Nx729jCellularFirmware;

typedef struct {
    uint32_t mpss_pas_id;                 /* not in nx729j.dts: caller supplies after qualification */
    uint32_t dtb_pas_id;
    uint32_t cx_level;                    /* cx-uV-uA first cell */
    uint32_t mss_level;                   /* mx-uV-uA first cell */
    uint32_t rsc_tcs;
    uint32_t qrtr_local_node;
    uint32_t qmp_timeout_ms;
    uint32_t rails_timeout_ms;
    uint32_t ready_timeout_ms;
    uint8_t *cmd_db_buffer;               /* at least NX729J_CELLULAR_CMD_DB_SIZE bytes */
    uint32_t cmd_db_buffer_size;
    struct {
        void (*new_server)(void *context, uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port);
        void (*qmi)(void *context, uint32_t dst_port, uint32_t src_node, uint32_t src_port, const uint8_t *body, uint32_t size);
        void *context;
    } modem;                              /* optional Coachz-style coachz_modem_new_server/coachz_modem_qmi adapter */
    /* Optional board hooks: called once when the modem QRTR link is up (register local QRTR services such as rmtfs), and
     * right after the hardware windows are mapped and before the modem starts (vote IPA power, configure IPA, setup SMMU).
     * on_windows_mapped returns 0 on success, nonzero to fail the modem state machine. */
    void (*on_qrtr_up)(void *context, void *cell);
    void *qrtr_context;
    int (*on_windows_mapped)(void *context, void *cell);
    void *windows_context;
    /* When non-zero the state machine stops at the MPSS SMP2P ready event and leaves
     * GLINK/QRTR/IPA protocol ownership to the upstream QcomSdx70Baseband worker. */
    int board_stage_only;
} Nx729jCellularConfig;

typedef struct {
    void *context;
    /* Hardware register operations, isolated for host models and marked unqualified until a real NX729J boot. */
    int (*map_window)(void *context, unsigned window, uint64_t base, uint64_t size, int cache, volatile uint8_t **mapped);
    void (*unmap_window)(void *context, unsigned window);
    uint32_t (*read32)(void *context, unsigned window, const volatile uint8_t *base, uint64_t offset);
    void (*write32)(void *context, unsigned window, volatile uint8_t *base, uint64_t offset, uint32_t value);
    int (*memory_write)(void *context, unsigned region, uint64_t offset, const void *source, uint32_t length);
    int (*memory_zero)(void *context, unsigned region, uint64_t offset, uint32_t length);
    void (*memory_clean)(void *context, unsigned region, uint64_t offset, uint32_t length);
    int (*dma_alloc)(void *context, uint32_t size, uint64_t *physical, uint8_t **virtual_address);
    void (*dma_free)(void *context, uint64_t physical, uint8_t *virtual_address, uint32_t size);
    void (*cache_clean)(void *context, void *address, uint32_t size);
    int (*scm)(void *context, uint32_t service, uint32_t command, uint32_t argument_info, uint64_t a, uint64_t b, uint64_t c,
               uint64_t *x0, uint64_t *x1);
    int (*attach_irq)(void *context, uint32_t irq, uint32_t trigger, void (*handler)(void *), void *argument);
    void (*delay_us)(void *context, uint32_t microseconds);
    void (*trace)(void *context, int state, int error);
} Nx729jCellularOps;

typedef struct {
    Nx729jCellularConfig config;
    Nx729jCellularOps ops;
    Nx729jCellularFirmware mpss_fw, dtb_fw;
    int phase;
    int state;
    int failed_state;
    int last_error;
    uint32_t transitions;
    volatile uint8_t *window[NxCellWindowCount];
    QcomMdtImage mpss_image, dtb_image;
    uint32_t mpss_segments, dtb_segments;
    uint64_t mpss_span, dtb_span, mpss_written, dtb_written;
    QcomSmem smem;
    QcomSmemPartition part;
    QcomSmp2p smp2p;
    int smp2p_in_ready, smp2p_in_checked;
    int stop_entry, ipa_entry, slave_entry, ipa_in_entry;
    uint32_t slave_value, slave_changed;
    uint32_t ipa_value, ipa_changed;
    int ipa_clock_answered, qrtr_services_added;
    int glink_initialized;
    QcomGlink glink;
    QcomGlinkChannel *ch_qrtr, *ch_ds;
    uint8_t qrtr_rx_storage[NX729J_CELLULAR_QRTR_INTENT_COUNT * NX729J_CELLULAR_QRTR_INTENT_SIZE];
    uint8_t ds_rx_storage[NX729J_CELLULAR_DS_INTENT_COUNT * NX729J_CELLULAR_DS_INTENT_SIZE];
    QcomQrtr qrtr;
    int qrtr_initialized, qrtr_link_up, baseband_configured;
    uint64_t qmp_deadline_ms;
    int qmp_initialized, qmp_loaded;
    QcomQmp qmp;
    QcomRscLayout rsc_layout;
    QcomRpmhResource cx_resource, mss_resource;
    uint32_t cx_index, mss_index;
    int rails_requested, rails_voted;
    uint64_t rails_deadline_ms;
    uint32_t rsc_done;
    uint64_t meta_phys[NxCellRegionCount];
    uint8_t *meta_va[NxCellRegionCount];
    uint32_t meta_size[NxCellRegionCount];
    int dtb_started, mpss_started, handed_over;
    uint64_t started_ms;
    uint32_t ipcc_kicks, ipcc_enables, irq_attach_calls, irq_attach_failures;
    uint32_t scm_calls, scm_init_image_calls, scm_mem_setup_calls, scm_auth_reset_calls, scm_shutdown_calls;
    uint64_t scm_last_x0, scm_last_x1;
    uint32_t baseband_configure_calls, baseband_new_servers, baseband_del_servers, baseband_qrtr_packets;
    uint32_t baseband_sends, baseband_send_failures, baseband_del_clients, baseband_del_sends, baseband_del_failures,
             baseband_poll_calls;
    uint32_t modem_new_servers, modem_qmis;
    uint32_t doorbell_smp2p, doorbell_glink, doorbell_aop, wdog_irqs;
    uint32_t ds_rx_packets, ds_rx_bytes;
    uint32_t qrtr_forwarded, qrtr_bad;
} Nx729jCellular;

typedef struct {
    uint32_t version;
    uint32_t mem_count;
    uint32_t smem_size;
    uint32_t core_clock_hz;
    uint32_t imem_addr;
    uint32_t imem_size;
    uint32_t ep_ap_modem_tx;
    uint32_t ep_ap_modem_rx;
} Nx729jCellularIpaFacts;

void nx729j_cellular_config_default(Nx729jCellularConfig *config);
int nx729j_cellular_layout_validate(void);
void nx729j_cellular_ipa_facts(Nx729jCellularIpaFacts *facts);

/* Validates a modem MDT image against a PAS/MPSS region without touching hardware.  Returns 0, a QcomMdt negative parse error, or
 * NxCellErrFirmwareLayout when a segment/span does not fit. */
int nx729j_cellular_firmware_validate(const Nx729jCellularFirmware *firmware, uint64_t region_base, uint64_t region_size,
                                      QcomMdtImage *image, uint64_t *span, uint32_t *segments);

int nx729j_cellular_init(Nx729jCellular *cell, const Nx729jCellularConfig *config, const Nx729jCellularOps *ops,
                         const Nx729jCellularFirmware *mpss, const Nx729jCellularFirmware *dtb);
/* Advances the non-blocking boot state machine and transport servicing.  now_ms is a monotonic millisecond clock. */
int nx729j_cellular_step(Nx729jCellular *cell, uint64_t now_ms);
/* Called from the IPCC interrupt handler (or a host model) to record a modem doorbell. */
void nx729j_cellular_doorbell(Nx729jCellular *cell, uint32_t client, uint32_t signal);
void nx729j_cellular_shutdown(Nx729jCellular *cell);
/* UNQUALIFIED register probes for the mapped PAS window (remoteproc-mss@04080000, size 0x10000). */
uint32_t nx729j_cellular_pas_read(const Nx729jCellular *cell, uint32_t offset);
void nx729j_cellular_pas_write(const Nx729jCellular *cell, uint32_t offset, uint32_t value);

const char *nx729j_cellular_state_name(int state);
const char *nx729j_cellular_error_name(int error);

#ifdef __cplusplus
}
#endif
#endif
