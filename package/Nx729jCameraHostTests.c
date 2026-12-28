/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved. */
/* Host checks of Nx729jCameraResources.h / Nx729jCameraBoard.c against the NX729J vendor devicetree facts. */
#include <stdio.h>
#include <string.h>
#include "Nx729jCameraResources.h"

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

int main(void)
{
    char why[128];
    CHECK(nx729j_camera_validate(why, sizeof why) == 0 && why[0] == 0);
    CHECK(nx729j_camera_validate(NULL, 0) == 0);

    /* Block windows and IRQs from package/firmware/nx729j.dts. */
    CHECK(NX729J_CAMCC_BASE == 0xade0000ull && NX729J_CAMCC_SIZE == 0x20000u);
    CHECK(NX729J_CAM_CPAS_BASE == 0xac13000ull && NX729J_CAM_CPAS_SIZE == 0x1000u && NX729J_CAM_CPAS_IRQ == 0x1cb);
    CHECK(NX729J_CAM_CAMNOC_BASE == 0xac19000ull && NX729J_CAM_CAMNOC_SIZE == 0xa080u);
    CHECK(NX729J_CAM_RPMH_BASE == 0xbbf0000ull && NX729J_CAM_RPMH_SIZE == 0x1f00u);
    CHECK(NX729J_CAM_ICP_CSR_BASE == 0xac01000ull && NX729J_CAM_ICP_CIRQ_BASE == 0xac01800ull &&
          NX729J_CAM_ICP_WD0_BASE == 0xac04000ull && NX729J_CAM_ICP_IRQ == 0x1cf && NX729J_CAM_ICP_VERSION == 0x200u);
    CHECK(NX729J_CAM_ICP_FW_REGION_BASE == 0x9b300000ull && NX729J_CAM_ICP_FW_REGION_SIZE == 0x800000ull);
    CHECK(NX729J_CAM_ICP_PAS_ID == 33u && strcmp(NX729J_CAM_ICP_FW_NAME, "CAMERA_ICP") == 0 &&
          strcmp(NX729J_CAM_ICP_FW_MBN, "CAMERA_ICP.mbn") == 0 && strcmp(NX729J_CAM_ICP_FW_ELF, "CAMERA_ICP.elf") == 0);
    CHECK(NX729J_CAM_IPE0_BASE == 0xac42000ull && NX729J_CAM_BPS_BASE == 0xac2c000ull &&
          NX729J_CAM_JPEG_ENC_BASE == 0xac2a000ull && NX729J_CAM_JPEG_DMA_BASE == 0xac2b000ull);
    CHECK(NX729J_CAM_SMMU_BASE == 0x15000000ull && NX729J_CAM_SMMU_SIZE == 0x100000u);
    CHECK(NX729J_CAM_SMMU_SID_IFE == 0x800u && NX729J_CAM_SMMU_MASK_IFE == 0x20u);
    CHECK(NX729J_CAM_SMMU_SID_JPEG == 0x18a0u && NX729J_CAM_SMMU_SID_ICP == 0x1800u &&
          NX729J_CAM_SMMU_MASK_ICP == 0xc0u && NX729J_CAM_SMMU_SID_ICP2 == 0x1820u && NX729J_CAM_SMMU_SID_CDM == 0x1860u);
    CHECK(NX729J_CAM_TLMM_BASE == 0xf100000ull);

    /* CSIPHY/CCI/CSID/IFE arrays. */
    CHECK(NX729J_CAM_CSIPHY_COUNT == 8u && NX729J_CAM_CSIPHY_BASE == 0xace4000ull && NX729J_CAM_CSIPHY_STRIDE == 0x2000u);
    for (unsigned i = 0; i < 8; ++i) {
        char name[16];
        snprintf(name, sizeof name, "csiphy%u", i);
        const Nx729jCameraBlock *b = nx729j_camera_block_by_name(name);
        CHECK(b && b->base == 0xace4000ull + (uint64_t)i * 0x2000u && b->size == 0x2000u);
        CHECK(nx729j_camera_csiphy_base(i) == b->base);
    }
    CHECK(nx729j_camera_csiphy_base(8) == 0u);
    CHECK(nx729j_camera_block_by_name("csiphy0")->irq == 0x1dd && nx729j_camera_block_by_name("csiphy1")->irq == 0x1de &&
          nx729j_camera_block_by_name("csiphy2")->irq == 0x1df && nx729j_camera_block_by_name("csiphy3")->irq == 0x1c0 &&
          nx729j_camera_block_by_name("csiphy4")->irq == 0x07a && nx729j_camera_block_by_name("csiphy5")->irq == 0x059 &&
          nx729j_camera_block_by_name("csiphy6")->irq == 0x116 && nx729j_camera_block_by_name("csiphy7")->irq == 0x115);
    CHECK(nx729j_camera_cci_base(0) == 0xac15000ull && nx729j_camera_cci_base(1) == 0xac16000ull &&
          nx729j_camera_cci_base(2) == 0xac17000ull && nx729j_camera_cci_base(3) == 0u);
    CHECK(nx729j_camera_block_by_name("cci0")->irq == 0x1aa && nx729j_camera_block_by_name("cci1")->irq == 0x1ab &&
          nx729j_camera_block_by_name("cci2")->irq == 0x1ac);
    CHECK(NX729J_CAM_CSID_TOP_BASE == 0xacb6000ull && NX729J_CAM_CSID_BASE == 0xacb7000ull &&
          NX729J_CAM_CSID_STRIDE == 0x2000u && NX729J_CAM_CSID_SIZE == 0xd00u);
    CHECK(nx729j_camera_block_by_name("csid0")->base == 0xacb7000ull && nx729j_camera_block_by_name("csid0")->irq == 0x259 &&
          nx729j_camera_block_by_name("csid1")->base == 0xacb9000ull && nx729j_camera_block_by_name("csid1")->irq == 0x25b &&
          nx729j_camera_block_by_name("csid2")->base == 0xacbb000ull && nx729j_camera_block_by_name("csid2")->irq == 0x1af);
    CHECK(NX729J_CAM_IFE_COUNT == 3u && NX729J_CAM_IFE_SIZE == 0xf000u &&
          nx729j_camera_block_by_name("ife0")->base == 0xac62000ull && nx729j_camera_block_by_name("ife0")->irq == 0x25a &&
          nx729j_camera_block_by_name("ife1")->base == 0xac71000ull && nx729j_camera_block_by_name("ife1")->irq == 0x25c &&
          nx729j_camera_block_by_name("ife2")->base == 0xac80000ull && nx729j_camera_block_by_name("ife2")->irq == 0x2b0);
    CHECK(nx729j_camera_block_by_name("icp_csr")->base == 0xac01000ull && nx729j_camera_block_by_name("icp_csr")->irq == 0x1cf);
    CHECK(nx729j_camera_block_by_name("jpegenc0")->irq == 0x174 && nx729j_camera_block_by_name("jpegdma0")->irq == 0x1db);
    CHECK(nx729j_camera_block_by_name("nope") == NULL);

    /* SMMU streams and IOVA windows (stream IDs match iommus = <&apps_smmu SID MASK>). */
    CHECK(nx729j_camera_smmu_stream_count == 5u);
    CHECK(nx729j_camera_smmu_streams[0].sid == 0x800u && nx729j_camera_smmu_streams[0].mask == 0x20u &&
          strcmp(nx729j_camera_smmu_streams[0].label, "ife") == 0);
    CHECK(nx729j_camera_smmu_streams[1].sid == 0x18a0u && strcmp(nx729j_camera_smmu_streams[1].label, "jpeg") == 0);
    CHECK(nx729j_camera_smmu_streams[2].sid == 0x1800u && nx729j_camera_smmu_streams[2].mask == 0xc0u &&
          strcmp(nx729j_camera_smmu_streams[2].label, "icp") == 0);
    CHECK(nx729j_camera_smmu_streams[3].sid == 0x1820u && strcmp(nx729j_camera_smmu_streams[3].label, "icp2") == 0);
    CHECK(nx729j_camera_smmu_streams[4].sid == 0x1860u && strcmp(nx729j_camera_smmu_streams[4].label, "rt-cdm") == 0);

    /* PM8010 rails (rpmh-regulator-ldom1..7 / pm8010m_l1..l7). */
    CHECK(nx729j_camera_rail_count == 7u);
    const Nx729jCameraRail *l1 = nx729j_camera_rail_by_name("pm8010m_l1");
    CHECK(l1 && l1->min_uv == 920000u && l1->max_uv == 1056000u && l1->init_uv == 920000u && strcmp(l1->rpmh_resource, "ldom1") == 0);
    CHECK(nx729j_camera_rail_by_name("pm8010m_l2")->min_uv == 1056000u && nx729j_camera_rail_by_name("pm8010m_l2")->max_uv == 1200000u);
    CHECK(nx729j_camera_rail_by_name("pm8010m_l4")->min_uv == 1800000u && nx729j_camera_rail_by_name("pm8010m_l4")->max_uv == 2800000u);
    CHECK(nx729j_camera_rail_by_name("pm8010m_l5")->min_uv == 1800000u && nx729j_camera_rail_by_name("pm8010m_l5")->max_uv == 1800000u);
    CHECK(nx729j_camera_rail_by_name("pm8010m_l6")->min_uv == 2800000u && nx729j_camera_rail_by_name("pm8010m_l6")->max_uv == 2800000u);
    CHECK(nx729j_camera_rail_by_name("pm8010m_l7")->min_uv == 2800000u && nx729j_camera_rail_by_name("pm8010m_l7")->max_uv == 2904000u);
    CHECK(nx729j_camera_rail_by_name("pm8010m_l0") == NULL);

    /* Four cam-sensor nodes: CSI/CCI endpoints, mclk clock IDs and rates, TLMM pins, rails, flash/eeprom/actuator. */
    CHECK(nx729j_camera_sensor_count == 4u);
    const Nx729jCameraSensor *s0 = nx729j_camera_sensor_cell(0), *s1 = nx729j_camera_sensor_cell(1);
    const Nx729jCameraSensor *s2 = nx729j_camera_sensor_cell(2), *s3 = nx729j_camera_sensor_cell(3);
    CHECK(s0 && s1 && s2 && s3 && nx729j_camera_sensor_cell(4) == NULL);
    CHECK(strcmp(s0->dt_node, "qcom,cam-sensor0") == 0 && s0->csiphy == 2u && s0->cci_bus == 0u && s0->cci_master == 1u &&
          s0->mclk_clock_id == 0x63u && s0->mclk_hz == 19200000u && s0->gpio_mclk == 102u && s0->gpio_reset == 118u &&
          s0->gpio_standby == -1 && s0->gpio_custom == 66 && s0->has_custom1 == 1 && s0->has_standby == 0);
    CHECK(s0->vio_rail == 4 && s0->vio_uv == 1800000u && s0->vdig_rail == 0 && s0->vdig_uv == 920000u &&
          s0->vana_rail == -1 && s0->vaf_rail == 6 && s0->vaf_uv == 2904000u &&
          s0->flash_cell_index == 1u && s0->has_eeprom == 1 && s0->has_actuator == 1);
    CHECK(strcmp(s1->dt_node, "qcom,cam-sensor1") == 0 && s1->csiphy == 4u && s1->cci_bus == 1u && s1->cci_master == 0u &&
          s1->mclk_clock_id == 0x67u && s1->mclk_hz == 24000000u && s1->gpio_mclk == 104u && s1->gpio_reset == 120u &&
          s1->gpio_standby == 65 && s1->gpio_custom == 64 && s1->vio_rail == 4 && s1->vio_uv == 1800000u &&
          s1->vdig_rail == -1 && s1->vana_rail == -1 && s1->vaf_rail == -1 && s1->flash_cell_index == 0u &&
          s1->has_eeprom == 1 && s1->has_actuator == 0);
    CHECK(strcmp(s2->dt_node, "qcom,cam-sensor2") == 0 && s2->csiphy == 1u && s2->cci_bus == 0u && s2->cci_master == 0u &&
          s2->mclk_clock_id == 0x61u && s2->mclk_hz == 19200000u && s2->gpio_mclk == 101u && s2->gpio_reset == 117u &&
          s2->gpio_standby == 70 && s2->gpio_custom == 67 && s2->vio_rail == 4 && s2->vio_uv == 1800000u &&
          s2->vdig_rail == 1 && s2->vdig_uv == 1200000u && s2->has_eeprom == 1 && s2->flash_cell_index == 0u);
    CHECK(strcmp(s3->dt_node, "qcom,cam-sensor3") == 0 && s3->csiphy == 0u && s3->cci_bus == 0u && s3->cci_master == 0u &&
          s3->mclk_clock_id == 0x5fu && s3->mclk_hz == 24000000u && s3->gpio_mclk == 100u && s3->gpio_reset == 116u &&
          s3->gpio_standby == -1 && s3->gpio_custom == 69 && s3->vio_rail == 4 && s3->vio_uv == 1800000u &&
          s3->vdig_rail == 3 && s3->vdig_uv == 1800000u && s3->vana_rail == 5 && s3->vana_uv == 2800000u &&
          s3->vaf_rail == -1 && s3->has_eeprom == 0 && s3->has_actuator == 0 && s3->flash_cell_index == 0u);

    printf("PASS nx729j_camera: %u checks (4 sensors, %zu blocks, %zu rails, %zu SMMU streams)\n",
           checks, nx729j_camera_block_count, nx729j_camera_rail_count, nx729j_camera_smmu_stream_count);
    return 0;
}
