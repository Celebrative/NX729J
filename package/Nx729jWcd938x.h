/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * NX729J WCD938x headphone playback path.
 *
 * Portable, freestanding C module derived from the vendor audio-kernel
 * wcd938x codec driver (wcd938x.c, wcd-clsh.c, wcd938x-regmap.c,
 * wcd938x-registers.h), the vendor kalama machine port tables
 * (kalama-port-config.h) and the SoundWire master copy routine
 * (swr-mstr-ctrl.c).  It has no OS or kernel dependencies; all register
 * access, delays and the SoundWire datapath hook are supplied by the caller.
 *
 * Scope: only the WCD938x RX/HPH playback path, 48 kHz stereo, class-AB LOHIFI
 * (the upstream alsa-ucm-conf HeadphoneABEnableSeq mode for WCD938x systems
 * where Class-H LOHIFI causes headphone noise; valid on WCD9380 and WCD9385),
 * the RX macro and codec companders disabled, LDOH disabled.  No microphone,
 * MBHC/headset detection or ear/aux path is touched.
 *
 * Register address convention:
 *   NxWcdOps.write/read use the 16-bit WCD938x CSR addresses from
 *   wcd938x-registers.h, which already include the 0x3000 base
 *   (for example SLEEP_CTL = 0x3103, ANA_HPH = 0x3009, DIGITAL_CDC_RX0_CTL =
 *   0x340d).  In this port these accesses go through the TX SoundWire command
 *   FIFO to the codec's TX slave device (the same interface the existing
 *   AudioProbe swrRead/swrWrite/swrUpdate helpers use with dev = enumerated
 *   TX slave number, normally 1).  The NxWcdOps callbacks return 0 on
 *   success and non-zero on failure.
 *
 * Caller responsibilities (hardware outside this codec register file):
 *   - Enable the codec's 1.8 V supply (ldob15 in the NX729J board DTS) before
 *     touching registers, and release the codec reset (gpio108, active low)
 *     with the vendor 20 us low/high delays.
 *   - Bring up the TX SoundWire master/clock so codec CSR access works, and
 *     enumerate the TX slave device used by the register callbacks.
 *   - Bring up the RX SoundWire master (RX macro clock/frame/interpolator,
 *     RX slave enumerated), the codec DMA RX0 / LPASS audio path and the DSP
 *     graph.  The RX SoundWire port parameters below are exported from the
 *     vendor driver so AudioProbe.cpp can program the RX master and RX slave
 *     data ports without duplicating the mapping.
 *
 * Recommended order:
 *   1. Power/reset codec, bring up TX and RX SoundWire masters/slaves.
 *   2. nx_wcd938x_init(ops)            - vendor wcd938x_init_reg.
 *   3. Optionally program the RX master and RX slave ports (see below), or
 *      let NxWcdOps.rx_datapath_enable do it at the vendor
 *      swr_slvdev_datapath_control(true) point inside nx_wcd938x_hp_enable().
 *   4. nx_wcd938x_hp_enable(ops, 48000, 2).
 *   5. Start/unmute the DSP playback graph.
 *   Teardown: mute/stop DSP, nx_wcd938x_hp_disable(ops), then stop RX/TX.
 *
 * Notes and unverified points (hardware is not yet tested):
 *   - The class-H/Class-AB state machine register order and delay values are
 *     copied verbatim from wcd-clsh.c / wcd938x.c for CLS_AB_LOHIFI with
 *     comp1_enable = comp2_enable = false and ldoh = false (the driver's
 *     zero-initialised defaults).  CLS_AB_LOHIFI keeps CLASSH_MODE_3 bit 1,
 *     skips the LOHIFI HPH_REFBUFF_LP_CTL writes and sets ANA_RX_SUPPLIES
 *     bit 1 in PA POST_PMU (Class-AB regulator mode).
 *   - The DAPM PGA widgets for HPHL/HPHR also own ANA_HPH bit 7 / bit 6
 *     (HPHL PGA / HPHR PGA).  Those bits are written explicitly here because
 *     this module does not run ASoC DAPM; both widget PRE_PMUs run before
 *     the coalesced ANA_HPH 0xc0 write and HPHL POST owns the one shared
 *     20 ms HPH_PA_DELAY sleep.
 *   - Vendor codec driver does not write the pin-level gain registers
 *     DIGITAL_CDC_HPH_GAIN_RX_0/1; only the DAPM event writes are performed.
 *   - Vendor DAPM RDAC power-down handlers both write
 *     HPH_NEW_INT_RDAC_HD2_CTL_R (not L) with 0x0f = 0x01; that vendor quirk
 *     is mirrored in hp_disable().
 *   - WCD9380 (as opposed to WCD9385) rejects CLS_H_HIFI / CLS_AB_HIFI in
 *     the vendor "RX HPH Mode" control and exposes CLS_AB_LOHIFI; the r141
 *     EFUSE_REG_0 read identifies the NX729J codec as WCD9380.
 */

#ifndef NX729J_WCD938X_H
#define NX729J_WCD938X_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Default HPH_L_EN/HPH_R_EN line gain field (bits 4:0, vendor control 0..20).
 * 20 is the vendor "HPHL/HPHR Volume" maximum and the usual mixer value. */
#define NX_WCD938X_DEFAULT_HP_VOLUME 20u
#define NX_WCD938X_MAX_HP_VOLUME 20u

/* Supported format of this conservative first path. */
#define NX_WCD938X_SUPPORTED_RATE 48000u
#define NX_WCD938X_SUPPORTED_CHANNELS 2u

typedef enum {
    NX_WCD_OK = 0,
    NX_WCD_ERR_ARGUMENT = -1,
    NX_WCD_ERR_IO = -2,
    NX_WCD_ERR_UNSUPPORTED = -3
} NxWcdStatus;

/* Coarse stage codes written to *stage by the *_ex functions.  On success
 * *stage becomes NX_WCD_STAGE_DONE; on failure it identifies the last step
 * that was entered (the failing register read/write or hook). */
typedef enum {
    NX_WCD_STAGE_NONE = 0,
    NX_WCD_STAGE_DONE = 1,

    NX_WCD_STAGE_INIT_SLEEP_CTL = 10,
    NX_WCD_STAGE_INIT_DELAYS,
    NX_WCD_STAGE_INIT_LDORXTX,
    NX_WCD_STAGE_INIT_BIAS,
    NX_WCD_STAGE_INIT_RDAC_TRIM,
    NX_WCD_STAGE_INIT_TXFE,
    NX_WCD_STAGE_INIT_MICB_TEST,
    NX_WCD_STAGE_INIT_EFUSE_READ,
    NX_WCD_STAGE_INIT_SLEEP_EFUSE,
    NX_WCD_STAGE_INIT_SURGE,

    NX_WCD_STAGE_HP_VALIDATE = 30,
    NX_WCD_STAGE_HP_RX_CLOCK,
    NX_WCD_STAGE_HP_RDAC_PRE,
    NX_WCD_STAGE_HP_RDAC_POST,
    NX_WCD_STAGE_HP_RDAC_POST_VOLUME,
    NX_WCD_STAGE_HP_LEFT_DATAPATH,
    NX_WCD_STAGE_HP_CLASS_H,
    NX_WCD_STAGE_HP_LEFT_PA_PRE,
    NX_WCD_STAGE_HP_LEFT_PA_DELAY,
    NX_WCD_STAGE_HP_LEFT_PA_POST,
    NX_WCD_STAGE_HP_RIGHT_PA_PRE,
    NX_WCD_STAGE_HP_RIGHT_PA_DELAY,
    NX_WCD_STAGE_HP_RIGHT_PA_POST,

    NX_WCD_STAGE_DISABLE_RIGHT_PA_PRE = 50,
    NX_WCD_STAGE_DISABLE_RIGHT_PA_POST,
    NX_WCD_STAGE_DISABLE_LEFT_PA_PRE,
    NX_WCD_STAGE_DISABLE_LEFT_PA_POST,
    NX_WCD_STAGE_DISABLE_CLASS_H,
    NX_WCD_STAGE_DISABLE_RDAC,
    NX_WCD_STAGE_DISABLE_RX_CLOCK,
    NX_WCD_STAGE_DISABLE_DATAPATH,

    NX_WCD_STAGE_PORT_CONFIG = 70,
    NX_WCD_STAGE_PORT_PREPARE,
    NX_WCD_STAGE_PORT_CHANNEL_ENABLE,
    NX_WCD_STAGE_PORT_DISABLE
} NxWcdStage;

/*
 * Codec register access + delays + optional SoundWire datapath hook.
 *
 * write(ctx, reg, value): write one byte to a WCD938x CSR register (0x3xxx).
 * read(ctx, reg, *value): read one byte from a WCD938x CSR register.
 * delay_us(ctx, us): delay at least us microseconds (may busy-wait).
 * rx_datapath_enable/disable are optional (may be NULL).  They are invoked at
 * the vendor driver's swr_slvdev_datapath_control() points:
 *   - enable: inside HPHL PA PRE_PMU, after RDAC clocks/DAC setup and before
 *     class-H/PA enable.  For CLS_AB_LOHIFI the callee programs only the HPH
 *     port (master port 1 and codec RX slave port 0; vendor
 *     wcd938x_enable_clsh() connects the CLSH port only for CLS_H_* modes),
 *     switches the SoundWire bank/frame shape and enables the RX data path.
 *   - disable: at the end of hp_disable() after PA/RDAC/RX clocks are off
 *     (the CLS_H_PORT supply off path in vendor code); callee should disable
 *     the RX SoundWire data path/ports.
 * A non-zero return is reported as NX_WCD_ERR_IO with the corresponding
 * stage code.  ctx is passed unchanged to every callback.
 */
typedef struct {
    int (*write)(void *ctx, uint16_t reg, uint8_t value);
    int (*read)(void *ctx, uint16_t reg, uint8_t *value);
    void (*delay_us)(void *ctx, uint32_t us);
    void *ctx;
    int (*rx_datapath_enable)(void *ctx);
    int (*rx_datapath_disable)(void *ctx);
} NxWcdOps;

/*
 * SoundWire RX port plan for 48 kHz stereo headphone playback with class-H
 * HiFi / class-AB LOHIFI, derived from:
 *   - wcd938x DTS qcom,rx_swr_ch_map:
 *       slave port 0: HPH_L (ch_mask 0x01), HPH_R (ch_mask 0x02)
 *       slave port 1: CLSH  (ch_mask 0x01)
 *   - rx_swr_master DTS qcom,swr-port-mapping:
 *       master port 1: HPH_L (ch mask 0x01), HPH_R (ch mask 0x02)
 *       master port 2: CLSH  (ch mask 0x03 as written in the board DTS)
 *   - kalama-port-config.h rx_frame_params_default (SWR_UC0):
 *       port 1 HPH/EAR : si=3,  off1=0, off2=0, hstart/hstop=0xFF, wd_len=1,
 *                        bp_mode=0xFF, bgp=0xFF, lane=1, dir=0, stream=0
 *       port 2 HPH_CLH : si=63, off1=0, off2=0, hstart=3, hstop=6, wd_len=7,
 *                        bp_mode=0, bgp=0xFF, lane=0, dir=0, stream=2
 * Port numbers follow the vendor macros:
 *   slave_port  = 0-based codec data-port index (SWRS_DP_* regs 0x100*n).
 *   master_port = 1-based RX master port number (SWRM_DP_*_BANK(n, bank)
 *                 regs 0x1024 + 0x100*n + 0x40*bank, n = 1..13).
 *     Master port 1 is SWRM register base 0x1124 + 0x40*bank; port 2 is
 *     0x1224 + 0x40*bank (the same 0x1224 base AudioProbe already uses for
 *     TX master port 2).
 * Master register value formulas from swrm_copy_data_port_config():
 *   SWRM_DP_PORT_CTRL_BANK(p,b) = (master_ch_mask << 24) |
 *                                 (offset2 << 16) | (offset1 << 8) |
 *                                 (sample_interval & 0xff)
 *   SWRM_DP_SAMPLECTRL2_BANK(p,b) = sample_interval >> 8
 *   SWRM_DP_PORT_CTRL_2_BANK(p,b) = lane_ctrl               (if != 0xff)
 *   SWRM_DP_BLOCK_CTRL_1(p)       = word_length             (if != 0xff)
 *   SWRM_DP_BLOCK_CTRL2_BANK(p,b) = block_group_count       (if != 0xff)
 *   SWRM_DP_PORT_HCTRL_BANK(p,b)  = (hstop << 4) | hstart   (else 0xf0)
 *   SWRM_DP_BLOCK_CTRL3_BANK(p,b) = block_pack_mode         (if != 0xff)
 * stream_type follows vendor swr-mstr-ctrl.h (SWR_PDM=0, SWR_PCM=1,
 * SWR_PDM_32=2).
 */
#define NX_WCD938X_RX_PORT_COUNT 2u
#define NX_WCD938X_RX_HPH_SLAVE_PORT 0u
#define NX_WCD938X_RX_CLSH_SLAVE_PORT 1u
#define NX_WCD938X_RX_HPH_MASTER_PORT 1u
#define NX_WCD938X_RX_CLSH_MASTER_PORT 2u
#define NX_WCD938X_RX_HPH_SLAVE_CH_MASK 0x03u
#define NX_WCD938X_RX_CLSH_SLAVE_CH_MASK 0x01u
#define NX_WCD938X_RX_HPH_MASTER_CH_MASK 0x03u
#define NX_WCD938X_RX_CLSH_MASTER_CH_MASK 0x03u

typedef struct {
    uint8_t slave_port;         /* 0-based codec RX data port */
    uint8_t slave_ch_mask;      /* SWRS_DP_CHANNEL_ENABLE_BANK value */
    uint8_t master_port;        /* 1-based RX SoundWire master port */
    uint8_t master_ch_mask;     /* RX master channel mask (DTS) */
    uint16_t sample_interval;   /* SWRM sinterval (SI) */
    uint8_t offset1;
    uint8_t offset2;
    uint8_t hstart;             /* 0xff = invalid / not written */
    uint8_t hstop;              /* 0xff = invalid / not written */
    uint8_t word_length;
    uint8_t block_pack_mode;    /* 0xff = invalid / not written */
    uint8_t block_group_count;  /* 0xff = invalid / not written */
    uint8_t lane_ctrl;
    uint8_t direction;          /* 0 = output from master to codec */
    uint8_t stream_type;        /* 0 = SWR_PDM, 1 = SWR_PCM, 2 = SWR_PDM_32 */
} NxWcdRxPort;

/* [0] = HPH_L/HPH_R on slave port 0 / master port 1 (active in CLS_AB_LOHIFI).
 * [1] = CLSH (class-H) on slave port 1 / master port 2 (class-H modes only). */
extern const NxWcdRxPort nx_wcd938x_rx_ports[NX_WCD938X_RX_PORT_COUNT];

/*
 * Callback used for RX codec slave data-port register writes:
 *   write(ctx, reg, value) where reg is a SoundWire slave register address
 *   (0x102, 0x120+bank, 0x122+bank, ...).  It is NOT the codec CSR 0x3000
 *   page and must be sent over the RX SoundWire master command FIFO to the
 *   enumerated RX slave device number.  Returns 0 on success.
 */
typedef int (*NxWcdPortWrite)(void *ctx, uint16_t reg, uint8_t value);

/* Configure one codec RX slave data port for both SoundWire banks and enable
 * its channels.  Register fields come from NxWcdRxPort / vendor
 * swrm_copy_data_port_config(); the port control/prepare writes (0x102 = 0,
 * 0x105 = 0x02) mirror the existing working AudioProbe micStream sequence
 * (those two writes are not emitted by the vendor master driver, which uses
 * its own bank-switch flow).  Returns NX_WCD_OK or an error status. */
int nx_wcd938x_rx_slave_port_enable(const NxWcdRxPort *port,
                                    NxWcdPortWrite write, void *ctx,
                                    NxWcdStage *stage);

/* Clear channel enables for both banks of one codec RX slave data port. */
int nx_wcd938x_rx_slave_port_disable(const NxWcdRxPort *port,
                                     NxWcdPortWrite write, void *ctx,
                                     NxWcdStage *stage);

/* Vendor wcd938x_init_reg() base/startup register sequence.  Call once after
 * codec power/reset and TX SoundWire enumeration, before hp_enable(). */
int nx_wcd938x_init(const NxWcdOps *ops);
int nx_wcd938x_init_ex(const NxWcdOps *ops, NxWcdStage *stage);

/* Enable the stereo HPHL/HPHR DAC+PA path (48 kHz, 2 channels).  Requires
 * nx_wcd938x_init() to have succeeded after the last codec reset. */
int nx_wcd938x_hp_enable(const NxWcdOps *ops, uint32_t rate, unsigned channels);
int nx_wcd938x_hp_enable_ex(const NxWcdOps *ops, uint32_t rate,
                            unsigned channels, NxWcdStage *stage);

/* Mute/disable the stereo HPH path in vendor DAPM power-down order.  Safe to
 * call after a successful hp_enable(); does not reset the codec. */
int nx_wcd938x_hp_disable(const NxWcdOps *ops);
int nx_wcd938x_hp_disable_ex(const NxWcdOps *ops, NxWcdStage *stage);

/* Set HPHL/HPHR line gain (0..20) directly in HPH_L_EN/HPH_R_EN bits 4:0.
 * Does not alter the compander-disable bit 5.  Returns NX_WCD_ERR_ARGUMENT
 * when left/right exceed NX_WCD938X_MAX_HP_VOLUME. */
int nx_wcd938x_set_hp_volume(const NxWcdOps *ops, uint8_t left, uint8_t right);

#ifdef __cplusplus
}
#endif

#endif /* NX729J_WCD938X_H */
