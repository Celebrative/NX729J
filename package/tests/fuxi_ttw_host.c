// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for package/FuxiTapToWakeCore.h (NX729J single-tap wake).
// One clean single-finger press + lift must wake immediately after sleep; no second tap.
#include <assert.h>
#include <stdio.h>
#include "../FuxiTapToWakeCore.h"

int main(void) {
    const int32_t cx = 15000, cy = 10000;
    fuxi_ttw_state_t st;
    fuxi_ttw_init(&st, 1u);

    // 1. Awake touches pass through normally.
    assert(fuxi_ttw_on_touch_xy(&st, 0u, 1u, cx, cy, 1000000000ULL) == FUXI_TTW_PASS_THROUGH);
    assert(st.wake_pulses == 0u && st.suppressed_reports == 0u);

    // 2. Display sleeps while a finger is still touching; lifting it does not wake.
    fuxi_ttw_on_display_power(&st, 0u, 2000000000ULL, 1u);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 1u, cx, cy, 2100000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 0u, 0, 0, 2200000000ULL) == FUXI_TTW_SUPPRESS);
    assert(st.wake_pulses == 0u);

    // 3. A clean single tap immediately after the display turns off wakes on the first lift.
    assert(fuxi_ttw_on_touch_xy(&st, 0u, 1u, cx, cy, 2210000000ULL) == FUXI_TTW_SUPPRESS);
    assert(st.wake_pulses == 0u);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 1u, cx + 100, cy - 80, 2250000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 0u, 0, 0, 2280000000ULL) == FUXI_TTW_WAKE);
    assert(st.wake_pulses == 1u);

    // 4. Second tap inside 1200 ms debounce does NOT double-wake.
    assert(fuxi_ttw_on_touch_xy(&st, 0u, 1u, cx, cy, 2400000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 0u, 0, 0, 2460000000ULL) == FUXI_TTW_SUPPRESS);
    assert(st.wake_pulses == 1u);

    // 5. After 1200 ms cooldown (if display stayed off), a fresh single tap wakes again.
    assert(fuxi_ttw_on_touch_xy(&st, 0u, 1u, cx, cy, 3700000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 1u, cx, cy, 3740000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 0u, 0, 0, 3770000000ULL) == FUXI_TTW_WAKE);
    assert(st.wake_pulses == 2u);

    // 6. Display wakes -> normal multitouch resumes immediately.
    fuxi_ttw_on_display_power(&st, 1u, 3780000000ULL, 0u);
    assert(fuxi_ttw_on_touch_xy(&st, 0u, 1u, cx, cy, 3790000000ULL) == FUXI_TTW_PASS_THROUGH);

    // 7. Swipe, long hold, bezel, multi-finger and ultra-brief contacts never wake.
    fuxi_ttw_init(&st, 1u);
    fuxi_ttw_on_display_power(&st, 0u, 1000000000ULL, 0u);
    assert(fuxi_ttw_on_touch_xy(&st, 0u, 1u, cx, cy, 1100000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 1u, cx + 2500, cy, 1150000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 0u, 0, 0, 1180000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 0u, 1u, cx, cy, 1300000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 1u, cx, cy, 1400000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 0u, 0, 0, 1650000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 0u, 1u, 400, cy, 1800000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 0u, 0, 0, 1860000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 0u, 1u, cx, cy, 2000000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 2u, cx, cy, 2030000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 2u, 1u, cx, cy, 2060000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 0u, 0, 0, 2090000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 0u, 1u, cx, cy, 2500000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 0u, 0, 0, 2505000000ULL) == FUXI_TTW_SUPPRESS);
    assert(st.wake_pulses == 0u);

    // 8. Disabled mode suppresses asleep touches without waking.
    fuxi_ttw_init(&st, 0u);
    fuxi_ttw_on_display_power(&st, 0u, 1000000000ULL, 0u);
    assert(fuxi_ttw_on_touch_xy(&st, 0u, 1u, cx, cy, 3000000000ULL) == FUXI_TTW_SUPPRESS);
    assert(fuxi_ttw_on_touch_xy(&st, 1u, 0u, 0, 0, 3080000000ULL) == FUXI_TTW_SUPPRESS);
    assert(st.wake_pulses == 0u);

    printf("fuxi_ttw_host: PASS\n");
    return 0;
}
