/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved. */
/* Host check of the NX729J board constants: main camera flash (qcom,camera-flash1) uses PM8550 flash LED module SID 1 / PID 0xee00,
 * channels 0 and 3 (mask 0x09), with the unchanged conservative 200 mA hard cap and 50 mA default runtime cap. */
#include "check.h"
#include "../PaganiTorchBoard.h"
#include "../TorchRegs.h"

int main(void)
{
    CHECK(PAGANI_TORCH_SPMI_EE == 0u);
    CHECK(PAGANI_TORCH_SPMI_CORE == 0xc400000ull && PAGANI_TORCH_SPMI_CORE_SZ == 0x3000u);
    CHECK(PAGANI_TORCH_SPMI_CNFG == 0xc42d000ull && PAGANI_TORCH_SPMI_CNFG_SZ == 0x4000u);
    CHECK(PAGANI_TORCH_SPMI_CHNLS == 0xc500000ull && PAGANI_TORCH_SPMI_OBS == 0xc440000ull);
    CHECK(PAGANI_TORCH_SID == 1u && PAGANI_TORCH_PID == 0xeeu);
    CHECK((uint16_t)(PAGANI_TORCH_SID << 8 | PAGANI_TORCH_PID) == 0x1eeu);
    CHECK(PAGANI_TORCH_CHANNELS == 0x09u);       /* bits 0 and 3: torch_0 and torch_3 */
    CHECK(PAGANI_TORCH_HARD_MA == 200u && PAGANI_TORCH_HARD_MA <= PGT_TORCH_POLICY_MA);
    /* the NX PM8550 flash module is the 4-channel PM8350C-class module at 0xee00 */
    CHECK(PGT_FLASH_TYPE == 0x18u && PGT_FLASH_SUBTYPE_4CH == 0x07u);
    printf("PASS nx_board: %u checks\n", checks);
    return 0;
}
