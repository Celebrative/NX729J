// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX BF068/RM692H0: vendor dsi_panel_update_backlight swaps DBV before
// mipi_dsi_dcs_set_display_brightness. DSI host FIFO uses embedded MSM headers.
#pragma once
#include <stdint.h>
#define NX_OLED_MAX_DBV 3515u
static inline void nx_oled_brightness_packet(uint32_t level,uint32_t words[2]) {
 if(level>NX_OLED_MAX_DBV)level=NX_OLED_MAX_DBV;
 words[0]=0xc0390003u; // 3-byte DCS long-write, payload and final-command bits
 words[1]=0xff000051u|((level>>8)<<8)|((level&255u)<<16);
}
