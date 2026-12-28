/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved. */
/* NX729J camera-subsystem board facts, table and validation. Portable C (no kernel or libc calls); host-tested by
 * scripts/check-nx729j-camera-host.py. Also records the missing upstream/userland pieces that keep this from being a
 * camera driver:
 *
 *  - iOS 27 CMCapture finds no capture device because the owner H6ISP.mediacapture plug-in exports no
 *    H6ISPCaptureDeviceCreate (deliberately, so the flashlight stays camera-less). A real camera needs that factory
 *    plus the FigCaptureDevice/FigCaptureStream implementation (H6ISP on real hardware is a large userland driver).
 *  - The extracted vendor camera-kernel (out/nx729j-peripherals/source/opensource/camera-kernel) contains the
 *    Qualcomm Spectra ISP/ICP/JPEG frameworks (vfe780/csid780/cam-icp_v2/cam-cpas) and the Nubia flash/calibration node,
 *    but no per-sensor driver sources (no S5K/IMX/OV/Hi846 driver); those are missing from the extracted tree.
 *  - cam_icp_v2_core.c loads CAMERA_ICP.mbn (MDT/PAS ID 33) for the secure path or CAMERA_ICP.elf (EM_XTENSA) for
 *    the non-secure path; neither file is present in device-current/.cache/firmware or out/nx729j-peripherals/source.
 *  - Firmware loading needs PAS ID 33 authentication (QcomScm/PAS), the 8 MiB camera_region carveout at 0x9b300000,
 *    CAMCC/GDSC clocks, the PM8010 rails below (via QcomRpmh), TLMM mclk/reset pins, CCI I2C, CSIPHY/CSID/IFE/ICP
 *    programming and SMMU streams. None of those are implemented or claimed working here.
 */
#include "Nx729jCameraResources.h"

const Nx729jCameraRail nx729j_camera_rails[] = {
    /* name        min_uv   max_uv   init_uv  rpmh resource */
    {"pm8010m_l1",  920000, 1056000,  920000, "ldom1"},  /* 0: sensor0 vdig; eeprom@0 vdig */
    {"pm8010m_l2", 1056000, 1200000, 1056000, "ldom2"},  /* 1: sensor2 vdig */
    {"pm8010m_l3", 2800000, 2800000, 2800000, "ldom3"},  /* 2: not used by cam-sensor0..3 */
    {"pm8010m_l4", 1800000, 2800000, 1800000, "ldom4"},  /* 3: sensor3 vdig */
    {"pm8010m_l5", 1800000, 1800000, 1800000, "ldom5"},  /* 4: cam_vio for all four sensors */
    {"pm8010m_l6", 2800000, 2800000, 2800000, "ldom6"},  /* 5: sensor3 vana */
    {"pm8010m_l7", 2800000, 2904000, 2800000, "ldom7"},  /* 6: sensor0 vaf and actuator0 */
};
const size_t nx729j_camera_rail_count = sizeof nx729j_camera_rails / sizeof nx729j_camera_rails[0];

const Nx729jCameraSensor nx729j_camera_sensors[] = {
    /* cell, node, csiphy, cci_bus, master, mclk clk id, mclk_hz, mclk gpio, reset, standby, custom, custom1, standby,
       vio, vdig, vana, vaf, vio_uv, vdig_uv, vana_uv, vaf_uv, flash, eeprom, actuator */
    {0, "qcom,cam-sensor0", 2, 0, 1, 0x63u, 19200000u, 102, 118, -1, 66, 1, 0,
     4, 0, -1, 6, 1800000u, 920000u, 0u, 2904000u, 1, 1, 1},
    {1, "qcom,cam-sensor1", 4, 1, 0, 0x67u, 24000000u, 104, 120, 65, 64, 1, 1,
     4, -1, -1, -1, 1800000u, 0u, 0u, 0u, 0, 1, 0},
    {2, "qcom,cam-sensor2", 1, 0, 0, 0x61u, 19200000u, 101, 117, 70, 67, 1, 0,
     4, 1, -1, -1, 1800000u, 1200000u, 0u, 0u, 0, 1, 0},
    {3, "qcom,cam-sensor3", 0, 0, 0, 0x5fu, 24000000u, 100, 116, -1, 69, 1, 0,
     4, 3, 5, -1, 1800000u, 1800000u, 2800000u, 0u, 0, 0, 0},
};
const size_t nx729j_camera_sensor_count = sizeof nx729j_camera_sensors / sizeof nx729j_camera_sensors[0];

const Nx729jCameraBlock nx729j_camera_blocks[] = {
    {"camcc",      NX729J_CAMCC_BASE,      NX729J_CAMCC_SIZE,      0u},
    {"cam_cpas",   NX729J_CAM_CPAS_BASE,   NX729J_CAM_CPAS_SIZE,   NX729J_CAM_CPAS_IRQ},
    {"cam_camnoc", NX729J_CAM_CAMNOC_BASE, NX729J_CAM_CAMNOC_SIZE, 0u},
    {"cam_rpmh",   NX729J_CAM_RPMH_BASE,   NX729J_CAM_RPMH_SIZE,   0u},
    {"csiphy0", NX729J_CAM_CSIPHY_BASE + 0u * NX729J_CAM_CSIPHY_STRIDE, NX729J_CAM_CSIPHY_SIZE, 0x1ddu},
    {"csiphy1", NX729J_CAM_CSIPHY_BASE + 1u * NX729J_CAM_CSIPHY_STRIDE, NX729J_CAM_CSIPHY_SIZE, 0x1deu},
    {"csiphy2", NX729J_CAM_CSIPHY_BASE + 2u * NX729J_CAM_CSIPHY_STRIDE, NX729J_CAM_CSIPHY_SIZE, 0x1dfu},
    {"csiphy3", NX729J_CAM_CSIPHY_BASE + 3u * NX729J_CAM_CSIPHY_STRIDE, NX729J_CAM_CSIPHY_SIZE, 0x1c0u},
    {"csiphy4", NX729J_CAM_CSIPHY_BASE + 4u * NX729J_CAM_CSIPHY_STRIDE, NX729J_CAM_CSIPHY_SIZE, 0x07au},
    {"csiphy5", NX729J_CAM_CSIPHY_BASE + 5u * NX729J_CAM_CSIPHY_STRIDE, NX729J_CAM_CSIPHY_SIZE, 0x059u},
    {"csiphy6", NX729J_CAM_CSIPHY_BASE + 6u * NX729J_CAM_CSIPHY_STRIDE, NX729J_CAM_CSIPHY_SIZE, 0x116u},
    {"csiphy7", NX729J_CAM_CSIPHY_BASE + 7u * NX729J_CAM_CSIPHY_STRIDE, NX729J_CAM_CSIPHY_SIZE, 0x115u},
    {"cci0", NX729J_CAM_CCI_BASE + 0u * NX729J_CAM_CCI_STRIDE, NX729J_CAM_CCI_SIZE, 0x1aau},
    {"cci1", NX729J_CAM_CCI_BASE + 1u * NX729J_CAM_CCI_STRIDE, NX729J_CAM_CCI_SIZE, 0x1abu},
    {"cci2", NX729J_CAM_CCI_BASE + 2u * NX729J_CAM_CCI_STRIDE, NX729J_CAM_CCI_SIZE, 0x1acu},
    {"csid_top", NX729J_CAM_CSID_TOP_BASE, NX729J_CAM_CSID_TOP_SIZE, 0u},
    {"csid0", NX729J_CAM_CSID_BASE + 0u * NX729J_CAM_CSID_STRIDE, NX729J_CAM_CSID_SIZE, NX729J_CAM_CSID_IRQ0},
    {"csid1", NX729J_CAM_CSID_BASE + 1u * NX729J_CAM_CSID_STRIDE, NX729J_CAM_CSID_SIZE, NX729J_CAM_CSID_IRQ1},
    {"csid2", NX729J_CAM_CSID_BASE + 2u * NX729J_CAM_CSID_STRIDE, NX729J_CAM_CSID_SIZE, NX729J_CAM_CSID_IRQ2},
    {"ife0", NX729J_CAM_IFE0_BASE, NX729J_CAM_IFE_SIZE, NX729J_CAM_IFE_IRQ0},
    {"ife1", NX729J_CAM_IFE1_BASE, NX729J_CAM_IFE_SIZE, NX729J_CAM_IFE_IRQ1},
    {"ife2", NX729J_CAM_IFE2_BASE, NX729J_CAM_IFE_SIZE, NX729J_CAM_IFE_IRQ2},
    {"icp_csr",  NX729J_CAM_ICP_CSR_BASE,  NX729J_CAM_ICP_CSR_SIZE,  NX729J_CAM_ICP_IRQ},
    {"icp_cirq", NX729J_CAM_ICP_CIRQ_BASE, NX729J_CAM_ICP_CIRQ_SIZE, 0u},
    {"icp_wd0",  NX729J_CAM_ICP_WD0_BASE,  NX729J_CAM_ICP_WD0_SIZE,  0u},
    {"ipe0", NX729J_CAM_IPE0_BASE, NX729J_CAM_IPE0_SIZE, 0u},
    {"bps", NX729J_CAM_BPS_BASE, NX729J_CAM_BPS_SIZE, 0u},
    {"jpegenc0", NX729J_CAM_JPEG_ENC_BASE, NX729J_CAM_JPEG_ENC_SIZE, 0x174u},
    {"jpegdma0", NX729J_CAM_JPEG_DMA_BASE, NX729J_CAM_JPEG_DMA_SIZE, 0x1dbu},
};
const size_t nx729j_camera_block_count = sizeof nx729j_camera_blocks / sizeof nx729j_camera_blocks[0];

const Nx729jCameraSmmuStream nx729j_camera_smmu_streams[] = {
    {"ife",   NX729J_CAM_SMMU_SID_IFE,  NX729J_CAM_SMMU_MASK_IFE},
    {"jpeg",  NX729J_CAM_SMMU_SID_JPEG, NX729J_CAM_SMMU_MASK_JPEG},
    {"icp",   NX729J_CAM_SMMU_SID_ICP,  NX729J_CAM_SMMU_MASK_ICP},
    {"icp2",  NX729J_CAM_SMMU_SID_ICP2, NX729J_CAM_SMMU_MASK_ICP2},
    {"rt-cdm", NX729J_CAM_SMMU_SID_CDM, NX729J_CAM_SMMU_MASK_CDM},
};
const size_t nx729j_camera_smmu_stream_count = sizeof nx729j_camera_smmu_streams / sizeof nx729j_camera_smmu_streams[0];

static int streq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static void say(char *why, size_t why_size, const char *text)
{
    if (!why || !why_size) return;
    size_t i = 0;
    while (text[i] && i + 1 < why_size) {
        why[i] = text[i];
        ++i;
    }
    why[i] = 0;
}

const Nx729jCameraSensor *nx729j_camera_sensor_cell(unsigned cell_index)
{
    for (size_t i = 0; i < nx729j_camera_sensor_count; ++i)
        if (nx729j_camera_sensors[i].cell_index == cell_index) return &nx729j_camera_sensors[i];
    return NULL;
}

const Nx729jCameraRail *nx729j_camera_rail_by_name(const char *name)
{
    for (size_t i = 0; i < nx729j_camera_rail_count; ++i)
        if (streq(nx729j_camera_rails[i].name, name)) return &nx729j_camera_rails[i];
    return NULL;
}

uint64_t nx729j_camera_csiphy_base(unsigned index)
{
    return index < NX729J_CAM_CSIPHY_COUNT ? NX729J_CAM_CSIPHY_BASE + (uint64_t)index * NX729J_CAM_CSIPHY_STRIDE : 0u;
}

uint64_t nx729j_camera_cci_base(unsigned index)
{
    return index < NX729J_CAM_CCI_COUNT ? NX729J_CAM_CCI_BASE + (uint64_t)index * NX729J_CAM_CCI_STRIDE : 0u;
}

const Nx729jCameraBlock *nx729j_camera_block_by_name(const char *name)
{
    for (size_t i = 0; i < nx729j_camera_block_count; ++i)
        if (streq(nx729j_camera_blocks[i].name, name)) return &nx729j_camera_blocks[i];
    return NULL;
}

int nx729j_camera_validate(char *why, size_t why_size)
{
    if (why && why_size) why[0] = 0;
    for (size_t i = 0; i < nx729j_camera_rail_count; ++i) {
        const Nx729jCameraRail *r = &nx729j_camera_rails[i];
        if (!r->name || !r->rpmh_resource || r->min_uv > r->max_uv || r->init_uv < r->min_uv || r->init_uv > r->max_uv) {
            say(why, why_size, "rail voltage/name invariant failed");
            return -1;
        }
        for (size_t j = i + 1; j < nx729j_camera_rail_count; ++j)
            if (streq(r->name, nx729j_camera_rails[j].name) || streq(r->rpmh_resource, nx729j_camera_rails[j].rpmh_resource)) {
                say(why, why_size, "duplicate rail name/resource");
                return -1;
            }
    }
    static const char *const sensor_nodes[4] = {
        "qcom,cam-sensor0", "qcom,cam-sensor1", "qcom,cam-sensor2", "qcom,cam-sensor3"};
    for (size_t i = 0; i < nx729j_camera_sensor_count; ++i) {
        const Nx729jCameraSensor *s = &nx729j_camera_sensors[i];
        if (i >= 4u || s->cell_index != i || s->csiphy >= NX729J_CAM_CSIPHY_COUNT || s->cci_bus >= NX729J_CAM_CCI_COUNT ||
            s->cci_master > 1 || s->gpio_mclk > 176 || s->gpio_reset > 176 ||
            (s->gpio_custom >= 0 && s->gpio_custom > 176) || (s->gpio_standby >= 0 && s->gpio_standby > 176) ||
            !streq(s->dt_node, sensor_nodes[i])) {
            say(why, why_size, "sensor index/GPIO/node invariant failed");
            return -1;
        }
        const int rails[4] = {s->vio_rail, s->vdig_rail, s->vana_rail, s->vaf_rail};
        const uint32_t volts[4] = {s->vio_uv, s->vdig_uv, s->vana_uv, s->vaf_uv};
        for (unsigned k = 0; k < 4; ++k) {
            if (rails[k] < 0) {
                if (volts[k] != 0u) {
                    say(why, why_size, "sensor voltage without rail");
                    return -1;
                }
                continue;
            }
            if ((size_t)rails[k] >= nx729j_camera_rail_count) {
                say(why, why_size, "sensor rail index out of range");
                return -1;
            }
            const Nx729jCameraRail *r = &nx729j_camera_rails[rails[k]];
            if (volts[k] < r->min_uv || volts[k] > r->max_uv) {
                say(why, why_size, "sensor rail voltage outside DTS min/max");
                return -1;
            }
        }
        for (size_t j = i + 1; j < nx729j_camera_sensor_count; ++j)
            if (nx729j_camera_sensors[j].csiphy == s->csiphy &&
                nx729j_camera_sensors[j].cci_bus == s->cci_bus && nx729j_camera_sensors[j].cci_master == s->cci_master) {
                say(why, why_size, "duplicate sensor CSIPHY/CCI endpoint");
                return -1;
            }
    }
    for (size_t i = 0; i < nx729j_camera_block_count; ++i) {
        const Nx729jCameraBlock *b = &nx729j_camera_blocks[i];
        /* Some windows are deliberately not page aligned (e.g. icp_cirq at 0xac01800), so only require a
         * nonzero base and size and no wrap. */
        if (!b->name || b->size == 0u || b->base == 0u) {
            say(why, why_size, "camera block base/size invariant failed");
            return -1;
        }
        if (b->size > 0xffffffffu - 0xfffu) {
            say(why, why_size, "camera block size invariant failed");
            return -1;
        }
        for (size_t j = i + 1; j < nx729j_camera_block_count; ++j) {
            const Nx729jCameraBlock *o = &nx729j_camera_blocks[j];
            if (streq(b->name, o->name)) {
                say(why, why_size, "duplicate camera block name");
                return -1;
            }
            const uint64_t b_end = b->base + b->size, o_end = o->base + o->size;
            if (b->base < o_end && o->base < b_end) {
                say(why, why_size, "overlapping camera block windows");
                return -1;
            }
        }
    }
    for (size_t i = 0; i < nx729j_camera_smmu_stream_count; ++i) {
        const Nx729jCameraSmmuStream *s = &nx729j_camera_smmu_streams[i];
        if (!s->label || (s->sid & ~0xffffu) != 0u || (s->mask & ~0xffffu) != 0u) {
            say(why, why_size, "camera SMMU stream invariant failed");
            return -1;
        }
        for (size_t j = i + 1; j < nx729j_camera_smmu_stream_count; ++j)
            if (streq(s->label, nx729j_camera_smmu_streams[j].label)) {
                say(why, why_size, "duplicate camera SMMU label");
                return -1;
            }
    }
    if (!streq(NX729J_CAM_ICP_FW_NAME, "CAMERA_ICP") || !streq(NX729J_CAM_ICP_FW_MBN, "CAMERA_ICP.mbn") ||
        !streq(NX729J_CAM_ICP_FW_ELF, "CAMERA_ICP.elf") || NX729J_CAM_ICP_PAS_ID != 33u ||
        NX729J_CAM_ICP_FW_REGION_BASE != 0x9b300000ull || NX729J_CAM_ICP_FW_REGION_SIZE != 0x800000ull) {
        say(why, why_size, "camera ICP firmware invariant failed");
        return -1;
    }
    return 0;
}
