/* SPDX-License-Identifier: GPL-3.0-only */
#define CF_BLE_UI_FIXTURE "../../tests/cf_ble_ui_fixture.h"
#define CF_USB_HOST_TEST_MAIN usb_test_unused
#include "cf_usb_host_integration_test.c"
static void hold_save(uint32_t ms) { web_buttons(1u << EMU_B_SAVE); web_step(ms); web_buttons(0); web_step(40); }
static void test_phone_peer(void)
{
    char line[40];
    const char *hint = 0;
    uint32_t unlinks = bt_model.unlink, forgets = bt_model.forget;
    bt_model_peer = bt_model.ready = 1;
    bt_model_name = "MacBook Pro";
    assert(cv_bt_peer_lines(line, &hint));
    assert(!strcmp(line, "connected: MacBook Pro"));
    assert(!strcmp(hint, "hold [SAVE] to disconnect"));
    assert(fb_text_w(&CF_FONT_UI, line, 1) <= 200);
    assert(chip_text(0, 0, hint, FL_INK2, 0) <= 200);
    bt_model_name = "WWWWWWWWWWWWWWWWWWWW"; /* 20 wide characters must ellipsize by pixels */
    assert(cv_bt_peer_lines(line, &hint));
    assert(strstr(line, "...") && fb_text_w(&CF_FONT_UI, line, 1) <= 200);
    assert(!strncmp(line, "connected: W", 12));
    bt_model_name = 0;
    assert(cv_bt_peer_lines(line, &hint));
    assert(!strcmp(line, "connected: phone or computer"));
    assert(fb_text_w(&CF_FONT_UI, line, 1) <= 200);
    bt_model.ready = 0; /* a connected peer still setting up MIDI is also releasable */
    cf_bt_action = CFBT_KEEP;
    assert(cf_bt_can_run());
    hold_save(400);
    assert(bt_model.unlink == unlinks && !cf_bt_hold);
    for (uint32_t a = 0; a < CFBT_NACTION; a++) {
        cf_bt_action = a;
        bt_model_free_until = 0;
        bt_model_peer = 1;
        assert(cf_bt_can_run() && cf_bt_hold_ms() == 1000u);
        hold_save(1100);
        assert(bt_model.unlink == ++unlinks && !cf_ble_peer_connected());
        assert(bt_model.forget == forgets);
        assert(cf_ble_free_seconds() == 30u);
        assert(cv_bt_peer_lines(line, &hint) && !strcmp(line, "free for 30 s"));
        assert(!strcmp(hint, "connect your other device now"));
        /* Fixed hint uses the 216 px illustration width; peer names have the 200 px cap. */
        assert(chip_text(0, 0, hint, FL_INK2, 0) <= 216);
    }
    web_step(25000);
    assert(cf_ble_free_seconds() == 5u);
    assert(cv_bt_peer_lines(line, &hint) && !strcmp(line, "free for 5 s"));
    web_step(5000);
    assert(!cf_ble_free_seconds() && !cv_bt_peer_lines(line, &hint));
    /* A disappearing peer must cancel the hold, never turn it into Forget. */
    bt_model_peer = 1;
    cf_bt_action = CFBT_FORGET;
    web_buttons(1u << EMU_B_SAVE); web_step(400);
    bt_model_peer = 0;
    web_step(2200); web_buttons(0); web_step(40);
    assert(!cf_bt_hold && bt_model.forget == forgets && bt_model.unlink == unlinks);
    puts("PASS BLE peer UI: names, pixel fit, fallback, SAVE all actions, cancellation, 30/5/0 countdown");
}
int main(int argc, char **argv)
{
    web_boot(); web_step(1600); bt_model.running = 1; bt_model.count = 2;
    button(EMU_B_GLO); turn(EMU_E_SELECT, GLO_OTG); turn(EMU_E_K2, 2); turn(EMU_E_K2, 1);
    assert(cf_ble_mode() == CF_BLE_KEYBOARD && cf_bt_action == CFBT_CONNECT);
    cf_knob_t k; ui_knob_info(1, &k); assert(!strcmp(k.name, "BLE"));
    ui_knob_info(3, &k); assert(!strcmp(k.name, "ACTION") && !strcmp(k.val, "Connect"));
    assert(!bt_model.connect && !bt_model.scan && !bt_model.unlink && !bt_model.forget);
    if (argc > 1) shot(argv[1]);
    hold_save(400); assert(!bt_model.connect && !cf_bt_hold); /* tap/early release never acts */
    web_buttons(1u << EMU_B_SAVE); web_step(400); turn(EMU_E_K3, 1); web_step(1200);
    assert(!bt_model.connect); web_buttons(0); web_step(40); /* selection changed mid-hold */
    bt_model_status = "Connecting"; assert(!cf_bt_can_run());
    hold_save(1100); assert(!bt_model.connect); bt_model_status = 0;
    hold_save(1100); assert(bt_model.connect == 1 && bt_model.ready);
    turn(EMU_E_K4, 1); turn(EMU_E_K4, 1); assert(cf_bt_action == CFBT_UNLINK && !bt_model.unlink);
    bt_model_status = "Connecting"; assert(cf_bt_can_run());
    web_step(2000); if (argc > 4) shot(argv[4]); /* Unlink guidance must override Connecting */
    hold_save(1100); assert(bt_model.unlink == 1); bt_model_status = 0;
    turn(EMU_E_K4, 1); assert(cf_bt_action == CFBT_FORGET && !bt_model.forget);
    bt_model_passkey = 812345; bt_model_status = "Pairing / MIDI setup";
    web_step(2000); if (argc > 3) shot(argv[3]); /* Forget guidance must override the passkey */
    web_buttons(1u << EMU_B_SAVE); web_step(1200); assert(!bt_model.forget);
    web_step(1000); assert(bt_model.forget == 1); web_step(2200); assert(bt_model.forget == 1);
    web_buttons(0); web_step(40); bt_model_passkey = CF_BLE_NO_PASSKEY; bt_model_status = 0;
    web_buttons(1u << EMU_B_SAVE); web_step(400); button(EMU_B_HOME); web_step(2200);
    assert(bt_model.forget == 1 && !cf_bt_hold); /* leaving page cancels */
    button(EMU_B_GLO); turn(EMU_E_K2, -1); assert(cf_ble_mode() == CF_BLE_VISIBLE);
    ui_knob_info(1, &k); assert(!strcmp(k.val, "Phone/PC"));
    web_step(2000); if (argc > 2) shot(argv[2]);
    usb.config = 0;
    cf_uh_drop_hint = 1;
    assert(!strcmp(cf_usb_host_alert(), "USB link lost"));
    assert(fb_text_w(&CF_FONT_UI, cf_usb_host_alert(), 1) <= 200);
    assert(chip_text(0, 0, "check power and USB cable", FL_INK2, 0) <= 216);
    web_step(300); if (argc > 5) shot(argv[5]);
    assert(cf_ble_mode() == CF_BLE_VISIBLE && !cf_bt_hold);
    bt_model_passkey = 812345;
    web_step(300); if (argc > 6) shot(argv[6]);
    bt_model_passkey = CF_BLE_NO_PASSKEY;
    usb.config = 1;
    assert(!cf_usb_host_alert());
    cf_uh_drop_hint = 0;
    test_phone_peer();
    puts("PASS BLE UI: labels, choose without action, SAVE hold, cancellation, one-shot forget, phone mode");
    return 0;
}
