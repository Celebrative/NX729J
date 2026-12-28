/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Portable NX729J headphone route plan: RX SoundWire v2 master programming values and the
 * LPASS RX macro register sequence for AIF1_PB -> RX0/RX1 -> HPHL/HPHR at 48 kHz stereo.
 *
 * Values are taken from the vendor SM8550 audio-kernel:
 *   - asoc/kalama-port-config.h rx_frame_params_default[SWR_UC0] (master port tables);
 *   - soc/swr-mstr-ctrl.c swrm_copy_data_port_config / swrm_slvdev_datapath_control;
 *   - asoc/codecs/lpass-cdc/lpass-cdc-rx-macro.c and lpass-cdc-regmap.c (defaults and DAPM events);
 *   - work/device-current/package/firmware/nx729j.dts rx_swr_master / wcd938x-codec port maps.
 *
 * Header-only and freestanding so the kernel probe and host tests share the exact values.
 */
#ifndef NX729J_HEADPHONE_ROUTE_H
#define NX729J_HEADPHONE_ROUTE_H

#include <stdbool.h>
#include <stdint.h>
#include "Nx729jWcd938x.h"

/* SoundWire v2 master registers (soc/swr-mstr-registers.h). */
#define NX_SWR_MCP_FRAME_CTRL_BANK(bank)         (0x101Cu + 0x40u * (bank))
#define NX_SWR_MCP_STATUS                        0x104Cu
#define NX_SWR_DP_PORT_CTRL_BANK(p, bank)        (0x1024u + 0x100u * (p) + 0x40u * (bank))
#define NX_SWR_DP_PORT_CTRL_2_BANK(p, bank)      (0x1028u + 0x100u * (p) + 0x40u * (bank))
#define NX_SWR_DP_BLOCK_CTRL_1(p)                (0x102Cu + 0x100u * (p))
#define NX_SWR_DP_BLOCK_CTRL2_BANK(p, bank)      (0x1030u + 0x100u * (p) + 0x40u * (bank))
#define NX_SWR_DP_PORT_HCTRL_BANK(p, bank)       (0x1034u + 0x100u * (p) + 0x40u * (bank))
#define NX_SWR_DP_BLOCK_CTRL3_BANK(p, bank)      (0x1038u + 0x100u * (p) + 0x40u * (bank))
#define NX_SWR_DP_SAMPLECTRL2_BANK(p, bank)      (0x103Cu + 0x100u * (p) + 0x40u * (bank))
#define NX_SWR_DOUT_DP_PCM_PORT_CTRL(p)          (0x1054u + 0x100u * (p))
/* Slave SCP broadcast registers addressed through the master command FIFO. */
#define NX_SWR_SCP_FRAME_CTRL_BANK(bank)         (0x0060u + 0x10u * (bank))
#define NX_SWR_SCP_HOST_CLK_DIV2_CTL_BANK(bank)  (0x00E0u + 0x10u * (bank))

/* LPASS RX macro offsets (relative to 0x6ac0000, vendor RX_START_OFFSET 0x1000 removed). */
#define NX_RX_MACRO_MCLK_CTL                     0x100u
#define NX_RX_MACRO_FS_CNT_CTL                   0x104u
#define NX_RX_MACRO_SWR_CTL                      0x108u
#define NX_RX_MACRO_INT0_CFG0                    0x180u
#define NX_RX_MACRO_INT0_CFG1                    0x184u
#define NX_RX_MACRO_INT1_CFG0                    0x188u
#define NX_RX_MACRO_INT1_CFG1                    0x18Cu
#define NX_RX_MACRO_CLSH_CRC                     0x200u
#define NX_RX_MACRO_CLSH_DECAY                   0x208u
#define NX_RX_MACRO_CLSH_HPH_VPA                 0x20Cu
#define NX_RX_MACRO_CLSH_K1_MSB                  0x21Cu
#define NX_RX_MACRO_CLSH_K1_LSB                  0x220u
#define NX_RX_MACRO_TOP_HPHL_COMP_LUT            0x028u
#define NX_RX_MACRO_TOP_HPHR_COMP_LUT            0x03Cu
#define NX_RX_MACRO_COMPANDER0_CTL7              0x81Cu
#define NX_RX_MACRO_COMPANDER1_CTL7              0x87Cu
#define NX_RX_MACRO_RX0_BASE                     0x400u
#define NX_RX_MACRO_RX_PATH_STRIDE               0xC0u
#define NX_RX_MACRO_PATH_CTL                     0x00u
#define NX_RX_MACRO_PATH_CFG0                    0x04u
#define NX_RX_MACRO_PATH_CFG1                    0x08u
#define NX_RX_MACRO_PATH_CFG2                    0x0Cu
#define NX_RX_MACRO_PATH_CFG3                    0x10u
#define NX_RX_MACRO_VOL_CTL                      0x14u
#define NX_RX_MACRO_MIX_CTL                      0x18u
#define NX_RX_MACRO_PATH_SEC7                    0x34u
#define NX_RX_MACRO_DSM_CTL                      0x40u

typedef struct {
    uint16_t offset;
    uint8_t mask;
    uint8_t value;
} NxRxMacroOp;

/* Top-level RX macro read-modify-write sequence for the HPHL/HPHR class-H path, in driver order. */
static const NxRxMacroOp nx_rx_macro_common_ops[] = {
    {NX_RX_MACRO_TOP_HPHL_COMP_LUT, 0x80u, 0x80u}, /* hphdelay_lutbypass: bypass delay LUT */
    {NX_RX_MACRO_TOP_HPHR_COMP_LUT, 0x80u, 0x80u},
    {NX_RX_MACRO_COMPANDER0_CTL7, 0x20u, 0x00u},   /* hph_pwr_mode LOHIFI clears the LUT selector */
    {NX_RX_MACRO_COMPANDER1_CTL7, 0x20u, 0x00u},
    {NX_RX_MACRO_CLSH_CRC, 0x01u, 0x01u},          /* class-H block clock */
    {NX_RX_MACRO_CLSH_K1_LSB, 0xFFu, 0xC0u},       /* 16 ohm headphone K1 */
    {NX_RX_MACRO_CLSH_K1_MSB, 0x0Fu, 0x00u},
    {NX_RX_MACRO_CLSH_HPH_VPA, 0x3Fu, 0x1Cu},
    {NX_RX_MACRO_CLSH_DECAY, 0x07u, 0x00u},
};

/* Per-interpolator (RX0/RX1) RX macro sequence; offsets are added to RX0_BASE + i * PATH_STRIDE. */
static const NxRxMacroOp nx_rx_macro_path_ops[] = {
    {NX_RX_MACRO_PATH_SEC7, 0x07u, 0x02u},         /* lpass_cdc_rx_macro_reg_init */
    {NX_RX_MACRO_PATH_CFG3, 0x03u, 0x03u},         /* droop for pcm_rate < 6 (48 kHz) */
    {NX_RX_MACRO_PATH_CTL, 0x0Fu, 0x04u},          /* 48 kHz */
    {NX_RX_MACRO_PATH_CTL, 0x10u, 0x10u},          /* main path PGA mute */
    {NX_RX_MACRO_PATH_CTL, 0x20u, 0x20u},          /* main path clock enable */
    {NX_RX_MACRO_PATH_CFG0, 0x08u, 0x08u},         /* look-ahead delay for CLSH_DSM_OUT */
    {NX_RX_MACRO_PATH_CFG0, 0x40u, 0x40u},         /* class-H path */
    {NX_RX_MACRO_PATH_CFG1, 0x01u, 0x01u},         /* DEM input CLSH_DSM_OUT */
    {NX_RX_MACRO_PATH_CFG2, 0x03u, 0x03u},         /* interpolator clock */
    {NX_RX_MACRO_VOL_CTL, 0xFFu, 0x00u},           /* 0 dB digital gain */
    {NX_RX_MACRO_DSM_CTL, 0x01u, 0x01u},
    {NX_RX_MACRO_MIX_CTL, 0x10u, 0x10u},           /* RX_MUTE also covers MIX_CTL */
};

static inline uint32_t nx_swr_pack(uint8_t data, uint8_t dev, uint8_t id, uint16_t reg) {
    return (uint32_t)reg | ((uint32_t)id << 16) | ((uint32_t)dev << 20) | ((uint32_t)data << 24);
}

/* SWRM_MCP_STATUS bit 0 is the active bank; SoundWire programs the other bank. */
static inline uint8_t nx_swr_inactive_bank(uint32_t mcp_status) {
    return (mcp_status & 1u) ? 0u : 1u;
}

/* 50 rows x 16 columns at 9.6 MHz bus / 4 kHz frame sync: ssp_period 6; idle 50 x 2: ssp_period 48. */
#define NX_SWR_FRAME_CTRL_ACTIVE  0x0005000Fu
#define NX_SWR_FRAME_CTRL_IDLE    0x002F0008u
static inline uint32_t nx_swr_frame_ctrl(bool enable) {
    return enable ? NX_SWR_FRAME_CTRL_ACTIVE : NX_SWR_FRAME_CTRL_IDLE;
}

/* Master data port control: enabled channel mask << 24 | offset2 << 16 | offset1 << 8 | SI[7:0]. */
static inline uint32_t nx_swr_master_port_ctrl(const NxWcdRxPort *p, bool enable) {
    return ((uint32_t)(enable ? p->master_ch_mask : 0u) << 24) |
           ((uint32_t)p->offset2 << 16) | ((uint32_t)p->offset1 << 8) |
           ((uint32_t)p->sample_interval & 0xffu);
}

static inline uint16_t nx_swr_pcm_port_reg(uint8_t master_port) {
    return (uint16_t)NX_SWR_DOUT_DP_PCM_PORT_CTRL(master_port);
}

/* Master port sequence in vendor swrm_copy_data_port_config order (only fields written by the vendor driver).
 * regs/values hold up to 8 entries.  Returns the number of 32-bit writes. */
static inline unsigned nx_swr_master_port_plan(const NxWcdRxPort *p, uint8_t bank, bool enable,
                                               uint16_t regs[8], uint32_t values[8]) {
    unsigned n = 0;
    regs[n] = (uint16_t)NX_SWR_DP_PORT_CTRL_BANK(p->master_port, bank);
    values[n++] = nx_swr_master_port_ctrl(p, enable);
    regs[n] = (uint16_t)NX_SWR_DP_SAMPLECTRL2_BANK(p->master_port, bank);
    values[n++] = (uint32_t)((p->sample_interval >> 8) & 0xffu);
    if (p->lane_ctrl != 0xffu) {
        regs[n] = (uint16_t)NX_SWR_DP_PORT_CTRL_2_BANK(p->master_port, bank);
        values[n++] = p->lane_ctrl;
    }
    if (p->word_length != 0xffu) {
        regs[n] = (uint16_t)NX_SWR_DP_BLOCK_CTRL_1(p->master_port);
        values[n++] = p->word_length;
    }
    if (p->block_group_count != 0xffu) {
        regs[n] = (uint16_t)NX_SWR_DP_BLOCK_CTRL2_BANK(p->master_port, bank);
        values[n++] = p->block_group_count;
    }
    regs[n] = (uint16_t)NX_SWR_DP_PORT_HCTRL_BANK(p->master_port, bank);
    values[n++] = (p->hstart != 0xffu && p->hstop != 0xffu) ? (((uint32_t)p->hstop << 4) | p->hstart) : 0xf0u;
    if (p->block_pack_mode != 0xffu) {
        regs[n] = (uint16_t)NX_SWR_DP_BLOCK_CTRL3_BANK(p->master_port, bank);
        values[n++] = p->block_pack_mode;
    }
    if (p->stream_type != 0u) {
        regs[n] = nx_swr_pcm_port_reg(p->master_port);
        values[n++] = enable ? 0x3u : 0x0u;
    }
    return n;
}

#endif /* NX729J_HEADPHONE_ROUTE_H */
