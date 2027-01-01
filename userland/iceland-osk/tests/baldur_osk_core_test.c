// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for BaldurOskCore.h (physical keyboard detection, dynamic volume keys,
// 9-dot pattern midpoint auto-insertion, PBKDF2-SHA256 verification, lockout tiers, and
// refresh-rate-preserving HiDPI display mode selection).
#include "../BaldurOskCore.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void testPhysicalKeyboardClassifier(void) {
    // 1. Self virtual keyboard (BaldurVirtualKbdHID 0x0627:0x0001) MUST be excluded
    BaldurHidKeyboardInfo selfVkbd = {
        0x0627, 0x0001, 0x01, 0x06, -1, false, "USB", "Baldur Virtual Keyboard", "BaldurVkbd0"
    };
    assert(!baldur_is_physical_external_keyboard(&selfVkbd));

    // 2. Virtual keyboard control HID (0x1af4:0x4b42) MUST be excluded (even if usage forged)
    BaldurHidKeyboardInfo ctrl = {
        0x1af4, 0x4b42, 0x01, 0x06, -1, false, "SPI", "Baldur Keyboard Control", "BaldurVkbdCtrl0"
    };
    assert(!baldur_is_physical_external_keyboard(&ctrl));

    // 3. BaldurButtons (0x1af4:0x5042) MUST be excluded
    BaldurHidKeyboardInfo btns = {
        0x1af4, 0x5042, 0x0c, 0x01, -1, false, "SPMI", "Baldur Buttons", ""
    };
    assert(!baldur_is_physical_external_keyboard(&btns));
    btns.primaryUsagePage = 0x01;
    btns.primaryUsage = 0x06;
    assert(!baldur_is_physical_external_keyboard(&btns));

    // 4. Composite gaming mouse macro endpoint (live hardware: MCHOSE A7 V2 Pro, BootProtocol=0 + mouse sibling)
    BaldurHidKeyboardInfo gamingMouseMacro = {
        0x3837, 0x100a, 0x01, 0x06, 0, true, "USB", "MCHOSE A7 V2 Pro", "0123456789"
    };
    assert(!baldur_is_physical_external_keyboard(&gamingMouseMacro));

    // 5. Real USB physical keyboard (even though Sm8750UsbHost sets Built-In=Yes) -> MUST count!
    BaldurHidKeyboardInfo usbKbd = {
        0x3434, 0x0404, 0x01, 0x06, 1, false, "USB", "Keychron K2 Pro", ""
    };
    assert(baldur_is_physical_external_keyboard(&usbKbd));

    // 6. Standalone NKRO USB keyboard (BootProtocol=0, no mouse sibling) -> MUST count!
    BaldurHidKeyboardInfo nkroUsb = {
        0xfeed, 0x1234, 0x01, 0x06, 0, false, "USB", "Custom QMK", ""
    };
    assert(baldur_is_physical_external_keyboard(&nkroUsb));

    // 7. Wireless keyboard+mouse combo dongle with BootProtocol=1 -> MUST count!
    BaldurHidKeyboardInfo logiCombo = {
        0x046d, 0xc52b, 0x01, 0x06, 1, true, "USB", "USB Receiver", ""
    };
    assert(baldur_is_physical_external_keyboard(&logiCombo));

    // 8. Real Bluetooth / BLE keyboard -> MUST count!
    BaldurHidKeyboardInfo btKbd = {
        0x05ac, 0x029c, 0x01, 0x06, -1, false, "Bluetooth Low Energy", "Magic Keyboard", ""
    };
    assert(baldur_is_physical_external_keyboard(&btKbd));

    // 9. BLE Stylus / Pencil -> MUST be excluded!
    BaldurHidKeyboardInfo pen = {
        0x17ef, 0x6001, 0x01, 0x06, -1, false, "Bluetooth Low Energy", "Lenovo Tab Pencil", ""
    };
    assert(!baldur_is_physical_external_keyboard(&pen));

    // 10. Non-keyboard primary usage (mouse) -> MUST be excluded!
    BaldurHidKeyboardInfo mouse = {
        0x046d, 0xb034, 0x01, 0x02, 2, false, "USB", "MX Master", ""
    };
    assert(!baldur_is_physical_external_keyboard(&mouse));
}

static void testDynamicVolumeKeys(void) {
    assert(baldur_normalize_rotation_deg(0) == 0);
    assert(baldur_normalize_rotation_deg(90) == 90);
    assert(baldur_normalize_rotation_deg(180) == 180);
    assert(baldur_normalize_rotation_deg(270) == 270);
    assert(baldur_normalize_rotation_deg(-90) == 270);
    assert(baldur_normalize_rotation_deg(450) == 90);

    // Dynamic enabled: 0 & 90 keep polarity, 180 & 270 invert polarity
    assert(!baldur_should_swap_volume_keys(0, true));
    assert(!baldur_should_swap_volume_keys(90, true));
    assert(baldur_should_swap_volume_keys(180, true));
    assert(baldur_should_swap_volume_keys(270, true));
    assert(baldur_apply_volume_delta(+1, 0, true) == +1);
    assert(baldur_apply_volume_delta(+1, 90, true) == +1);
    assert(baldur_apply_volume_delta(+1, 180, true) == -1);
    assert(baldur_apply_volume_delta(-1, 270, true) == +1);

    // Dynamic disabled: never swaps
    assert(!baldur_should_swap_volume_keys(180, false));
    assert(!baldur_should_swap_volume_keys(270, false));
    assert(baldur_apply_volume_delta(+1, 270, false) == +1);
}

static void testPatternMidpointsAndPin(void) {
    // Exact 8 collinear midpoint pairs
    assert(baldur_pattern_midpoint(0, 2) == 1 && baldur_pattern_midpoint(2, 0) == 1);
    assert(baldur_pattern_midpoint(0, 6) == 3 && baldur_pattern_midpoint(6, 0) == 3);
    assert(baldur_pattern_midpoint(0, 8) == 4 && baldur_pattern_midpoint(8, 0) == 4);
    assert(baldur_pattern_midpoint(1, 7) == 4 && baldur_pattern_midpoint(7, 1) == 4);
    assert(baldur_pattern_midpoint(2, 6) == 4 && baldur_pattern_midpoint(6, 2) == 4);
    assert(baldur_pattern_midpoint(2, 8) == 5 && baldur_pattern_midpoint(8, 2) == 5);
    assert(baldur_pattern_midpoint(3, 5) == 4 && baldur_pattern_midpoint(5, 3) == 4);
    assert(baldur_pattern_midpoint(6, 8) == 7 && baldur_pattern_midpoint(8, 6) == 7);
    // Knight moves / adjacents have no midpoint
    assert(baldur_pattern_midpoint(0, 5) == -1);
    assert(baldur_pattern_midpoint(0, 1) == -1);
    assert(baldur_pattern_midpoint(0, 4) == -1);

    // Auto-insertion sequence: 0 -> 2 -> 8 -> 6 becomes 0-1-2-5-8-7-6
    int nodes[9];
    int count = 0;
    assert(baldur_pattern_append_node(nodes, &count, 9, 0));
    assert(baldur_pattern_append_node(nodes, &count, 9, 2)); // auto-inserts 1
    assert(baldur_pattern_append_node(nodes, &count, 9, 8)); // auto-inserts 5
    assert(baldur_pattern_append_node(nodes, &count, 9, 6)); // auto-inserts 7
    assert(!baldur_pattern_append_node(nodes, &count, 9, 2)); // duplicate ignored
    char fmt[32];
    assert(baldur_pattern_format(nodes, count, fmt, sizeof(fmt)));
    assert(strcmp(fmt, "0-1-2-5-8-7-6") == 0);

    // PIN validation
    assert(baldur_pin_valid("1234"));
    assert(baldur_pin_valid("000000"));
    assert(!baldur_pin_valid("123"));
    assert(!baldur_pin_valid("12a4"));
    assert(!baldur_pin_valid("123456789"));
}

static void testCryptoAndLockout(void) {
    // RFC 6070 PBKDF2-HMAC-SHA256 test vector: password="password", salt="salt", c=1
    // Expected: 120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b
    uint8_t dk[32];
    char hex[65];
    baldur_pbkdf2_sha256((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 1, dk);
    baldur_hex_encode(dk, 32, hex);
    assert(strcmp(hex, "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b") == 0);

    // Round-trip hex decode + constant-time equal
    uint8_t dk2[32];
    assert(baldur_hex_decode(hex, dk2, 32));
    assert(baldur_ct_equal(dk, dk2, 32));
    dk2[15] ^= 1u;
    assert(!baldur_ct_equal(dk, dk2, 32));

    // Lockout tiers: 5 -> 30s, 8 -> 300s, 10 -> forceNativePassword
    BaldurLockoutState st = {0, 0, false};
    int64_t t = 1000;
    for (int i = 0; i < 4; ++i) {
        BaldurLockoutDecision d = baldur_lockout_record_fail(&st, t);
        assert(d.allowed && d.triesUntilNextLock == (uint32_t)(4 - i));
    }
    BaldurLockoutDecision d5 = baldur_lockout_record_fail(&st, t);
    assert(!d5.allowed && d5.cooldownRemaining == 30 && !d5.forceNativePassword);
    // After 30s cooldown expires
    BaldurLockoutDecision after30 = baldur_lockout_evaluate(&st, t + 30);
    assert(after30.allowed && after30.triesUntilNextLock == 3);
    baldur_lockout_record_fail(&st, t + 30); // #6
    baldur_lockout_record_fail(&st, t + 30); // #7
    BaldurLockoutDecision d8 = baldur_lockout_record_fail(&st, t + 30); // #8
    assert(!d8.allowed && d8.cooldownRemaining == 300 && !d8.forceNativePassword);
    baldur_lockout_record_fail(&st, t + 400); // #9
    BaldurLockoutDecision d10 = baldur_lockout_record_fail(&st, t + 400); // #10
    assert(!d10.allowed && d10.forceNativePassword);
    baldur_lockout_record_success(&st);
    BaldurLockoutDecision reset = baldur_lockout_evaluate(&st, t + 400);
    assert(reset.allowed && reset.failCount == 0 && !reset.forceNativePassword);
}

static void testDisplayModeSelectionPreservesRefreshRate(void) {
    // 60 Hz appears BEFORE 165 Hz in CGDisplayCopyAllDisplayModes list
    const BaldurDisplayModeDesc modes[] = {
        { 1520, 952, 3040,  60.0 },
        { 1520, 952, 3040,  90.0 },
        { 1520, 952, 3040, 120.0 },
        { 1520, 952, 3040, 165.0 },
        { 1216, 762, 2432,  60.0 },
        { 1216, 762, 2432, 165.0 },
    };
    // Preserves 165 Hz when applying 200% scale in landscape
    assert(baldur_select_display_mode(modes, 6, true, 200, 165.0) == 3);
    // Preserves 90 Hz when user selected 90 Hz
    assert(baldur_select_display_mode(modes, 6, true, 200, 90.0) == 1);
    // Defaults to highest refresh rate when preferredHz == 0
    assert(baldur_select_display_mode(modes, 6, true, 200, 0.0) == 3);
    // Switching to 250% preserves 165 Hz
    assert(baldur_select_display_mode(modes, 6, true, 250, 165.0) == 5);

    // OnePlus Pad 4 (3392x2400 landscape, 200% HiDPI -> 1696x1200)
    const BaldurDisplayModeDesc opdModesLand[] = {
        { 1696, 1200, 3392,  60.0 },
        { 1696, 1200, 3392, 120.0 },
        { 1696, 1200, 3392, 144.0 },
        { 3392, 2400, 3392,  60.0 },
        { 3392, 2400, 3392, 144.0 },
    };
    assert(baldur_select_display_mode(opdModesLand, 5, true, 200, 144.0) == 2);
    assert(baldur_select_display_mode(opdModesLand, 5, true, 200, 120.0) == 1);
    assert(baldur_select_display_mode(opdModesLand, 5, true, 200,  60.0) == 0);
    assert(baldur_select_display_mode(opdModesLand, 5, true, 100, 144.0) == 4);

    // OnePlus Pad 4 portrait (2400x3392, HiDPI-only list fallback -> 1200x1696)
    const BaldurDisplayModeDesc opdModesPort[] = {
        { 1200, 1696, 2400,  60.0 },
        { 1200, 1696, 2400, 120.0 },
        { 1200, 1696, 2400, 144.0 },
    };
    assert(baldur_select_display_mode(opdModesPort, 3, false, 200, 144.0) == 2);
    assert(baldur_select_display_mode(opdModesPort, 3, false, 200, 120.0) == 1);
    assert(baldur_select_display_mode(opdModesPort, 3, false, 200,  60.0) == 0);
}

static void testControlCenterScrollAndPan(void) {
    // 1. Clamping when content fits viewport -> always 0
    assert(baldur_cc_clamp_scroll(50.0, 624.0, 700.0) == 0.0);
    assert(baldur_cc_clamp_scroll(-10.0, 624.0, 500.0) == 0.0);
    assert(baldur_cc_clamp_scroll(200.0, 624.0, 500.0) == 124.0);
    assert(baldur_cc_clamp_scroll(60.0, 624.0, 500.0) == 60.0);

    // 2. Scroll wheel: discrete mouse wheel down (negative scrollingDeltaY) scrolls down (+scrollY)
    double y = baldur_cc_apply_scroll_wheel(0.0, 624.0, 500.0, -3.0, 0.0, false);
    assert(fabs(y - 60.0) < 1e-6);
    // Discrete wheel down past bottom clamps at maxScrollY (124)
    y = baldur_cc_apply_scroll_wheel(y, 624.0, 500.0, -10.0, 0.0, false);
    assert(fabs(y - 124.0) < 1e-6);
    // Legacy deltaY fallback when scrollingDeltaY is 0
    y = baldur_cc_apply_scroll_wheel(y, 624.0, 500.0, 0.0, +2.0, false);
    assert(fabs(y - 84.0) < 1e-6);
    // Precise trackpad delta in points
    y = baldur_cc_apply_scroll_wheel(y, 624.0, 500.0, -14.5, 0.0, true);
    assert(fabs(y - 98.5) < 1e-6);
    // Wheel up clamps at 0
    y = baldur_cc_apply_scroll_wheel(y, 624.0, 500.0, +200.0, 0.0, true);
    assert(fabs(y - 0.0) < 1e-6);

    // 3. Direct 1:1 touch drag in flipped container coords (+Y down):
    // Finger drags UP from y=400 to y=310 (dy=-90) -> scrollY increases by +90
    double ty = baldur_cc_apply_touch_pan(0.0, 400.0, 310.0, 624.0, 500.0);
    assert(fabs(ty - 90.0) < 1e-6);
    // Dragging further UP clamps at maxScrollY (124)
    ty = baldur_cc_apply_touch_pan(0.0, 400.0, 200.0, 624.0, 500.0);
    assert(fabs(ty - 124.0) < 1e-6);
    // Dragging finger DOWN from y=300 to y=370 (dy=+70) -> scrollY decreases by 70
    ty = baldur_cc_apply_touch_pan(100.0, 300.0, 370.0, 624.0, 500.0);
    assert(fabs(ty - 30.0) < 1e-6);

    // 4. Tap vs scroll vs slider disambiguation
    assert(baldur_cc_classify_pan(2.0, 4.0, false, true) == kBaldurPanUndecided);   // tap deadzone
    assert(baldur_cc_classify_pan(2.0, -10.0, false, true) == kBaldurPanScroll);   // vertical touch scroll
    assert(baldur_cc_classify_pan(12.0, 2.0, true, true) == kBaldurPanSlider);     // horizontal slider drag
    assert(baldur_cc_classify_pan(2.0, -12.0, true, true) == kBaldurPanScroll);    // vertical drag over slider scrolls
    assert(baldur_cc_classify_pan(1.0, 1.0, true, false) == kBaldurPanSlider);     // non-scrollable slider engages immediately

    // 5. Scrollbar thumb geometry
    double thumbY = 0.0, thumbH = 0.0;
    assert(!baldur_cc_scrollbar_thumb(0.0, 624.0, 624.0, 600.0, 28.0, &thumbY, &thumbH));
    assert(baldur_cc_scrollbar_thumb(0.0, 624.0, 500.0, 480.0, 28.0, &thumbY, &thumbH));
    assert(fabs(thumbY - 0.0) < 1e-6 && thumbH > 350.0 && thumbH < 400.0);
    double thumbBotY = 0.0, thumbBotH = 0.0;
    assert(baldur_cc_scrollbar_thumb(124.0, 624.0, 500.0, 480.0, 28.0, &thumbBotY, &thumbBotH));
    assert(fabs((thumbBotY + thumbBotH) - 480.0) < 1e-6);
}


static void testLayoutsGlassAndTrackpad(void) {
    // Enum normalization & cycling
    assert(baldur_osk_normalize_layout(-1) == kBaldurOskLayoutTablet);
    assert(baldur_osk_normalize_layout(99) == kBaldurOskLayoutTablet);
    assert(baldur_osk_normalize_layout(1) == kBaldurOskLayoutFullQwerty);
    assert(baldur_osk_next_layout(kBaldurOskLayoutTablet) == kBaldurOskLayoutFullQwerty);
    assert(baldur_osk_next_layout(kBaldurOskLayoutFullQwerty) == kBaldurOskLayoutPhone);
    assert(baldur_osk_next_layout(kBaldurOskLayoutPhone) == kBaldurOskLayoutSplit);
    assert(baldur_osk_next_layout(kBaldurOskLayoutSplit) == kBaldurOskLayoutTablet);
    assert(baldur_osk_normalize_glass_style(5) == kBaldurGlassLiquid);
    assert(baldur_osk_next_glass_style(kBaldurGlassLiquid) == kBaldurGlassClear);
    assert(baldur_osk_next_glass_style(kBaldurGlassClear) == kBaldurGlassDark);
    assert(baldur_osk_next_glass_style(kBaldurGlassDark) == kBaldurGlassLiquid);
    assert(baldur_osk_next_phone_snap(kBaldurPhoneSnapCenter) == kBaldurPhoneSnapLeft);
    assert(baldur_osk_next_phone_snap(kBaldurPhoneSnapLeft) == kBaldurPhoneSnapRight);
    assert(baldur_osk_next_phone_snap(kBaldurPhoneSnapRight) == kBaldurPhoneSnapCenter);
    assert(strcmp(baldur_osk_layout_name(kBaldurOskLayoutFullQwerty), "Full") == 0);
    assert(strcmp(baldur_osk_layout_name(kBaldurOskLayoutSplit), "Split") == 0);
    assert(strcmp(baldur_osk_glass_style_name(kBaldurGlassClear), "Clear") == 0);

    // Panel frames on OnePlus Pad 4 landscape (1696x1200 HiDPI)
    double x, y, w, h;
    baldur_osk_compute_panel_frame(kBaldurOskLayoutFullQwerty, true, kBaldurPhoneSnapCenter,
                                   0, 0, 1696, 1200, 0, 0, &x, &y, &w, &h);
    assert(fabs(w - 1672.0) < 1e-6 && h >= 300.0 && h <= 440.0);

    baldur_osk_compute_panel_frame(kBaldurOskLayoutFullQwerty, false, kBaldurPhoneSnapCenter,
                                   0, 0, 1696, 1200, 0, 0, &x, &y, &w, &h);
    assert(w >= 760.0 && w <= 1120.0 && h >= 320.0 && h <= 380.0);

    baldur_osk_compute_panel_frame(kBaldurOskLayoutTablet, true, kBaldurPhoneSnapCenter,
                                   0, 0, 1696, 1200, 0, 0, &x, &y, &w, &h);
    assert(fabs(w - 1672.0) < 1e-6 && h >= 250.0 && h <= 360.0);

    baldur_osk_compute_panel_frame(kBaldurOskLayoutPhone, false, kBaldurPhoneSnapLeft,
                                   0, 0, 1696, 1200, 0, 0, &x, &y, &w, &h);
    assert(w >= 320.0 && w <= 420.0 && fabs(x - 16.0) < 1e-6);

    baldur_osk_compute_panel_frame(kBaldurOskLayoutPhone, false, kBaldurPhoneSnapRight,
                                   0, 0, 1696, 1200, 0, 0, &x, &y, &w, &h);
    assert(fabs((x + w) - (1696.0 - 16.0)) < 1e-6);

    baldur_osk_compute_panel_frame(kBaldurOskLayoutPhone, false, kBaldurPhoneSnapCenter,
                                   0, 0, 1696, 1200, 0, 0, &x, &y, &w, &h);
    assert(fabs((x + w * 0.5) - 848.0) < 1e-6);

    baldur_osk_compute_panel_frame(kBaldurOskLayoutSplit, true, kBaldurPhoneSnapCenter,
                                   0, 0, 1696, 1200, 0, 0, &x, &y, &w, &h);
    assert(w <= 1180.0 && h >= 265.0 && h <= 310.0);
    // Resizable Split mode honors userW/userH and clamps safely
    baldur_osk_compute_panel_frame(kBaldurOskLayoutSplit, false, kBaldurPhoneSnapCenter,
                                   0, 0, 1696, 1200, 920, 340, &x, &y, &w, &h);
    assert(fabs(w - 920.0) < 1e-6 && fabs(h - 340.0) < 1e-6);
    baldur_osk_compute_panel_frame(kBaldurOskLayoutSplit, false, kBaldurPhoneSnapCenter,
                                   0, 0, 1696, 1200, 3000, 600, &x, &y, &w, &h);
    assert(fabs(w - 1672.0) < 1e-6 && fabs(h - 420.0) < 1e-6);
    assert(strcmp(baldur_osk_glass_style_name(kBaldurGlassLiquid), "Frosted") == 0);

    // Split halves symmetry and click-through center gap
    double lx, lw, rx, rw;
    baldur_osk_split_halves(w, 10.0, &lx, &lw, &rx, &rw);
    assert(fabs(lw - rw) < 1e-6);
    assert(rx - (lx + lw) >= 120.0);
    assert(baldur_osk_point_in_split_gap(w * 0.5, lx, lw, rx));
    assert(!baldur_osk_point_in_split_gap(lx + 10.0, lx, lw, rx));
    assert(!baldur_osk_point_in_split_gap(rx + 10.0, lx, lw, rx));

    // Trackpad acceleration & clamping
    double ox, oy;
    baldur_trackpad_apply_delta(100.0, 200.0, 1.0, 0.0, 1.0, 0.0, 0.0, 1695.0, 1199.0, &ox, &oy);
    assert(ox > 100.0 && ox < 101.0 && fabs(oy - 200.0) < 1e-6); // precision slow move
    baldur_trackpad_apply_delta(100.0, 200.0, 20.0, 0.0, 1.0, 0.0, 0.0, 1695.0, 1199.0, &ox, &oy);
    assert(ox > 130.0); // accelerated fast swipe
    baldur_trackpad_apply_delta(1690.0, 1195.0, 50.0, 50.0, 2.0, 0.0, 0.0, 1695.0, 1199.0, &ox, &oy);
    assert(fabs(ox - 1695.0) < 1e-6 && fabs(oy - 1199.0) < 1e-6);
    baldur_trackpad_apply_delta(5.0, 5.0, -50.0, -50.0, 2.0, 0.0, 0.0, 1695.0, 1199.0, &ox, &oy);
    assert(fabs(ox - 0.0) < 1e-6 && fabs(oy - 0.0) < 1e-6);

    // Shift enables special characters on non-letter double-function keys only
    assert(baldur_osk_is_shift_symbol_key("1", "!"));
    assert(baldur_osk_is_shift_symbol_key("-", "_"));
    assert(baldur_osk_is_shift_symbol_key(",", ";"));
    assert(baldur_osk_is_shift_symbol_key(".", ":"));
    assert(!baldur_osk_is_shift_symbol_key("q", "1"));
    assert(!baldur_osk_is_shift_symbol_key("a", "@"));
    assert(!baldur_osk_is_shift_symbol_key("a", NULL));
    assert(!baldur_osk_is_shift_symbol_key(NULL, "!"));
}

int main(void) {
    testPhysicalKeyboardClassifier();
    testDynamicVolumeKeys();
    testPatternMidpointsAndPin();
    testCryptoAndLockout();
    testDisplayModeSelectionPreservesRefreshRate();
    testControlCenterScrollAndPan();
    testLayoutsGlassAndTrackpad();
    printf("baldur_osk_core_test: all checks passed\n");
    return 0;
}
