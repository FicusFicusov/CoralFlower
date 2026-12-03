/* SPDX-License-Identifier: GPL-3.0-only */
#define CF_BLE_UI_FIXTURE "../../tests/cf_ble_ui_fixture.h"
#define CF_USB_HOST_TEST_MAIN usb_test_unused
#include "cf_usb_host_integration_test.c"
static void hold_save(uint32_t ms) { web_buttons(1u << EMU_B_SAVE); web_step(ms); web_buttons(0); web_step(40); }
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
    puts("PASS BLE UI: labels, choose without action, SAVE hold, cancellation, one-shot forget, phone mode");
    return 0;
}
