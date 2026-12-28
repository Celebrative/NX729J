/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved. */
/* NX729J (Nubia RedMagic 8 Pro / 8 Pro+, SM8550) camera-subsystem board facts.
 *
 * This is the board-adaptation layer for a future NX729J camera/ISP probe. Everything below is taken from
 * the vendor devicetree package/firmware/nx729j.dts (the same source as Nx729jCameraBoard.c) and the vendor
 * camera-kernel extracted under out/nx729j-peripherals/source/opensource/camera-kernel; nothing here probes
 * hardware or claims a working camera/ISP pipeline. It is host-tested by scripts/check-nx729j-camera-host.py.
 *
 * Missing path on iOS 27 (see the task handoff and Nx729jCameraBoard.c header): the current owner plug-in
 * deliberately exports no H6ISPCaptureDeviceCreate, so CMCapture has no capture device; the sensor-specific
 * camera drivers are not in the extracted vendor source; and the ICP firmware (CAMERA_ICP.mbn/elf) is not in
 * the local firmware cache. The facts here are the inputs such a port needs, not a port.
 */
#ifndef NX729J_CAMERA_RESOURCES_H
#define NX729J_CAMERA_RESOURCES_H
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Camera clock controller (qcom,kalama-camcc-v2), DT clock-controller@ade0000. */
#define NX729J_CAMCC_BASE                 0x0ade0000ull
#define NX729J_CAMCC_SIZE                 0x00020000u
/* CPAS / CAMNOC / RPMH camera window (qcom,cam-cpas@ac13000). */
#define NX729J_CAM_CPAS_BASE              0x0ac13000ull
#define NX729J_CAM_CPAS_SIZE              0x00001000u
#define NX729J_CAM_CPAS_IRQ               0x1cbu
#define NX729J_CAM_CAMNOC_BASE            0x0ac19000ull
#define NX729J_CAM_CAMNOC_SIZE            0x0000a080u
#define NX729J_CAM_RPMH_BASE              0x0bbf0000ull
#define NX729J_CAM_RPMH_SIZE              0x00001f00u
/* Apps SMMU (apps-smmu@15000000) and camera stream IDs (iommus / qcom,actlr). */
#define NX729J_CAM_SMMU_BASE              0x15000000ull
#define NX729J_CAM_SMMU_SIZE              0x00100000u
#define NX729J_CAM_SMMU_SID_IFE           0x0800u
#define NX729J_CAM_SMMU_MASK_IFE          0x0020u
#define NX729J_CAM_SMMU_SID_JPEG          0x18a0u
#define NX729J_CAM_SMMU_MASK_JPEG         0x0000u
#define NX729J_CAM_SMMU_SID_ICP           0x1800u
#define NX729J_CAM_SMMU_MASK_ICP          0x00c0u
#define NX729J_CAM_SMMU_SID_ICP2          0x1820u
#define NX729J_CAM_SMMU_MASK_ICP2         0x0000u
#define NX729J_CAM_SMMU_SID_CDM           0x1860u
#define NX729J_CAM_SMMU_MASK_CDM          0x0000u
/* Camera ICP / IPE / BPS / JPEG blocks (qcom,icp / qcom,ipe0 / qcom,bps / qcom,jpegenc0 / qcom,jpegdma0). */
#define NX729J_CAM_ICP_CSR_BASE           0x0ac01000ull
#define NX729J_CAM_ICP_CSR_SIZE           0x00000400u
#define NX729J_CAM_ICP_CIRQ_BASE          0x0ac01800ull
#define NX729J_CAM_ICP_CIRQ_SIZE          0x00000400u
#define NX729J_CAM_ICP_WD0_BASE           0x0ac04000ull
#define NX729J_CAM_ICP_WD0_SIZE           0x00001000u
#define NX729J_CAM_ICP_IRQ                0x1cfu
#define NX729J_CAM_ICP_VERSION            0x00000200u
#define NX729J_CAM_ICP_FW_NAME            "CAMERA_ICP"
#define NX729J_CAM_ICP_FW_MBN             "CAMERA_ICP.mbn"
#define NX729J_CAM_ICP_FW_ELF             "CAMERA_ICP.elf"
#define NX729J_CAM_ICP_PAS_ID             33u          /* cam_icp_v2_core.h CAM_FW_PAS_ID */
#define NX729J_CAM_ICP_FW_REGION_BASE     0x9b300000ull /* camera_region@9b300000, phandle 0x2de */
#define NX729J_CAM_ICP_FW_REGION_SIZE     0x00800000ull
#define NX729J_CAM_IPE0_BASE              0x0ac42000ull
#define NX729J_CAM_IPE0_SIZE              0x00018000u
#define NX729J_CAM_BPS_BASE               0x0ac2c000ull
#define NX729J_CAM_BPS_SIZE               0x0000b000u
#define NX729J_CAM_JPEG_ENC_BASE          0x0ac2a000ull
#define NX729J_CAM_JPEG_ENC_SIZE          0x00001000u
#define NX729J_CAM_JPEG_DMA_BASE          0x0ac2b000ull
#define NX729J_CAM_JPEG_DMA_SIZE          0x00001000u
/* CSIPHY 0..7 are a contiguous 2 KiB array starting at 0xac e4000 (qcom,csiphy0..7@ace4000..acf2000). */
#define NX729J_CAM_CSIPHY_BASE            0x0ace4000ull
#define NX729J_CAM_CSIPHY_STRIDE          0x00002000u
#define NX729J_CAM_CSIPHY_COUNT           8u
#define NX729J_CAM_CSIPHY_SIZE            0x00002000u
/* CCI 0..2 (qcom,cci0/1/2@ac15000/ac16000/ac17000), 4 KiB each. */
#define NX729J_CAM_CCI_BASE               0x0ac15000ull
#define NX729J_CAM_CCI_STRIDE             0x00001000u
#define NX729J_CAM_CCI_COUNT              3u
#define NX729J_CAM_CCI_SIZE               0x00001000u
/* CSID0..2 + shared CSID top and IFE0..2 (qcom,csidN/qcom,ifeN). */
#define NX729J_CAM_CSID_TOP_BASE          0x0acb6000ull
#define NX729J_CAM_CSID_TOP_SIZE          0x00001000u
#define NX729J_CAM_CSID_BASE              0x0acb7000ull
#define NX729J_CAM_CSID_STRIDE            0x00002000u
#define NX729J_CAM_CSID_SIZE              0x00000d00u
#define NX729J_CAM_CSID_IRQ0              0x259u
#define NX729J_CAM_CSID_IRQ1              0x25bu
#define NX729J_CAM_CSID_IRQ2              0x1afu
#define NX729J_CAM_IFE_BASE               0x0ac62000ull
#define NX729J_CAM_IFE0_BASE              0x0ac62000ull
#define NX729J_CAM_IFE1_BASE              0x0ac71000ull
#define NX729J_CAM_IFE2_BASE              0x0ac80000ull
#define NX729J_CAM_IFE_SIZE               0x0000f000u
#define NX729J_CAM_IFE_IRQ0               0x25au
#define NX729J_CAM_IFE_IRQ1               0x25cu
#define NX729J_CAM_IFE_IRQ2               0x2b0u
#define NX729J_CAM_IFE_COUNT              3u
/* NX729J TLMM pin-controller base used by the existing touch adaptation: DT base 0xf000000 + vendor
 * pinctrl REG_BASE 0x100000 = 0xf100000. GPIO numbers below are the first cell of each <&tlmm N ...>. */
#define NX729J_CAM_TLMM_BASE              0x0f100000ull

typedef struct {
    const char *name;
    uint32_t min_uv;
    uint32_t max_uv;
    uint32_t init_uv;
    /* RPMh resource names from the regulator node (rpmh-regulator-ldomN/ldonN). */
    const char *rpmh_resource;
} Nx729jCameraRail;

typedef struct {
    unsigned cell_index;            /* qcom,cam-sensorN cell-index */
    const char *dt_node;            /* qcom,cam-sensorN node name */
    unsigned csiphy;                /* csiphy-sd-index, 0..7 */
    unsigned cci_bus;               /* qcom,cciB@... containing the sensor node */
    unsigned cci_master;            /* cci-master */
    uint32_t mclk_clock_id;         /* camcc DT clock id in clocks = <&camcc ID> */
    uint32_t mclk_hz;               /* clock-rates */
    unsigned gpio_mclk;             /* TLMM GPIO number, CAMIF_MCLKx */
    unsigned gpio_reset;            /* TLMM GPIO number, CAM_RESETx */
    int gpio_standby;               /* -1 when the DT does not name one */
    int gpio_custom;                /* -1 when the DT does not name one */
    int has_custom1;
    int has_standby;
    int vio_rail;                   /* index into rails, -1 when absent */
    int vdig_rail;
    int vana_rail;
    int vaf_rail;
    uint32_t vio_uv;                /* rgltr-min/max-voltage for the named supply */
    uint32_t vdig_uv;
    uint32_t vana_uv;
    uint32_t vaf_uv;
    uint32_t flash_cell_index;      /* 1..4, 0 when the DT gives no led-flash-src */
    int has_eeprom;
    int has_actuator;
} Nx729jCameraSensor;

typedef struct {
    const char *name;
    uint64_t base;
    uint32_t size;
    uint32_t irq;                   /* GIC SPI number from interrupts = <0 N 1>, 0 when none */
} Nx729jCameraBlock;

typedef struct {
    const char *label;
    uint32_t sid;
    uint32_t mask;
} Nx729jCameraSmmuStream;

extern const Nx729jCameraRail nx729j_camera_rails[];
extern const size_t nx729j_camera_rail_count;
extern const Nx729jCameraSensor nx729j_camera_sensors[];
extern const size_t nx729j_camera_sensor_count;
extern const Nx729jCameraBlock nx729j_camera_blocks[];
extern const size_t nx729j_camera_block_count;
extern const Nx729jCameraSmmuStream nx729j_camera_smmu_streams[];
extern const size_t nx729j_camera_smmu_stream_count;

const Nx729jCameraSensor *nx729j_camera_sensor_cell(unsigned cell_index);
const Nx729jCameraRail *nx729j_camera_rail_by_name(const char *name);
uint64_t nx729j_camera_csiphy_base(unsigned index);
uint64_t nx729j_camera_cci_base(unsigned index);
const Nx729jCameraBlock *nx729j_camera_block_by_name(const char *name);
/* Checks the table invariants (index ranges, rail voltages within DTS min/max, GPIO ranges, SID uniqueness).
 * Returns 0 when valid; -1 and a short reason when not. No hardware access. */
int nx729j_camera_validate(char *why, size_t why_size);

#ifdef __cplusplus
}
#endif
#endif
