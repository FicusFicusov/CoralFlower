/* SPDX-License-Identifier: GPL-3.0-only */
/* Real instrument routing/UI with a simulated panel. Radio protocol/glue are
 * exercised separately by cf_ble_transport_test; this does not claim RF QA. */
#define CF_USB_HOST_TEST_MAIN usb_host_test_main
#include "cf_usb_host_integration_test.c"

static void ble_disconnect(void)
{
    ble_midi_lost = 1;
    cf_midi_in();
    assert(!ble_midi_lost && !midi_in_overflow && !panic_req);
}

int main(int argc, char **argv)
{
    assert(argc >= 2); web_boot(); web_step(1600);
    if (!strcmp(argv[1], "direct")) {
        cfp_cfg.notes_in = CF_NI_DIRECT;
        uint32_t ch = cfp_cfg.ch_chord;
        for (uint32_t first = 1; first <= 3; first++) {
            for (uint32_t j = 0; j < 3; j++) input(0x90u | ch, 60, 100, (first + j - 1u) % 3u + 1u);
            ble_disconnect();
            assert(cr_msource[0][60] == 3u && held_voice(0, 60));
            disconnect();
            assert(cr_msource[0][60] == 2u && held_voice(0, 60));
            input(0x80u | ch, 60, 0, 2);
            assert(!held_voice(0, 60));
        }
        input(0x90u | ch, 64, 100, 3);
        input(0xb0u | ch, 64, 127, 3); input(0x80u | ch, 64, 0, 3);
        input(0xe0u | ch, 127, 127, 3);
        assert(cr_mnote[0][64] & CR_MPED);
        sqp.on = 1; sqp.n = 1; sqp.note[0] = 64;
        trk_note_on(&trk[2], 72, 100);
        track_t layer = trk[2], drums = trk[3];
        assert(midi_enqueue_at(9u | (0x90u | ch) << 8 | 66u << 16 | 100u << 24, 3, fm1_ms - 8u));
        assert(midi_enqueue(9u | (0x90u | ch) << 8 | 67u << 16 | 100u << 24, 1));
        ble_disconnect();
        assert(!cr_mnote[0][64] && !cr_mnote[0][66] && cr_mnote[0][67]);
        assert(held_voice(0, 64) && !cr_mchan(0)->pedal && !cr_mchan(0)->bend);
        assert(!memcmp(&layer, &trk[2], sizeof layer) && !memcmp(&drums, &trk[3], sizeof drums));
        input(0xb0u | ch, 64, 127, 3); input(0xb0u | ch, 64, 127, 1);
        input(0xe0u | ch, 127, 127, 3); input(0xe0u | ch, 0, 70, 2);
        ble_disconnect(); assert(cr_mchan(0)->pedal && cr_mchan(0)->bend == 768);
        puts("PASS BLE Direct: 3-source overlap, sustain/controllers, stale input, sequencer and other parts");
    } else if (!strcmp(argv[1], "roots") || !strcmp(argv[1], "keys")) {
        cs.notes_in = cfp_cfg.notes_in = !strcmp(argv[1], "roots") ? CF_NI_ROOTS : CF_NI_KEYS;
        input(0x90, 60, 100, 1); input(0x90, 60, 100, 2); input(0x90, 60, 100, 3);
        input(0x90, 64, 100, 3); cf_xq_drain();
        input(0x90, 65, 100, 3); /* queued before disconnect */
        ble_disconnect();
        input(0x90, 66, 100, 3); /* new BLE connection before next UI frame */
        usb_midi_lost = 1; cf_midi_in(); /* separate boundary for USB */
        cf_xq_drain();
        assert(cu.xnote[60] && !cu.xnote[64] && !cu.xnote[65] && cu.xnote[66]);
        assert(cf_xsource[60] == 2u && cf_xsource[66] == 4u);
        input(0x80, 60, 0, 2); input(0x80, 66, 0, 3); cf_xq_drain();
        assert(!cu.xroots && !cu.xkeys);
        puts("PASS BLE Roots/Keys: independent disconnect boundaries and surviving TRS/USB/physical ownership");
    } else if (!strcmp(argv[1], "ui")) {
        cf_set_t before = cs;
        button(EMU_B_GLO); turn(EMU_E_SELECT, GLO_OTG);
        assert(fb_text_w(&CF_FONT_UI, "OTG & BLE", 2) <= 210);
        turn(EMU_E_K1, 1); turn(EMU_E_K2, 1);
        assert(cf_usb_host_wanted() && cf_ble_mode() == CF_BLE_VISIBLE && !cf_ble_ready());
        turn(EMU_E_K2, 1); assert(cf_ble_mode() == CF_BLE_KEYBOARD);
        turn(EMU_E_K3, 1); turn(EMU_E_K4, -1);
        assert(!cf_ble_ready() && !memcmp(&before, &cs, sizeof cs));
        if (argc > 2) shot(argv[2]);
        if (argc > 3) {
            FILE *f = fopen(argv[3], "wb"); assert(f);
            for (uint32_t n = 0; n < 28; n++) { web_step(80); assert(fwrite(emu_hal.lcd, sizeof emu_hal.lcd, 1, f) == 1); }
            assert(!fclose(f));
        }
        turn(EMU_E_K2, -1); turn(EMU_E_K2, -1);
        assert(cf_ble_mode() == CF_BLE_OFF && cf_usb_host_wanted());
        turn(EMU_E_SELECT, GLO_RESET - GLO_OTG); assert(cf_reset_page());
        puts("PASS OTG/Bluetooth UI: independent modes, disabled fake radio, title fit, settings and Reset preserved");
    } else if (!strcmp(argv[1], "storage")) {
        assert(OBJ_CFBLE == OBJ_CFTWK7 + 1);
        for (uint32_t obj = 0; obj < OBJ_CFBLE; obj++)
            for (uint32_t c = 0; c < 2; c++) {
                uint32_t at = st_sector(obj, c);
                assert(at != st_sector(OBJ_CFBLE, 0) && at != st_sector(OBJ_CFBLE, 1));
            }
        assert(st_sector(OBJ_CFBLE, 0) == 0xA0000 && st_sector(OBJ_CFBLE, 1) == 0xA1000);
        puts("PASS BLE storage: new object does not overlap any musical object or change their IDs");
    } else assert(!"unknown scenario");
    return 0;
}
