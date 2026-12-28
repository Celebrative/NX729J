/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * NX729J WCD938x headphone playback path (freestanding C).
 *
 * Register addresses are the vendor wcd938x-registers.h 16-bit CSR addresses
 * (base 0x3000 included).  Values and ordering follow the vendor audio-kernel:
 *   asoc/codecs/wcd938x/wcd938x.c
 *   asoc/codecs/wcd-clsh.c
 *   asoc/codecs/wcd938x/wcd938x-registers.h
 *   asoc/kalama-port-config.h / soc/swr-mstr-ctrl.c / soc/swr-slave-registers.h
 */

#include "Nx729jWcd938x.h"

/* WCD938x registers (values equal the macros in wcd938x-registers.h). */
#define WCD938X_ANA_BIAS 0x3001u
#define WCD938X_ANA_RX_SUPPLIES 0x3008u
#define WCD938X_ANA_HPH 0x3009u

#define WCD938X_BIAS_VBG_FINE_ADJ 0x3029u
#define WCD938X_MICB1_TEST_CTL_1 0x306bu
#define WCD938X_MICB2_TEST_CTL_1 0x306eu
#define WCD938X_MICB3_TEST_CTL_1 0x3071u
#define WCD938X_MICB4_TEST_CTL_1 0x3074u
#define WCD938X_TX_3_4_TEST_BLK_EN2 0x308fu
#define WCD938X_CLASSH_MODE_2 0x3098u
#define WCD938X_CLASSH_MODE_3 0x3099u
#define WCD938X_FLYBACK_VNEG_CTRL_1 0x30a5u
#define WCD938X_FLYBACK_VNEG_CTRL_4 0x30a8u
#define WCD938X_FLYBACK_VNEGDAC_CTRL_2 0x30afu
#define WCD938X_RX_BIAS_HPH_LOWPOWER 0x30bfu
#define WCD938X_RX_BIAS_FLYB_BUFF 0x30c7u
#define WCD938X_HPH_PA_CTL1 0x30d1u
#define WCD938X_HPH_L_EN 0x30d3u
#define WCD938X_HPH_R_EN 0x30d6u
#define WCD938X_HPH_RDAC_CLK_CTL1 0x30d9u
#define WCD938X_HPH_REFBUFF_UHQA_CTL 0x30ddu
#define WCD938X_HPH_REFBUFF_LP_CTL 0x30deu
#define WCD938X_HPH_SURGE_HPHLR_SURGE_EN 0x30e2u

#define WCD938X_SLEEP_CTL 0x3103u
#define WCD938X_AUX_AUXPA 0x3128u
#define WCD938X_LDORXTX_CONFIG 0x312au
#define WCD938X_HPH_NEW_INT_RDAC_GAIN_CTL 0x3132u
#define WCD938X_HPH_NEW_INT_RDAC_HD2_CTL_L 0x3133u
#define WCD938X_HPH_NEW_INT_RDAC_HD2_CTL_R 0x3136u
#define WCD938X_HPH_NEW_INT_PA_MISC2 0x3138u
#define WCD938X_HPH_NEW_INT_HPH_TIMER1 0x313au
#define WCD938X_HPH_NEW_INT_RDAC_HD2_CTL_L_NEW 0x3140u
#define WCD938X_HPH_NEW_INT_RDAC_HD2_CTL_R_NEW 0x3141u

#define WCD938X_TX_COM_NEW_INT_TXFE_ICTRL_STG2MAIN_ULP 0x31dfu
#define WCD938X_TX_COM_NEW_INT_TXFE_ICTRL_STG2CASC_ULP 0x31e1u

#define WCD938X_DIGITAL_CDC_ANA_CLK_CTL 0x3408u
#define WCD938X_DIGITAL_CDC_DIG_CLK_CTL 0x3409u
#define WCD938X_DIGITAL_CDC_RX0_CTL 0x340du
#define WCD938X_DIGITAL_CDC_RX1_CTL 0x340eu
#define WCD938X_DIGITAL_CDC_RX2_CTL 0x340fu
#define WCD938X_DIGITAL_CDC_COMP_CTL_0 0x3414u
#define WCD938X_DIGITAL_CDC_HPH_GAIN_CTL 0x344eu
#define WCD938X_DIGITAL_CDC_DMIC_CTL 0x345bu
#define WCD938X_DIGITAL_PDM_WD_CTL0 0x3465u
#define WCD938X_DIGITAL_PDM_WD_CTL1 0x3466u
#define WCD938X_DIGITAL_EFUSE_REG_30 0x34ceu
#define WCD938X_DIGITAL_TX_REQ_FB_CTL_0 0x34d0u
#define WCD938X_DIGITAL_TX_REQ_FB_CTL_1 0x34d1u
#define WCD938X_DIGITAL_TX_REQ_FB_CTL_2 0x34d2u
#define WCD938X_DIGITAL_TX_REQ_FB_CTL_3 0x34d3u
#define WCD938X_DIGITAL_TX_REQ_FB_CTL_4 0x34d4u

/* Slave SoundWire data-port register offsets (swr-slave-registers.h).  The
 * port index n is zero-based: reg = base + 0x100 * n. */
#define SWRS_DP_PORT_CONTROL 0x102u
#define SWRS_DP_BLOCK_CONTROL_1 0x103u
#define SWRS_DP_PREPARE_CONTROL 0x105u
#define SWRS_DP_CHANNEL_ENABLE_BANK 0x120u
#define SWRS_DP_BLOCK_CONTROL_2_BANK 0x121u
#define SWRS_DP_SAMPLE_CONTROL_1_BANK 0x122u
#define SWRS_DP_SAMPLE_CONTROL_2_BANK 0x123u
#define SWRS_DP_OFFSET_CONTROL_1_BANK 0x124u
#define SWRS_DP_OFFSET_CONTROL_2_BANK 0x125u
#define SWRS_DP_HCONTROL_BANK 0x126u
#define SWRS_DP_BLOCK_CONTROL_3_BANK 0x127u
#define SWRS_DP_LANE_CONTROL_BANK 0x128u

/* Invalid parameter marker in vendor port tables (swr-mstr-ctrl.c). */
#define NX_SWR_INVALID_PARAM 0xffu

/* Vendor kalama rx_frame_params_default[SWR_UC0] plus the NX729J
 * qcom,rx_swr_ch_map / rx_swr_master qcom,swr-port-mapping values. */
const NxWcdRxPort nx_wcd938x_rx_ports[NX_WCD938X_RX_PORT_COUNT] = {
    {
        .slave_port = NX_WCD938X_RX_HPH_SLAVE_PORT,
        .slave_ch_mask = NX_WCD938X_RX_HPH_SLAVE_CH_MASK,
        .master_port = NX_WCD938X_RX_HPH_MASTER_PORT,
        .master_ch_mask = NX_WCD938X_RX_HPH_MASTER_CH_MASK,
        .sample_interval = 3u,
        .offset1 = 0u,
        .offset2 = 0u,
        .hstart = NX_SWR_INVALID_PARAM,
        .hstop = NX_SWR_INVALID_PARAM,
        .word_length = 1u,
        .block_pack_mode = NX_SWR_INVALID_PARAM,
        .block_group_count = NX_SWR_INVALID_PARAM,
        .lane_ctrl = 1u,
        .direction = 0u,
        .stream_type = 0u, /* vendor SWR_PDM for HPH/EAR */
    },
    {
        .slave_port = NX_WCD938X_RX_CLSH_SLAVE_PORT,
        .slave_ch_mask = NX_WCD938X_RX_CLSH_SLAVE_CH_MASK,
        .master_port = NX_WCD938X_RX_CLSH_MASTER_PORT,
        .master_ch_mask = NX_WCD938X_RX_CLSH_MASTER_CH_MASK,
        .sample_interval = 63u,
        .offset1 = 0u,
        .offset2 = 0u,
        .hstart = 3u,
        .hstop = 6u,
        .word_length = 7u,
        .block_pack_mode = 0u,
        .block_group_count = NX_SWR_INVALID_PARAM,
        .lane_ctrl = 0u,
        .direction = 0u,
        .stream_type = 2u, /* vendor SWR_PDM_32 for HPH_CLH */
    },
};

static void set_stage(NxWcdStage *stage, NxWcdStage value)
{
    if (stage)
        *stage = value;
}

static int ops_valid(const NxWcdOps *ops)
{
    return ops && ops->write && ops->read && ops->delay_us;
}

static int wcd_write(const NxWcdOps *ops, uint16_t reg, uint8_t value,
                     NxWcdStage *stage, NxWcdStage step)
{
    set_stage(stage, step);
    if (ops->write(ops->ctx, reg, value) != 0)
        return NX_WCD_ERR_IO;
    return NX_WCD_OK;
}

static int wcd_read(const NxWcdOps *ops, uint16_t reg, uint8_t *value,
                    NxWcdStage *stage, NxWcdStage step)
{
    set_stage(stage, step);
    *value = 0u;
    if (ops->read(ops->ctx, reg, value) != 0)
        return NX_WCD_ERR_IO;
    return NX_WCD_OK;
}

static int wcd_update(const NxWcdOps *ops, uint16_t reg, uint8_t mask,
                      uint8_t value, NxWcdStage *stage, NxWcdStage step)
{
    uint8_t old = 0u;
    int rc;

    rc = wcd_read(ops, reg, &old, stage, step);
    if (rc != NX_WCD_OK)
        return rc;
    return wcd_write(ops, reg, (uint8_t)((old & (uint8_t)~mask) | (value & mask)),
                     stage, step);
}

static int wcd_delay(const NxWcdOps *ops, uint32_t us,
                     NxWcdStage *stage, NxWcdStage step)
{
    set_stage(stage, step);
    ops->delay_us(ops->ctx, us);
    return NX_WCD_OK;
}

static int wcd_sleep(const NxWcdOps *ops, uint32_t us,
                     NxWcdStage *stage, NxWcdStage step)
{
    return wcd_delay(ops, us, stage, step);
}

int nx_wcd938x_init_ex(const NxWcdOps *ops, NxWcdStage *stage)
{
    uint8_t efuse = 0u;
    int rc;

    set_stage(stage, NX_WCD_STAGE_NONE);
    if (!ops_valid(ops)) {
        set_stage(stage, NX_WCD_STAGE_NONE);
        return NX_WCD_ERR_ARGUMENT;
    }

    /* wcd938x_init_reg() lines 239-245: SLEEP_CTL wake sequence. */
    rc = wcd_update(ops, WCD938X_SLEEP_CTL, 0x0eu, 0x0eu,
                    stage, NX_WCD_STAGE_INIT_SLEEP_CTL);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_SLEEP_CTL, 0x80u, 0x80u,
                    stage, NX_WCD_STAGE_INIT_SLEEP_CTL);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_sleep(ops, 1000u, stage, NX_WCD_STAGE_INIT_DELAYS);
    rc = wcd_update(ops, WCD938X_SLEEP_CTL, 0x40u, 0x40u,
                    stage, NX_WCD_STAGE_INIT_SLEEP_CTL);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_sleep(ops, 1000u, stage, NX_WCD_STAGE_INIT_DELAYS);

    rc = wcd_update(ops, WCD938X_LDORXTX_CONFIG, 0x10u, 0x00u,
                    stage, NX_WCD_STAGE_INIT_LDORXTX);
    if (rc != NX_WCD_OK)
        return rc;

    /* Bias/reference startup (wcd938x.c lines 248-257). */
    rc = wcd_update(ops, WCD938X_BIAS_VBG_FINE_ADJ, 0xf0u, 0x80u,
                    stage, NX_WCD_STAGE_INIT_BIAS);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_BIAS, 0x80u, 0x80u,
                    stage, NX_WCD_STAGE_INIT_BIAS);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_BIAS, 0x40u, 0x40u,
                    stage, NX_WCD_STAGE_INIT_BIAS);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_sleep(ops, 10000u, stage, NX_WCD_STAGE_INIT_DELAYS);
    rc = wcd_update(ops, WCD938X_ANA_BIAS, 0x40u, 0x00u,
                    stage, NX_WCD_STAGE_INIT_BIAS);
    if (rc != NX_WCD_OK)
        return rc;

    rc = wcd_update(ops, WCD938X_HPH_NEW_INT_RDAC_GAIN_CTL, 0xf0u, 0x00u,
                    stage, NX_WCD_STAGE_INIT_RDAC_TRIM);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_NEW_INT_RDAC_HD2_CTL_L_NEW, 0x1fu, 0x15u,
                    stage, NX_WCD_STAGE_INIT_RDAC_TRIM);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_NEW_INT_RDAC_HD2_CTL_R_NEW, 0x1fu, 0x15u,
                    stage, NX_WCD_STAGE_INIT_RDAC_TRIM);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_REFBUFF_UHQA_CTL, 0xc0u, 0x80u,
                    stage, NX_WCD_STAGE_INIT_RDAC_TRIM);
    if (rc != NX_WCD_OK)
        return rc;

    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_DMIC_CTL, 0x02u, 0x02u,
                    stage, NX_WCD_STAGE_INIT_TXFE);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_TX_COM_NEW_INT_TXFE_ICTRL_STG2CASC_ULP,
                    0xffu, 0x14u, stage, NX_WCD_STAGE_INIT_TXFE);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_TX_COM_NEW_INT_TXFE_ICTRL_STG2MAIN_ULP,
                    0x1fu, 0x08u, stage, NX_WCD_STAGE_INIT_TXFE);
    if (rc != NX_WCD_OK)
        return rc;

    rc = wcd_update(ops, WCD938X_DIGITAL_TX_REQ_FB_CTL_0, 0xffu, 0x55u,
                    stage, NX_WCD_STAGE_INIT_TXFE);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_TX_REQ_FB_CTL_1, 0xffu, 0x44u,
                    stage, NX_WCD_STAGE_INIT_TXFE);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_TX_REQ_FB_CTL_2, 0xffu, 0x11u,
                    stage, NX_WCD_STAGE_INIT_TXFE);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_TX_REQ_FB_CTL_3, 0xffu, 0x00u,
                    stage, NX_WCD_STAGE_INIT_TXFE);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_TX_REQ_FB_CTL_4, 0xffu, 0x00u,
                    stage, NX_WCD_STAGE_INIT_TXFE);
    if (rc != NX_WCD_OK)
        return rc;

    rc = wcd_update(ops, WCD938X_MICB1_TEST_CTL_1, 0xe0u, 0xe0u,
                    stage, NX_WCD_STAGE_INIT_MICB_TEST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_MICB2_TEST_CTL_1, 0xe0u, 0xe0u,
                    stage, NX_WCD_STAGE_INIT_MICB_TEST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_MICB3_TEST_CTL_1, 0xe0u, 0xe0u,
                    stage, NX_WCD_STAGE_INIT_MICB_TEST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_MICB4_TEST_CTL_1, 0xe0u, 0xe0u,
                    stage, NX_WCD_STAGE_INIT_MICB_TEST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_TX_3_4_TEST_BLK_EN2, 0x01u, 0x00u,
                    stage, NX_WCD_STAGE_INIT_MICB_TEST);
    if (rc != NX_WCD_OK)
        return rc;

    /* SLEEP_CTL 0x0e uses bits 2:0 of DIGITAL_EFUSE_REG_30 (vendor read). */
    rc = wcd_read(ops, WCD938X_DIGITAL_EFUSE_REG_30, &efuse,
                  stage, NX_WCD_STAGE_INIT_EFUSE_READ);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_SLEEP_CTL, 0x0eu,
                    (uint8_t)((efuse & 0x07u) << 1),
                    stage, NX_WCD_STAGE_INIT_SLEEP_EFUSE);
    if (rc != NX_WCD_OK)
        return rc;

    rc = wcd_update(ops, WCD938X_HPH_SURGE_HPHLR_SURGE_EN, 0xc0u, 0xc0u,
                    stage, NX_WCD_STAGE_INIT_SURGE);
    if (rc != NX_WCD_OK)
        return rc;

    set_stage(stage, NX_WCD_STAGE_DONE);
    return NX_WCD_OK;
}

int nx_wcd938x_init(const NxWcdOps *ops)
{
    return nx_wcd938x_init_ex(ops, (NxWcdStage *)0);
}

/* Class-H/Class-AB HPHL enable (wcd-clsh.c wcd_clsh_state_hph_l,
 * CLS_AB_LOHIFI) as run from wcd938x_codec_enable_hphl_pa(
 * SND_SOC_DAPM_PRE_PMU).  Class-AB LOHIFI is the upstream alsa-ucm-conf
 * wcd938x HeadphoneABEnableSeq mode for WCD938x systems whose Class-H
 * switching regulator causes headphone noise/hiss; WCD9380 exposes
 * CLS_AB_LOHIFI (it rejects CLS_H_HIFI / CLS_AB_HIFI in the vendor driver).
 * Vendor differences from CLS_H_LOHIFI mirrored here:
 *   - wcd_clsh_buck_ctrl(CLS_AB_LOHIFI) does not clear CLASSH_MODE_3 bit 1;
 *   - HPHL/HPHR PA PRE/POST skip the LOHIFI-only HPH_REFBUFF_LP_CTL writes
 *     and POST_PMU sets ANA_RX_SUPPLIES bit 1 (Class-AB regulator mode).
 * No register writes are performed by the HPH_ST branch of the state machine
 * for the second (HPHR) channel. */
static int class_h_hph_enable(const NxWcdOps *ops, NxWcdStage *stage)
{
    const NxWcdStage s = NX_WCD_STAGE_HP_CLASS_H;
    int rc;

    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x02u, 0x00u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x04u, 0x04u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_FLYBACK_VNEG_CTRL_4, 0xf0u, 0x80u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;

    /* wcd_clsh_force_iq_ctl(mode = CLS_H_HIFI, enable = true). */
    rc = wcd_update(ops, WCD938X_FLYBACK_VNEGDAC_CTRL_2, 0xe0u, 0xa0u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 100u, stage, s);
    rc = wcd_update(ops, WCD938X_CLASSH_MODE_3, 0x02u, 0x02u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_CLASSH_MODE_2, 0xffu, 0x1cu, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    /* wcd_clsh_force_iq_ctl(CLS_H_LOHIFI, enable = true). */
    rc = wcd_update(ops, WCD938X_HPH_NEW_INT_PA_MISC2, 0x20u, 0x20u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_RX_BIAS_HPH_LOWPOWER, 0xf0u, 0xc0u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_PA_CTL1, 0x0eu, 0x02u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;

    /* wcd_clsh_flyback_ctrl(enable = true). */
    rc = wcd_update(ops, WCD938X_FLYBACK_VNEG_CTRL_1, 0xe0u, 0xe0u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x40u, 0x40u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 100u, stage, s);
    rc = wcd_update(ops, WCD938X_FLYBACK_VNEGDAC_CTRL_2, 0xe0u, 0xe0u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 500u, stage, s);

    /* wcd_clsh_set_flyback_current(). */
    rc = wcd_update(ops, WCD938X_RX_BIAS_FLYB_BUFF, 0x0fu, 0x0au, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_RX_BIAS_FLYB_BUFF, 0xf0u, 0xa0u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 100u, stage, s);

    /* wcd_clsh_set_buck_mode(CLS_H_HIFI), then buck enable. */
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x08u, 0x08u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x80u, 0x80u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 500u, stage, s);
    /* CLS_AB_LOHIFI skips the vendor CLASSH_MODE_3 bit 1 clear. */
    rc = wcd_update(ops, WCD938X_CLASSH_MODE_2, 0xffu, 0x3au, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 500u, stage, s);

    /* wcd_clsh_set_hph_mode(CLS_AB_LOHIFI): ANA_HPH[3:2] = 0x04. */
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x0cu, 0x04u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;

    return NX_WCD_OK;
}

/* Class-H teardown (wcd_clsh_state_hph_l/r with is_enable = false,
 * mode = CLS_H_NORMAL). */
static int class_h_hph_disable(const NxWcdOps *ops, NxWcdStage *stage)
{
    const NxWcdStage s = NX_WCD_STAGE_DISABLE_CLASS_H;
    int rc;

    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x0cu, 0x00u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;

    rc = wcd_update(ops, WCD938X_FLYBACK_VNEG_CTRL_1, 0xe0u, 0xe0u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x40u, 0x00u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 100u, stage, s);
    rc = wcd_update(ops, WCD938X_FLYBACK_VNEGDAC_CTRL_2, 0xe0u, 0xe0u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 500u, stage, s);

    /* wcd_clsh_buck_ctrl(disable): mode passed is CLS_H_NORMAL, so the
     * CLASSH_MODE_3 clear is not executed by the vendor state machine. */
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x80u, 0x00u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 500u, stage, s);
    rc = wcd_update(ops, WCD938X_CLASSH_MODE_2, 0xffu, 0x3au, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 500u, stage, s);

    /* wcd_clsh_force_iq_ctl(enable = false). */
    rc = wcd_update(ops, WCD938X_HPH_NEW_INT_PA_MISC2, 0x20u, 0x00u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_RX_BIAS_HPH_LOWPOWER, 0xf0u, 0x80u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_PA_CTL1, 0x0eu, 0x06u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;

    /* wcd_clsh_set_flyback_mode(CLS_H_NORMAL), set_buck_mode(CLS_H_NORMAL). */
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x04u, 0x00u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_FLYBACK_VNEG_CTRL_4, 0xf0u, 0x70u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x08u, 0x00u, stage, s);
    if (rc != NX_WCD_OK)
        return rc;

    return NX_WCD_OK;
}

int nx_wcd938x_hp_enable_ex(const NxWcdOps *ops, uint32_t rate,
                            unsigned channels, NxWcdStage *stage)
{
    int rc;

    set_stage(stage, NX_WCD_STAGE_NONE);
    if (!ops_valid(ops))
        return NX_WCD_ERR_ARGUMENT;

    set_stage(stage, NX_WCD_STAGE_HP_VALIDATE);
    if (rate != NX_WCD938X_SUPPORTED_RATE ||
        channels != NX_WCD938X_SUPPORTED_CHANNELS) {
        return NX_WCD_ERR_UNSUPPORTED;
    }

    /* RDAC1 PRE_PMU + wcd938x_rx_clk_enable() (first RX DAC). */
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_ANA_CLK_CTL, 0x01u, 0x01u,
                    stage, NX_WCD_STAGE_HP_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x01u, 0x01u,
                    stage, NX_WCD_STAGE_HP_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_RX0_CTL, 0x40u, 0x00u,
                    stage, NX_WCD_STAGE_HP_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_RX1_CTL, 0x40u, 0x00u,
                    stage, NX_WCD_STAGE_HP_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_RX2_CTL, 0x40u, 0x00u,
                    stage, NX_WCD_STAGE_HP_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_ANA_CLK_CTL, 0x02u, 0x02u,
                    stage, NX_WCD_STAGE_HP_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_AUX_AUXPA, 0x10u, 0x10u,
                    stage, NX_WCD_STAGE_HP_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;

    /* RDAC1 PRE_PMU (left DAC). */
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_DIG_CLK_CTL, 0x01u, 0x01u,
                    stage, NX_WCD_STAGE_HP_RDAC_PRE);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_HPH_GAIN_CTL, 0x04u, 0x04u,
                    stage, NX_WCD_STAGE_HP_RDAC_PRE);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_RDAC_CLK_CTL1, 0x80u, 0x00u,
                    stage, NX_WCD_STAGE_HP_RDAC_PRE);
    if (rc != NX_WCD_OK)
        return rc;

    /* RDAC1 POST_PMU, comp1_enable = false. */
    rc = wcd_update(ops, WCD938X_HPH_NEW_INT_RDAC_HD2_CTL_L, 0x0fu, 0x02u,
                    stage, NX_WCD_STAGE_HP_RDAC_POST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_COMP_CTL_0, 0x02u, 0x00u,
                    stage, NX_WCD_STAGE_HP_RDAC_POST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_L_EN, 0x20u, 0x20u,
                    stage, NX_WCD_STAGE_HP_RDAC_POST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_L_EN, 0x1fu,
                    (uint8_t)NX_WCD938X_DEFAULT_HP_VOLUME,
                    stage, NX_WCD_STAGE_HP_RDAC_POST_VOLUME);
    if (rc != NX_WCD_OK)
        return rc;

    /* RDAC2 PRE_PMU (right DAC; rx_clk_enable is already counted). */
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_DIG_CLK_CTL, 0x02u, 0x02u,
                    stage, NX_WCD_STAGE_HP_RDAC_PRE);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_HPH_GAIN_CTL, 0x08u, 0x08u,
                    stage, NX_WCD_STAGE_HP_RDAC_PRE);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_RDAC_CLK_CTL1, 0x80u, 0x00u,
                    stage, NX_WCD_STAGE_HP_RDAC_PRE);
    if (rc != NX_WCD_OK)
        return rc;

    /* RDAC2 POST_PMU, comp2_enable = false. */
    rc = wcd_update(ops, WCD938X_HPH_NEW_INT_RDAC_HD2_CTL_R, 0x0fu, 0x02u,
                    stage, NX_WCD_STAGE_HP_RDAC_POST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_COMP_CTL_0, 0x01u, 0x00u,
                    stage, NX_WCD_STAGE_HP_RDAC_POST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_R_EN, 0x20u, 0x20u,
                    stage, NX_WCD_STAGE_HP_RDAC_POST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_R_EN, 0x1fu,
                    (uint8_t)NX_WCD938X_DEFAULT_HP_VOLUME,
                    stage, NX_WCD_STAGE_HP_RDAC_POST_VOLUME);
    if (rc != NX_WCD_OK)
        return rc;

    /* HPHL PGA PRE_PMU: vendor calls swr_slvdev_datapath_control(true),
     * then runs the class-H state machine for HPHL and enables the PA. */
    set_stage(stage, NX_WCD_STAGE_HP_LEFT_DATAPATH);
    if (ops->rx_datapath_enable) {
        if (ops->rx_datapath_enable(ops->ctx) != 0)
            return NX_WCD_ERR_IO;
    }

    rc = class_h_hph_enable(ops, stage);
    if (rc != NX_WCD_OK)
        return rc;

    const NxWcdStage lpre = NX_WCD_STAGE_HP_LEFT_PA_PRE;
    /* HPHL PGA PRE_PMU (wcd938x_codec_enable_hphl_pa): temporary
     * wcd_clsh_set_hph_mode(CLS_H_HIFI), ANA_HPH bit 5, then CLS_AB_LOHIFI.
     * CLS_AB_LOHIFI skips the LOHIFI-only HPH_REFBUFF_LP_CTL bit. */
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x0cu, 0x08u, stage, lpre);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x20u, 0x20u, stage, lpre);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x0cu, 0x04u, stage, lpre);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 100u, stage, lpre);
    rc = wcd_update(ops, WCD938X_DIGITAL_PDM_WD_CTL0, 0x07u, 0x03u, stage, lpre);
    if (rc != NX_WCD_OK)
        return rc;

    /* HPHR PGA PRE_PMU: state HPHL -> HPH_ST has no class-H register
     * writes in wcd_clsh_state_hph_st; only PA enable and PDM watchdog.
     * Both PGA widgets share ANA_HPH as their DAPM register, so ASoC DAPM
     * runs both PRE_PMUs before committing ANA_HPH bits 7:6 together. */
    const NxWcdStage rpre = NX_WCD_STAGE_HP_RIGHT_PA_PRE;
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x0cu, 0x08u, stage, rpre);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x10u, 0x10u, stage, rpre);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x0cu, 0x04u, stage, rpre);
    if (rc != NX_WCD_OK)
        return rc;
    wcd_delay(ops, 100u, stage, rpre);
    rc = wcd_update(ops, WCD938X_DIGITAL_PDM_WD_CTL1, 0x07u, 0x03u, stage, rpre);
    if (rc != NX_WCD_OK)
        return rc;
    /* DAPM widget core commit for "HPHL PGA" (bit 7) and "HPHR PGA" (bit 6). */
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0xc0u, 0xc0u, stage, rpre);
    if (rc != NX_WCD_OK)
        return rc;

    /* HPHL PGA POST_PMU: the shared HPH_PA_DELAY bit makes only this POST
     * sleep and clear REFBUFF; CLS_AB_LOHIFI skips REFBUFF and selects the
     * Class-AB regulator mode (ANA_RX_SUPPLIES bit 1). */
    wcd_sleep(ops, 20000u, stage, NX_WCD_STAGE_HP_LEFT_PA_POST);
    rc = wcd_update(ops, WCD938X_HPH_NEW_INT_HPH_TIMER1, 0x02u, 0x02u,
                    stage, NX_WCD_STAGE_HP_LEFT_PA_POST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x02u, 0x02u,
                    stage, NX_WCD_STAGE_HP_LEFT_PA_POST);
    if (rc != NX_WCD_OK)
        return rc;

    /* HPHR PGA POST_PMU: HPH_PA_DELAY was already cleared by HPHL POST;
     * vendor still writes HPH_TIMER1 and the Class-AB regulator mode bit. */
    rc = wcd_update(ops, WCD938X_HPH_NEW_INT_HPH_TIMER1, 0x02u, 0x02u,
                    stage, NX_WCD_STAGE_HP_RIGHT_PA_POST);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x02u, 0x02u,
                    stage, NX_WCD_STAGE_HP_RIGHT_PA_POST);
    if (rc != NX_WCD_OK)
        return rc;

    set_stage(stage, NX_WCD_STAGE_DONE);
    return NX_WCD_OK;
}

int nx_wcd938x_hp_enable(const NxWcdOps *ops, uint32_t rate, unsigned channels)
{
    return nx_wcd938x_hp_enable_ex(ops, rate, channels, (NxWcdStage *)0);
}

int nx_wcd938x_hp_disable_ex(const NxWcdOps *ops, NxWcdStage *stage)
{
    int rc;

    set_stage(stage, NX_WCD_STAGE_NONE);
    if (!ops_valid(ops))
        return NX_WCD_ERR_ARGUMENT;

    /* Power down HPHR first, then HPHL (reverse of enable order).  The
     * vendor HPH_ST -> HPH_L transition has no register writes; the final
     * HPH_L -> IDLE transition runs class-H teardown. */
    const NxWcdStage rpre = NX_WCD_STAGE_DISABLE_RIGHT_PA_PRE;
    wcd_sleep(ops, 20000u, stage, rpre);
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x40u, 0x00u, stage, rpre);
    if (rc != NX_WCD_OK)
        return rc;

    const NxWcdStage rpost = NX_WCD_STAGE_DISABLE_RIGHT_PA_POST;
    wcd_sleep(ops, 20000u, stage, rpost);
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x10u, 0x00u, stage, rpost);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_PDM_WD_CTL1, 0x07u, 0x00u, stage, rpost);
    if (rc != NX_WCD_OK)
        return rc;

    const NxWcdStage lpre = NX_WCD_STAGE_DISABLE_LEFT_PA_PRE;
    wcd_sleep(ops, 20000u, stage, lpre);
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x80u, 0x00u, stage, lpre);
    if (rc != NX_WCD_OK)
        return rc;

    const NxWcdStage lpost = NX_WCD_STAGE_DISABLE_LEFT_PA_POST;
    wcd_sleep(ops, 21000u, stage, lpost);
    rc = wcd_update(ops, WCD938X_ANA_HPH, 0x20u, 0x00u, stage, lpost);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_PDM_WD_CTL0, 0x07u, 0x00u, stage, lpost);
    if (rc != NX_WCD_OK)
        return rc;

    rc = class_h_hph_disable(ops, stage);
    if (rc != NX_WCD_OK)
        return rc;

    /* Vendor hphl and hphr DAC POST_PMD handlers both update
     * HPH_NEW_INT_RDAC_HD2_CTL_R (0x0f = 0x01); mirrored here. */
    rc = wcd_update(ops, WCD938X_HPH_NEW_INT_RDAC_HD2_CTL_R, 0x0fu, 0x01u,
                    stage, NX_WCD_STAGE_DISABLE_RDAC);
    if (rc != NX_WCD_OK)
        return rc;

    /* wcd938x_enable_rx2 / rx1 POST_PMD: DIGITAL_CDC_DIG_CLK_CTL bits 1/0
     * cleared, then wcd938x_rx_clk_disable() on the last RX branch. */
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_DIG_CLK_CTL, 0x02u, 0x00u,
                    stage, NX_WCD_STAGE_DISABLE_RDAC);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_DIG_CLK_CTL, 0x01u, 0x00u,
                    stage, NX_WCD_STAGE_DISABLE_RDAC);
    if (rc != NX_WCD_OK)
        return rc;

    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x40u, 0x00u,
                    stage, NX_WCD_STAGE_DISABLE_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x80u, 0x00u,
                    stage, NX_WCD_STAGE_DISABLE_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_ANA_RX_SUPPLIES, 0x01u, 0x00u,
                    stage, NX_WCD_STAGE_DISABLE_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_ANA_CLK_CTL, 0x02u, 0x00u,
                    stage, NX_WCD_STAGE_DISABLE_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_DIGITAL_CDC_ANA_CLK_CTL, 0x01u, 0x00u,
                    stage, NX_WCD_STAGE_DISABLE_RX_CLOCK);
    if (rc != NX_WCD_OK)
        return rc;

    /* wcd938x_enable_clsh() POST_PMD -> swr_slvdev_datapath_control(false). */
    set_stage(stage, NX_WCD_STAGE_DISABLE_DATAPATH);
    if (ops->rx_datapath_disable) {
        if (ops->rx_datapath_disable(ops->ctx) != 0)
            return NX_WCD_ERR_IO;
    }

    set_stage(stage, NX_WCD_STAGE_DONE);
    return NX_WCD_OK;
}

int nx_wcd938x_hp_disable(const NxWcdOps *ops)
{
    return nx_wcd938x_hp_disable_ex(ops, (NxWcdStage *)0);
}

int nx_wcd938x_set_hp_volume(const NxWcdOps *ops, uint8_t left, uint8_t right)
{
    int rc;

    if (!ops_valid(ops) || left > NX_WCD938X_MAX_HP_VOLUME ||
        right > NX_WCD938X_MAX_HP_VOLUME)
        return NX_WCD_ERR_ARGUMENT;
    rc = wcd_update(ops, WCD938X_HPH_L_EN, 0x1fu, left,
                    (NxWcdStage *)0, NX_WCD_STAGE_HP_RDAC_POST_VOLUME);
    if (rc != NX_WCD_OK)
        return rc;
    rc = wcd_update(ops, WCD938X_HPH_R_EN, 0x1fu, right,
                    (NxWcdStage *)0, NX_WCD_STAGE_HP_RDAC_POST_VOLUME);
    return rc;
}

static int port_write(NxWcdPortWrite write, void *ctx, uint16_t reg,
                      uint8_t value, NxWcdStage *stage, NxWcdStage step)
{
    set_stage(stage, step);
    if (write(ctx, reg, value) != 0)
        return NX_WCD_ERR_IO;
    return NX_WCD_OK;
}

static int port_valid(const NxWcdRxPort *port, NxWcdPortWrite write)
{
    if (!port || !write || port->slave_port > 0x0fu)
        return 0;
    if ((port->hstart == NX_SWR_INVALID_PARAM) !=
        (port->hstop == NX_SWR_INVALID_PARAM))
        return 0;
    if (port->hstart != NX_SWR_INVALID_PARAM &&
        (port->hstart > 0x0fu || port->hstop > 0x0fu))
        return 0;
    return 1;
}

int nx_wcd938x_rx_slave_port_enable(const NxWcdRxPort *port,
                                    NxWcdPortWrite write, void *ctx,
                                    NxWcdStage *stage)
{
    static const uint8_t banks[2] = {0x00u, 0x10u};
    uint16_t base;
    unsigned i;
    int rc;

    set_stage(stage, NX_WCD_STAGE_NONE);
    if (!port_valid(port, write) || port->slave_ch_mask == 0u)
        return NX_WCD_ERR_ARGUMENT;

    base = (uint16_t)(0x100u * port->slave_port);

    /* Per-bank fields from swrm_copy_data_port_config().  Invalid (0xff)
     * fields are not written, matching the vendor master driver. */
    for (i = 0; i < 2u; ++i) {
        const uint16_t bank = (uint16_t)(base + banks[i]);
        const NxWcdStage s = NX_WCD_STAGE_PORT_CONFIG;

        rc = port_write(write, ctx,
                        (uint16_t)(bank + SWRS_DP_SAMPLE_CONTROL_1_BANK),
                        (uint8_t)(port->sample_interval & 0xffu), stage, s);
        if (rc != NX_WCD_OK)
            return rc;
        if (port->sample_interval > 0xffu) {
            rc = port_write(write, ctx,
                            (uint16_t)(bank + SWRS_DP_SAMPLE_CONTROL_2_BANK),
                            (uint8_t)((port->sample_interval >> 8) & 0xffu),
                            stage, s);
            if (rc != NX_WCD_OK)
                return rc;
        }
        rc = port_write(write, ctx,
                        (uint16_t)(bank + SWRS_DP_OFFSET_CONTROL_1_BANK),
                        port->offset1, stage, s);
        if (rc != NX_WCD_OK)
            return rc;
        rc = port_write(write, ctx,
                        (uint16_t)(bank + SWRS_DP_OFFSET_CONTROL_2_BANK),
                        port->offset2, stage, s);
        if (rc != NX_WCD_OK)
            return rc;
        if (port->hstart != NX_SWR_INVALID_PARAM) {
            /* Slave register packs hstart in the high nibble (vendor). */
            const uint8_t hparams =
                (uint8_t)((port->hstart << 4) | port->hstop);
            rc = port_write(write, ctx,
                            (uint16_t)(bank + SWRS_DP_HCONTROL_BANK),
                            hparams, stage, s);
            if (rc != NX_WCD_OK)
                return rc;
        }
        if (port->block_group_count != NX_SWR_INVALID_PARAM) {
            rc = port_write(write, ctx,
                            (uint16_t)(bank + SWRS_DP_BLOCK_CONTROL_2_BANK),
                            port->block_group_count, stage, s);
            if (rc != NX_WCD_OK)
                return rc;
        }
        if (port->block_pack_mode != NX_SWR_INVALID_PARAM) {
            rc = port_write(write, ctx,
                            (uint16_t)(bank + SWRS_DP_BLOCK_CONTROL_3_BANK),
                            port->block_pack_mode, stage, s);
            if (rc != NX_WCD_OK)
                return rc;
        }
        if (port->lane_ctrl != NX_SWR_INVALID_PARAM) {
            rc = port_write(write, ctx,
                            (uint16_t)(bank + SWRS_DP_LANE_CONTROL_BANK),
                            port->lane_ctrl, stage, s);
            if (rc != NX_WCD_OK)
                return rc;
        }
    }

    /* Block control 1 is not banked in SWRS_DP_BLOCK_CONTROL_1(n). */
    if (port->word_length != NX_SWR_INVALID_PARAM) {
        rc = port_write(write, ctx,
                        (uint16_t)(base + SWRS_DP_BLOCK_CONTROL_1),
                        port->word_length, stage, NX_WCD_STAGE_PORT_CONFIG);
        if (rc != NX_WCD_OK)
            return rc;
    }

    /* Vendor RX playback omits the TX-style PORT_CONTROL/PREPARE_CONTROL
     * writes (swrm_copy_data_port_config/swrm_slvdev_datapath_control only
     * program the banked port fields, then the bank switch enables them).
     * Enable channels last, in both inactive and active banks. */
    for (i = 0; i < 2u; ++i) {
        rc = port_write(write, ctx,
                        (uint16_t)(base + SWRS_DP_CHANNEL_ENABLE_BANK +
                                   banks[i]),
                        port->slave_ch_mask, stage,
                        NX_WCD_STAGE_PORT_CHANNEL_ENABLE);
        if (rc != NX_WCD_OK)
            return rc;
    }

    set_stage(stage, NX_WCD_STAGE_DONE);
    return NX_WCD_OK;
}

int nx_wcd938x_rx_slave_port_disable(const NxWcdRxPort *port,
                                     NxWcdPortWrite write, void *ctx,
                                     NxWcdStage *stage)
{
    static const uint8_t banks[2] = {0x00u, 0x10u};
    uint16_t base;
    unsigned i;
    int rc;

    set_stage(stage, NX_WCD_STAGE_NONE);
    if (!port_valid(port, write))
        return NX_WCD_ERR_ARGUMENT;

    base = (uint16_t)(0x100u * port->slave_port);
    for (i = 0; i < 2u; ++i) {
        rc = port_write(write, ctx,
                        (uint16_t)(base + SWRS_DP_CHANNEL_ENABLE_BANK +
                                   banks[i]),
                        0x00u, stage, NX_WCD_STAGE_PORT_DISABLE);
        if (rc != NX_WCD_OK)
            return rc;
    }

    set_stage(stage, NX_WCD_STAGE_DONE);
    return NX_WCD_OK;
}
