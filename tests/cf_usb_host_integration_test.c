/* SPDX-License-Identifier: GPL-3.0-only */
/* Real CoralFlower UI/MIDI/audio state, simulated panel and USB role.
 * No device timing or physical keyboard compatibility is inferred here.
 * cc -std=gnu11 -O1 -g -w -Itools/emu/web/compat -Ibuild/gen -Ifirmware/src
 *    tests/cf_usb_host_integration_test.c -o build/host/cf_usb_host_integration_test -lm
 * Run each scenario in a fresh process: ui, direct, shared, roots, keys, gates, auto. */
#include "../tools/emu/web/emu_web.c"
#include <assert.h>

/* Reuse the SIE fixture with the real UI/audio state and production policy. */
static int active_host_abort(void);
#define USB_HOST_EMBEDDED 1
#include "usb_host_test.c"
#define cf_usb_host_mode active_host_mode
#define cf_usb_host_wanted active_host_wanted
#define cf_usb_host_connected active_host_connected
#define cf_usb_host_events active_host_events
#define cf_usb_host_set active_host_set
#define cf_usb_host_controls_pending active_host_controls_pending
#define cf_usb_host_busy active_host_busy
#define cf_usb_host_abort active_host_abort
#define cf_usb_host_task active_host_task
#define cf_usb_host_status active_host_status
#define cf_usb_host_alert active_host_alert
#define cf_uh_buttons active_host_buttons
#include "../firmware/src/cf_usb_host.c"
#undef cf_usb_host_mode
#undef cf_usb_host_wanted
#undef cf_usb_host_connected
#undef cf_usb_host_events
#undef cf_usb_host_set
#undef cf_usb_host_controls_pending
#undef cf_usb_host_busy
#undef cf_usb_host_abort
#undef cf_usb_host_task
#undef cf_usb_host_status
#undef cf_usb_host_alert
#undef cf_uh_buttons

static void active_step(void)
{
    uint32_t before = fm1_ms, us = model_us;
    active_host_task(fm1_ms);
    assert((fm1_ms - before) * 1000u + model_us - us < 2000u);
}

static void button(uint32_t b)
{
    web_buttons(1u << b); web_step(25);
    web_buttons(0); web_step(25);
}
static void turn(uint32_t k, int n) { web_enc((int)k, n); web_step(40); }
static void input(uint32_t status, uint32_t n, uint32_t v, uint32_t source)
{
    assert(midi_enqueue((status >> 4) | status << 8 | n << 16 | v << 24, source));
    cf_midi_in();
}
static int held_voice(uint32_t p, uint32_t note)
{
    for (uint32_t v = 0; v < NVOICE; v++)
        if (trk[p].v[v].active && trk[p].v[v].note == note && trk[p].v[v].gate)
            return 1;
    return 0;
}
static void disconnect(void)
{
    usb_midi_lost = 1;
    cf_midi_in(); cf_xq_drain();
    assert(!usb_midi_lost && !midi_in_overflow && !panic_req);
}
static void shot(const char *path)
{
    if (!path) return;
    FILE *f = fopen(path, "wb"); assert(f);
    fprintf(f, "P6\n240 240\n255\n");
    for (uint32_t i = 0; i < 240u * 240u; i++) {
        uint16_t v = emu_hal.lcd[i], c = (uint16_t)(v >> 8 | v << 8);
        uint8_t rgb[3] = {(uint8_t)((c >> 11) * 255 / 31),
                          (uint8_t)(((c >> 5) & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31)};
        assert(fwrite(rgb, 1, 3, f) == 3);
    }
    assert(!fclose(f));
}

#ifndef CF_USB_HOST_TEST_MAIN
#define CF_USB_HOST_TEST_MAIN main
#endif
int CF_USB_HOST_TEST_MAIN(int argc, char **argv)
{
    assert(argc >= 2); web_boot(); web_step(1600);
    assert(cf_usb_host_mode() == CF_USB_AUTO && !cf_usb_host_wanted());
    if (!strcmp(argv[1], "ui")) {
        cf_set_t before = cs;
        button(EMU_B_GLO); turn(EMU_E_SELECT, GLO_OTG);
        assert(cu.scr == SCR_GLO && cu.page[SCR_GLO] == GLO_OTG);
        cf_knob_t initial; ui_knob_info(0, &initial);
        assert(!strcmp(initial.name, "USB") && !strcmp(initial.val, "Auto"));
        assert(!strcmp(cf_usb_host_status(), "Computer connected"));
        usb.config = 0;
        assert(!strcmp(cf_usb_host_status(), "Looking for keyboard"));
        turn(EMU_E_K1, 1);
        assert(cf_usb_host_mode() == CF_USB_KEYBOARD && cf_usb_host_wanted() && !memcmp(&before, &cs, sizeof cs));
        cf_knob_t info; ui_knob_info(0, &info);
        assert(!strcmp(info.name, "USB") && !strcmp(info.val, "Keyboard"));
        shot(argc > 2 ? argv[2] : NULL);
        if (argc > 3) {
            /* Preview actual UI animation; a bounded stream, no hardware. */
            FILE *f = fopen(argv[3], "wb"); assert(f);
            for (uint32_t frame = 0; frame < 28u; frame++) {
                web_step(80);
                assert(fwrite(emu_hal.lcd, sizeof emu_hal.lcd, 1, f) == 1);
            }
            assert(!fclose(f));
        }
        turn(EMU_E_K1, -1);
        assert(!cf_usb_host_wanted() && !memcmp(&before, &cs, sizeof cs));
        assert(cf_usb_host_mode() == CF_USB_AUTO);
        ui_knob_info(0, &info); assert(!strcmp(info.val, "Auto"));
        turn(EMU_E_K1, -1);
        assert(cf_usb_host_mode() == CF_USB_COMPUTER && !cf_usb_host_wanted());
        ui_knob_info(0, &info); assert(!strcmp(info.val, "Computer"));
        assert(!strcmp(cf_usb_host_status(), "Computer USB"));
        crb_n = 0; crb_usb_host_report();
        uint8_t report[202];
        assert(CRB_OUT[0] == 2 && (CRB_OUT[1] | CRB_OUT[2] << 7) == sizeof report);
        assert(crb_unpack(CRB_OUT + 3, crb_n - 3, report, sizeof report) == sizeof report);
        assert(report[0] == 2 && report[198] == 3 && report[200] == CF_USB_COMPUTER && !report[201]);
        turn(EMU_E_K1, -1); assert(cf_usb_host_mode() == CF_USB_COMPUTER);
        turn(EMU_E_K1, 1); assert(cf_usb_host_mode() == CF_USB_AUTO);
        assert(!memcmp(&before, &cs, sizeof cs));
        turn(EMU_E_SELECT, GLO_RESET - GLO_OTG);
        assert(cf_reset_page());
        puts("PASS USB UI: panel navigation, Computer < Auto < Keyboard, default Auto, settings and Reset preserved");
    } else if (!strcmp(argv[1], "direct")) {
        cfp_cfg.notes_in = CF_NI_DIRECT;
        uint32_t ch = cfp_cfg.ch_chord;
        input(0x90u | ch, 60, 100, 1); input(0x90u | ch, 67, 100, 2);
        input(0xb0u | ch, 64, 127, 1); input(0x80u | ch, 60, 0, 1);
        input(0xe0u | ch, 127, 127, 1);
        assert(cr_mnote[0][60] & CR_MPED);
        /* The sequencer owns this sounding pitch too, plus independent layer/drums. */
        sqp.on = 1; sqp.n = 1; sqp.note[0] = 60;
        trk_note_on(&trk[2], 72, 100);
        track_t layer = trk[2], drums = trk[3];
        assert(held_voice(0, 60) && held_voice(0, 67));
        /* A queued USB key-down is stale; queued TRS must still be delivered. */
        assert(midi_enqueue(9 | (0x90u | ch) << 8 | 62u << 16 | 100u << 24, 1));
        assert(midi_enqueue(9 | (0x90u | ch) << 8 | 69u << 16 | 100u << 24, 2));
        disconnect();
        assert(!cr_mnote[0][60] && !cr_mnote[0][62]);
        assert(cr_mnote[0][67] && cr_mnote[0][69]);
        assert(!cr_mchan(0)->pedal && !cr_mchan(0)->bend);
        assert(held_voice(0, 60) && held_voice(0, 67) && sqp.on);
        assert(!memcmp(&layer, &trk[2], sizeof layer) && !memcmp(&drums, &trk[3], sizeof drums));
        sqp.on = 0; sqp.n = 0;
        input(0x90u | ch, 64, 100, 1); disconnect();
        assert(!cr_mnote[0][64] && !held_voice(0, 64));
        /* TRS's later pedal/bend takes ownership; USB unplug must retain it. */
        input(0xb0u | ch, 64, 127, 1); input(0xb0u | ch, 64, 127, 2);
        input(0xe0u | ch, 127, 127, 1); input(0xe0u | ch, 0, 70, 2);
        disconnect(); assert(cr_mchan(0)->pedal && cr_mchan(0)->bend == 768);
        puts("PASS direct detach: sustain/bend, stale notes, TRS, shared sequencer pitch and other parts");
    } else if (!strcmp(argv[1], "shared")) {
        cfp_cfg.notes_in = CF_NI_DIRECT;
        uint32_t ch = cfp_cfg.ch_chord, note = 60;
        for (uint32_t first = 1; first <= 2; first++) {
            input(0x90u | ch, note, 100, first);
            input(0x90u | ch, note, 100, 3u - first);
            disconnect();
            assert(cr_msource[0][note] == 2u && held_voice(0, note));
            input(0x80u | ch, note, 0, 2);
            assert(!cr_mnote[0][note] && !held_voice(0, note));
            input(0x90u | ch, note, 100, first);
            input(0x90u | ch, note, 100, 3u - first);
            input(0x80u | ch, note, 0, first);
            assert(held_voice(0, note));
            input(0x80u | ch, note, 0, 3u - first);
            assert(!held_voice(0, note));
        }
        input(0x90u | ch, note, 100, 1); input(0x90u | ch, note, 100, 2);
        input(0xb0u | ch, 64, 127, 1); input(0x80u | ch, note, 0, 1);
        disconnect(); assert(cr_msource[0][note] == 2u && held_voice(0, note));
        input(0x80u | ch, note, 0, 2); assert(!held_voice(0, note));
        input(0x90u | ch, note, 100, 1); input(0x90u | ch, note, 100, 2);
        input(0xb0u | ch, 64, 127, 2);
        input(0x80u | ch, note, 0, 1); input(0x80u | ch, note, 0, 2);
        disconnect(); assert(cr_msource[0][note] == (2u << CF_MPED_SHIFT) && held_voice(0, note));
        input(0xb0u | ch, 64, 0, 2); assert(!cr_mnote[0][note] && !held_voice(0, note));
        input(0x90u | ch, note, 100, 1); input(0x90u | ch, note, 100, 2);
        input(0xb0u | ch, 123, 0, 1); assert(cr_msource[0][note] == 2u && held_voice(0, note));
        input(0xb0u | ch, 123, 0, 2); assert(!cr_mnote[0][note] && !held_voice(0, note));
        /* Pedal-up while another source is physically down must clear stale
         * sustain ownership, otherwise its later note-off would hang. */
        input(0x90u | ch, note, 100, 1); input(0x90u | ch, note, 100, 2);
        input(0xb0u | ch, 64, 127, 1); input(0x80u | ch, note, 0, 1);
        input(0xb0u | ch, 64, 0, 1); assert(cr_msource[0][note] == 2u);
        input(0x80u | ch, note, 0, 2); assert(!held_voice(0, note));
        puts("PASS shared pitch: both source orders, ordinary offs, detach, pedal-up and CC123");
    } else if (!strcmp(argv[1], "roots") || !strcmp(argv[1], "keys")) {
        cs.notes_in = cfp_cfg.notes_in = !strcmp(argv[1], "roots") ? CF_NI_ROOTS : CF_NI_KEYS;
        input(0x90, 60, 100, 1); input(0x90, 60, 100, 2);
        input(0x90, 64, 100, 1); cf_xq_drain();
        assert(cu.xnote[60] && cu.xnote[64]);
        input(0x90, 65, 100, 1); /* queued at UI but not processed */
        input(0x90, 69, 100, 2);
        disconnect();
        assert(cu.xnote[60] && cu.xnote[69] && !cu.xnote[64] && !cu.xnote[65]);
        input(0x80, 60, 0, 2); input(0x80, 69, 0, 2); cf_xq_drain();
        assert(!cu.xroots && !cu.xkeys);
        puts("PASS roots/keys detach: overlapping TRS pitch, queued USB/TRS events and final releases");
    } else if (!strcmp(argv[1], "gates") || !strcmp(argv[1], "auto")) {
        model_connect(HUB);
        usb.config = usb.up = 0;
        if (!strcmp(argv[1], "auto")) {
            assert(active_host_mode() == CF_USB_AUTO);
            usb.computer_seen = usb.sx_seen = 0;
            uh.device_started = 1; uh.window_len = 2500;
            uh.window_ms = fm1_ms - 2499u;
            active_step(); assert(!uh.on);
            fm1_ms++;
        } else active_host_set(CF_USB_KEYBOARD);
        /* A pattern, drums and clock keep playing throughout enumeration. */
        sqp.on = dmp.on = cfm.running = 1;
        active_step();
        assert(uh.on && !uh.run);
        uint32_t presses = 0, turns = 0;
        for (uint32_t k = 0; k < 5000 && !uh.run; k++) {
            fm1_ms += 1;
            cf_audio_block(48);                       /* render-side transport continues during discovery */
            if (!(k % 21u)) assert(midi_enqueue(0x0000f80fu, 2));
            host_notes = fm1_in.notes = (k & 1u) ? 1u : 0u;
            host_pressed = (k & 1u) ? 1u : 0u;
            fm1_in.buttons ^= 1u;
            host_enc[panel.enc[EN_K1]] = (k & 1u) ? 1 : -1;
            assert(!active_host_abort());
            active_step();
            assert(host_enc[panel.enc[EN_K1]] == ((k & 1u) ? 1 : -1));
            assert(sqp.on && dmp.on && cfm.running);
            presses += host_pressed != 0;
            turns += panel_enc(EN_K1) != 0;
        }
        assert(uh.run && presses && turns && sqp.t && dmp.t);
        assert(!strcmp(active_host_status(), "Keyboard connected"));
        active_host_set(CF_USB_COMPUTER); active_step();
        assert(!uh.run && !uh.on && active_host_abort());
        /* Off during discovery also bypasses every musical-state gate. */
        model_connect(HUB); active_host_set(CF_USB_KEYBOARD); active_step();
        active_host_set(CF_USB_COMPUTER); active_step();
        assert(!uh.on && !uh.run && !USB_CON0);
        puts("PASS background discovery: real pattern/drum/clock state, pending keys and knobs, bounded calls, immediate Off");
    } else assert(!"unknown scenario");
    return 0;
}
