/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved. */
/* NX729J (RedMagic 8 Pro, SM8550) board facts for PaganiTorch, adapted from the OnePlus 13T (PKX110) PaganiTorch board header.
 * Source: device-current/package/firmware/nx729j.dts:
 *   qcom,spmi@c42d000: reg = <0xc42d000 0x4000 0xc400000 0x3000 0xc500000 0x400000 0xc440000 0x80000 0xc4c0000 0x10000>,
 *       qcom,ee = <0>;
 *   qcom,pm8550@1/qcom,flash_led@ee00: compatible = "qcom,pm8350c-flash-led", reg = <0xee00> (4-channel module);
 *   qcom,camera-flash1: torch-source = <torch_0 torch_3> (phandles 0x5d6, 0x5d9; qcom,id 0 and 3), used by the main camera
 *       qcom,cam-sensor0 (led-flash-src = <0x6c4>); qcom,led_switch_0 has qcom,led-mask = <0x09>; qcom,torch_0/torch_3
 *       qcom,max-current-ma = 500 each and qcom,ires-ua = 0x30d4 (12500 uA default). camera-flash2..4 use channels 0/1
 *       (0x03) for the other cameras and are deliberately not driven here. */
#ifndef PAGANI_TORCH_BOARD_H
#define PAGANI_TORCH_BOARD_H

#ifndef PAGANI_TORCH_SID
/* SPMI bus 0 (qcom,spmi@c42d000, NX729J DT), apps EE 0 (qcom,ee = 0). */
#define PAGANI_TORCH_SPMI_CORE     0xc400000ull
#define PAGANI_TORCH_SPMI_CORE_SZ  0x3000u
#define PAGANI_TORCH_SPMI_CNFG     0xc42d000ull
#define PAGANI_TORCH_SPMI_CNFG_SZ  0x4000u
#define PAGANI_TORCH_SPMI_CHNLS    0xc500000ull      /* 0x400000: only the one page of the flash module's APID is mapped */
#define PAGANI_TORCH_SPMI_OBS      0xc440000ull      /* EE 0's 0x8000 of the 0x80000 window */
#define PAGANI_TORCH_SPMI_EE       0u
/* qcom,pm8550@1 / qcom,flash_led@ee00 (NX729J DT), reg = <0xee00>. */
#define PAGANI_TORCH_SID           1u
#define PAGANI_TORCH_PID           0xeeu
/* qcom,camera-flash1 (main camera qcom,cam-sensor0): torch_0 (id 0) and torch_3 (id 3). Both are driven at the same current.
 * qcom,led_switch_0 (qcom,led-mask = <0x09>) confirms the pair. */
#define PAGANI_TORCH_CHANNELS      0x09u
/* qcom,torch_0/3 qcom,max-current-ma = 500; this driver keeps its conservative hard cap of 200 mA per channel
 * (TorchRegs.h PGT_TORCH_POLICY_MA); the runtime cap is pagani-torch-max-ma, default 50 mA. */
#define PAGANI_TORCH_HARD_MA       200u
#endif

#endif
