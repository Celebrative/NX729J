/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Definitions for weak imports that only the macOS 27.3 kernel patches and board objects provide.
 *
 * Adapted from Soneoylys/UniXNU-sheng package/IpadosWeakDefaults.c (92b9968). The static kernel link cannot leave a weak
 * import undefined, as build-sheng-source-storage.py's weak_defaults() notes for BootLog.c. An iPadOS kernel lacks these
 * symbols, so each one here answers the way its user treats an absent symbol. They are weak, so a real definition wins.
 * build-gop-legacy-display-27.py links this file only when the target is not macOS.
 */
#include <stdbool.h>
#include <stdint.h>
#include <mach/kern_return.h>
#include <mach/vm_types.h>

#define WEAK_DEFAULT __attribute__((weak, visibility("hidden")))

/* package/BootLog.c "[cs sha]" row (macOS cssha-digest-time.patch): zero counters. */
WEAK_DEFAULT uint64_t cs_native4k_digest_wall[2];
WEAK_DEFAULT uint64_t cs_native4k_digest_cpu[2];
WEAK_DEFAULT uint64_t cs_native4k_digest_bytes[2];
WEAK_DEFAULT uint64_t cs_native4k_chunk_ticks;
WEAK_DEFAULT uint64_t cs_native4k_record_ticks;

/* drivers/RamBlock NativeRamBlock.cpp (macOS payload-addon-release.patch): the loader memory stays reserved. */
WEAK_DEFAULT bool ml_static_mfree_prepare(vm_offset_t address, vm_size_t size)
{
    (void)address;
    (void)size;
    return false;
}

/* drivers/Adreno740 NativeAdrenoPublish.cpp (macOS gpupool-device-pager-close.patch): no close report, so the view stays
 * untracked, as without the hook. */
WEAK_DEFAULT kern_return_t iokit_physical_descriptor_close_notify(void *descriptor, void (*closed)(void *), void *context)
{
    (void)descriptor;
    (void)closed;
    (void)context;
    return KERN_NOT_SUPPORTED;
}

/* package/LegacyDisplayProbe.cpp: the iPadOS 17 request layout, which is its own fallback when the display has none. */
WEAK_DEFAULT const unsigned native_legacy_request_layout[6] = {17, 81, 792, 804, 816, 2624};

/* package/LegacyDisplayProbe.cpp: the macOS Ethernet and software AES probes (ShengEthernet.cpp, SoftwareAesProbe.cpp). */
WEAK_DEFAULT void sheng_ethernet_probe(void)
{
}

WEAK_DEFAULT void sheng_software_aes_probe(void)
{
}

/* drivers/Adreno740 NativeAdrenoPublish.cpp calls the weak Sheng scheduler hook on non-compositor submissions. A real
 * definition in the integrated Sheng edge-prime patch overrides this fallback; without it the hook is an absent optional
 * notification, so do nothing. */
WEAK_DEFAULT void sheng_sched_note_gpu_client_thread(void)
{
}

/* Sheng R8-R12 CPU/GPU probes: hardware keyboard-cover counters (KeyboardCover.cpp is not built on NX) and the legacy
 * display wait timestamp (GPU DCVS display-top option is off by default). Zero defaults when absent. */
WEAK_DEFAULT volatile int32_t native_keyboard_hid_stats[6];
WEAK_DEFAULT volatile uint64_t native_legacy_last_display_wait;

/* package/LegacyDisplayProbe.cpp and package/ShengDp.cpp: the macOS external USB-C DisplayPort subclass
 * (ShengExternalDisplay.cpp) is not built for iPadOS/NX, where DPU 9 is disabled. Answer like the absent optional
 * component: no class constructor, no allocated display, zero stats. */
WEAK_DEFAULT void sheng_external_display_static_init(void) __asm__("__GLOBAL__sub_I_ShengExternalDisplay.cpp");
WEAK_DEFAULT void sheng_external_display_static_init(void)
{
}

WEAK_DEFAULT void *sheng_external_display_allocate(void)
{
    return 0;
}

WEAK_DEFAULT void sheng_ext_display_stats(uint32_t out[12])
{
    if (out) {
        for (unsigned i = 0; i < 12; ++i) out[i] = 0;
    }
}

/* The upstream ShengLed.cpp drives the Xiaomi Pad front privacy green LED over PM8550 SPMI LPG/TRILED.
 * NX729J has its own AW22xxx RGB LED probe (Nx729jLedProbe.cpp.inc, included by ButtonProbe.cpp) and does not
 * build that board LED driver; answer the optional hooks as absent. */
WEAK_DEFAULT void sheng_led_probe(void)
{
}

WEAK_DEFAULT void sheng_led_refresh(void)
{
}

/* NX729J does not use the upstream UniXNU-sheng Xiaomi Pad peripherals trimmed from this board archive:
 * the Iris VPU/VideoToolbox transport, USB XDCI/XHCI UCSI stack, keyboard cover/VTL keyboard, FPC1020
 * fingerprint, display-standby/DP/DPU9 backend, panel power, power-policy/sleep controller, board clock,
 * GPU memory-pool probe, and Novatek touch controller/firmware. Their bridge code in the retained upstream
 * drivers is imported weakly; define weak zeros/no-ops so the static arm64e kernel link resolves them while
 * callers observe the same absent-optional-device behavior as the iPadOS 17 board build. */
#include <stddef.h>

WEAK_DEFAULT volatile uint32_t native_external_display_active;
WEAK_DEFAULT volatile uint32_t sheng_power_mode;
WEAK_DEFAULT volatile uint32_t sheng_pm_settings_mask;
WEAK_DEFAULT volatile uint32_t sheng_charge_limit_pct;
WEAK_DEFAULT volatile uint32_t sheng_kb_backlight_level;
WEAK_DEFAULT volatile uint32_t sheng_led_mode;
WEAK_DEFAULT volatile int32_t sheng_power_policy_stats[4];
WEAK_DEFAULT volatile uint32_t vt_host_sessions;
WEAK_DEFAULT volatile uint32_t vt_host_frames_in;
WEAK_DEFAULT volatile uint32_t vt_host_frames_out;
WEAK_DEFAULT volatile uint32_t vt_host_frames_dropped;
WEAK_DEFAULT volatile uint32_t vt_host_errors;
WEAK_DEFAULT volatile uint32_t vt_host_error_stage;
WEAK_DEFAULT volatile uint32_t vt_paravirt_stage;
WEAK_DEFAULT volatile uint32_t vt_paravirt_opens;
WEAK_DEFAULT volatile uint32_t vt_paravirt_messages;
WEAK_DEFAULT volatile uint32_t vt_paravirt_refused;

WEAK_DEFAULT bool native_dpu_ubwc_ready(void)
{
    return false;
}

WEAK_DEFAULT bool native_dpu_retain_ubwc_companion(uint64_t anchor_pa, void **out_comp, uint32_t *total,
                                                    uint32_t *offset, uint32_t *pitch, uint32_t *flag)
{
    (void)anchor_pa;
    if (out_comp) *out_comp = 0;
    if (total) *total = 0;
    if (offset) *offset = 0;
    if (pitch) *pitch = 0;
    if (flag) *flag = 0;
    return false;
}

/* package/ShengDpu9Backend.cpp is not linked on NX (dpu9=0). Its UBWC registry is empty there, and
 * native_dpu_ubwc_companion_matches() answers "matches" unless the caller holds an active companion.
 * Return the same value so NativeLegacyDisplay directSlot() can reuse its mapped slots instead of
 * treating every surface as stale and remapping every swap (r310: 2,504 mappings for 2,506 swaps). */
WEAK_DEFAULT bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa, const void *comp_desc, bool cur_active)
{
    (void)anchor_pa;
    (void)comp_desc;
    return !cur_active;
}

WEAK_DEFAULT void native_dpu_set_scanout_slot(unsigned slot, uint64_t physical)
{
    (void)slot;
    (void)physical;
}

WEAK_DEFAULT void qcom_dwc3_vbus(int online)
{
    (void)online;
}

WEAK_DEFAULT bool qcom_ucsi_connection(uint32_t *generation, uint32_t *status)
{
    if (generation) *generation = 0;
    if (status) *status = 0;
    return false;
}

WEAK_DEFAULT int qcom_ucsi_data_host(void)
{
    return -95;
}

WEAK_DEFAULT bool qcom_ucsi_polling(void)
{
    return false;
}

WEAK_DEFAULT uint32_t qcom_ucsi_receive(const uint8_t *data, uint32_t length, uint8_t *out)
{
    (void)data;
    (void)length;
    (void)out;
    return 0;
}

WEAK_DEFAULT uint32_t qcom_ucsi_request_data_host(uint8_t *out)
{
    (void)out;
    return 0;
}

WEAK_DEFAULT uint32_t qcom_ucsi_start(uint8_t *out)
{
    (void)out;
    return 0;
}

WEAK_DEFAULT uint32_t qcom_ucsi_tick(uint8_t *out)
{
    (void)out;
    return 0;
}

WEAK_DEFAULT void sheng_board_clock_probe(void)
{
}

WEAK_DEFAULT int sheng_display_standby_control(int set, int value)
{
    (void)set;
    (void)value;
    return -1;
}

WEAK_DEFAULT int sheng_display_standby_diag_row(unsigned index, char *row, size_t size)
{
    (void)index;
    if (row && size) row[0] = 0;
    return 0;
}

WEAK_DEFAULT void sheng_display_standby_notify(bool off)
{
    (void)off;
}

WEAK_DEFAULT void sheng_display_standby_probe(void)
{
}

WEAK_DEFAULT bool sheng_display_standby_wait_awake(void)
{
    return true;
}

WEAK_DEFAULT uint32_t sheng_dp_altmode_receive(const uint8_t *data, uint32_t length, uint8_t *out)
{
    (void)data;
    (void)length;
    (void)out;
    return 0;
}

WEAK_DEFAULT uint32_t sheng_dp_altmode_start(uint8_t *out)
{
    (void)out;
    return 0;
}

WEAK_DEFAULT int sheng_dp_control(int set, int value)
{
    (void)set;
    (void)value;
    return -1;
}

WEAK_DEFAULT size_t sheng_dp_format_report(char *out, size_t capacity)
{
    if (out && capacity) out[0] = 0;
    return 0;
}

WEAK_DEFAULT bool sheng_dp_is_active(void)
{
    return false;
}

/* ShengDpu9Backend.cpp asks whether the external DP output owns DMA4/DMA5.
 * NX links the DPU9 backend for panel multi-layer scanout but not ShengDp.cpp,
 * so the external DP is absent and must report inactive. */
WEAK_DEFAULT bool sheng_dp_dpu_is_active(void)
{
    return false;
}

WEAK_DEFAULT void sheng_dp_probe(void)
{
}

WEAK_DEFAULT void sheng_dpu9_backend_probe(void)
{
}

WEAK_DEFAULT void sheng_dpu_vblank_arm(bool enable)
{
    (void)enable;
}

WEAK_DEFAULT uint64_t sheng_dpu_vblank_last_abs(void)
{
    return 0;
}

WEAK_DEFAULT int sheng_dpu_vblank_register(void (*callback)(void *), void *context)
{
    (void)callback;
    (void)context;
    return -1;
}

WEAK_DEFAULT void sheng_fingerprint_probe(void)
{
}

WEAK_DEFAULT int sheng_fp_status_text(char *out, size_t capacity)
{
    if (out && capacity) out[0] = 0;
    return 0;
}

WEAK_DEFAULT void sheng_gpu_pool_probe(void)
{
}

WEAK_DEFAULT void sheng_kb_backlight_apply(uint32_t level)
{
    (void)level;
}

WEAK_DEFAULT void sheng_kb_mic_led_sync(void)
{
}

WEAK_DEFAULT void sheng_keyboard_probe(void)
{
}

WEAK_DEFAULT int sheng_panel_power_control(int set, int value)
{
    (void)set;
    (void)value;
    return -1;
}

WEAK_DEFAULT int sheng_panel_power_stats(uint32_t out[8])
{
    if (out) {
        for (unsigned i = 0; i < 8; ++i) out[i] = 0;
    }
    return 0;
}

WEAK_DEFAULT void sheng_power_policy_set_ac(int connected)
{
    (void)connected;
}

WEAK_DEFAULT void sheng_power_policy_set_mode(uint32_t mode, int from_userspace)
{
    (void)mode;
    (void)from_userspace;
}

WEAK_DEFAULT void sheng_sleep_probe(void)
{
}

WEAK_DEFAULT void sheng_usb_probe(void)
{
}

WEAK_DEFAULT void sheng_video_probe(void)
{
}

/* r324: weak defaults for upstream sheng IPC/display/ALS/diagnostic hooks whose providers are
 * NX729J board-absent or not linked (upstream sheng supplies them from QcomDwc3, Novatek touch,
 * KeyboardProbe, ShengDpu9Backend and the macOS-only ALS HID service). A real definition wins. */
WEAK_DEFAULT volatile int32_t native_als_hid_stats[8];
WEAK_DEFAULT volatile uint32_t native_dpu9_live_diag[16];
WEAK_DEFAULT volatile uint32_t native_keyboard_lid_closed;
WEAK_DEFAULT volatile uint32_t native_touch_detect[3];
WEAK_DEFAULT volatile uint32_t native_touch_filter[5];
WEAK_DEFAULT uint32_t native_touch_pin_level(void) { return 2u; }
WEAK_DEFAULT int sheng_als_hid_active(void) { return 0; }
WEAK_DEFAULT void sheng_als_hid_report_lux(uint32_t mlux) { (void)mlux; }
WEAK_DEFAULT bool native_dpu_query_ubwc_surface(uint64_t anchor_pa, uint32_t *total, uint32_t *offset,
                                                  uint32_t *pitch, uint32_t *flag)
{
    (void)anchor_pa;
    if (total) *total = 0u;
    if (offset) *offset = 0u;
    if (pitch) *pitch = 0u;
    if (flag) *flag = 0u;
    return true;
}
WEAK_DEFAULT size_t qcom_dwc3_format_diag(char *out, size_t capacity)
{
    if (out && capacity) out[0] = 0;
    return 0u;
}
WEAK_DEFAULT bool sheng_dp_altmode_is_acked(void) { return false; }
WEAK_DEFAULT void sheng_dp_altmode_note_sent(uint32_t retries) { (void)retries; }
WEAK_DEFAULT void sheng_dp_altmode_reset_link(void) {}
