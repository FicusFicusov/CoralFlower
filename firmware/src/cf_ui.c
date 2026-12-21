/* SPDX-License-Identifier: GPL-3.0-only
 * CoralFlower: the UI - the keys, buttons and knobs, the screens, the key lights, the plant's food.
 * The main loop's (ui_input / ui_leds / ui_draw through cf_shim.c). Included after cf_draw.c.
 *
 * Every screen has the same grammar (docs/SPEC.md): MASTER is the volume; SELECT, PRESETS and ALGORITHM keep
 * their roles (bass sound, chord sound, chord algorithm) unless a screen needs pages; KNOB 1-4 are the screen's.
 * A screen's button opens it; pressed again (or HOME) it goes back to HOME. Pages turn only with an encoder.
 */

static void cf_message(const char *s);
#ifndef CF_KEY_T0
#ifdef CU_KEY_T0
#define CF_KEY_T0(k) CU_KEY_T0(k)                /* (the emulator's: tools/emu/emu_hal_fw.h) */
#else
#define CF_KEY_T0(k) fm1_in.note_t0[k]           /* the first scan that saw key k closed (hal/fm1_input.h) */
#endif
#endif
#ifndef CF_BTN_T0
#ifdef CU_BTN_T0
#define CF_BTN_T0(i) CU_BTN_T0(i)
#else
#define CF_BTN_T0(i) fm1_in.btn_t0[i]           /* .. button i (0.6.1: REC's moment, cf_rec_down) */
#endif
#endif
static void cf_pop(uint32_t kind, uint32_t ms);
static int cf_editing_part(void);
static void cf_edited(uint32_t part);
static void cf_glide_migrate(void);
static void ui_snd_heard(uint32_t part);
static void cf_save_open(void);
static void cf_save_name_init(void);
static void snd_num(uint32_t idx, char *b);
static const char CF_NAME_CHARS[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.+#/";   /* (SAVE: a name's letters) */

/* -------------------------------------------------------- the engine --- */
/* UI state is independent of the musical transport. A returning USB
 * session always blooms, including one enumerated during the boot logo. */
static struct {
    uint32_t session, start, vine, key_session, switched;
    uint16_t depth_ms;                   /* visual position only, ARP controls switch immediately */
    uint8_t intro, guide, edit, linked, level, waiting, pending, arp_auto;
    uint8_t track_manual[SQ_NPAT];
} bio;
enum { BIO_TITLE_MS = 145, BIO_DEPTH_MS = 420 };

/* The session defaults are never written to the settings record. Each
 * control yields independently to the first deliberate turn. */
static int ui_arp_on(void) { return bio.key_session ? !!(bio.arp_auto & BIO_AUTO_ON) : cu.arp_on; }
static unsigned ui_arp_mode(void) { return bio.arp_auto & BIO_AUTO_MODE ? CF_ARP_BIOTRON : cs.arp.mode; }
static int ui_arp_style(void) { return bio.arp_auto & BIO_AUTO_TIDE ? GARDEN_TIDE : bio_style(); }
static uint8_t ui_quantize(void) { return bio.arp_auto & BIO_AUTO_FULL ? CF_Q_FULL : cs.chord.quantize; }
static int bio_arp(void) { return bio_pref.unlocked && ui_arp_mode() == CF_ARP_BIOTRON; }

static uint8_t sq_live_part(void);              /* (cf_sequi.c) */
static uint8_t sq_live_bass(void);              /* (cf_sequi.c) */
static uint8_t sq_keys_arp(void);               /* (cf_sequi.c: the keys' ARP, a track's own while it is open) */
static void cf_send_config(void)                 /* the chord settings -> the audio side */
{
    fm1_irq_off();
    cfc_shadow = cs.chord;
    cfp_cfg.pattern_quantize = cs.chord.quantize;
    cfc_shadow.quantize = ui_quantize();
    cfp_cfg.glide_always = cs.glide_always;
    cfp_cfg.vel = cs.vel;
    cfp_cfg.bass_on = cs.bass_on;
    cfp_cfg.bass_oct = cs.bass_oct;
    cfp_cfg.octaver = cs.octaver;
    cfp_cfg.midi_out = cs.midi_out;
    cfp_cfg.ch_chord = cs.ch_chord;
    cfp_cfg.ch_bass = cs.ch_bass;
    cfp_cfg.ch_layer = cs.ch_layer;
    cfp_cfg.ch_drums = cs.ch_drums;
    cfp_cfg.retrig = cs.retrig;
    cfp_cfg.notes_in = cs.notes_in;
    cfp_cfg.in_ch = (uint8_t)(cs.in_ch > CF_INCH_ALL ? cs.in_ch - CF_INCH_ALL : 0u);
    cfp_cfg.arp_on = sq_keys_arp();              /* (a track open: the keys play as it plays, its own ARP) */
    cfp_cfg.arp = cs.arp;
    cfp_cfg.bio_auto = bio.arp_auto;
    cfp_cfg.bio_style = bio_style();
    cfp_cfg.bio_change = bio_pref.change;
    cfp_cfg.bio_seed = bio_pref.seed;
    cfp_cfg.bpm = cs.bpm;
    cfp_cfg.clock_in = cs.clock_in == 1u;
    cfp_cfg.clock_out = cs.clock_in == 2u;
    trk[CF_PART_BASS].p[P_LEVEL] = cs.bass_level;
    trk[CF_PART_CHORD].p[P_LEVEL] = cs.level_chord;
    trk[CF_PART_LAYER].p[P_LEVEL] = cs.level_layer;
    trk[CF_PART_DRUMS].p[P_LEVEL] = cs.level_drums;
    cfp_cfg.cpart = sq_live_part();              /* (the keys play the LAYER's sound while it is open) */
    cfp_cfg.bass_only = sq_live_bass();          /* (.. the bass alone in the frame's BASS) */
    fm1_irq_on();
    cf_fx_apply(&cs.fx);
    cf_post(CFE_CONFIG, 0, 0, 0);
}
static void cf_send_metro(void)
{
    sq_beats = (uint8_t)(cs.beats >= 2u && cs.beats <= 7u ? cs.beats : 4u);   /* (the sequencer's bar: cf_seqd.c) */
    cf_post(CFE_TEMPO, 0, 0, cs.bpm);
    cf_post(CFE_SIG, 0, 0, cs.beats);
    cf_post(CFE_METRO, 0, cs.metro_level, 0);   /* (the click only while the beat runs, PLAY: the owner, 2026-10-19;
                                                  * it sounded all the time the METRONOME or the SEQUENCER was open) */
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int wrapi(int v, int n) { return ((v % n) + n) % n; }

/* the arpeggiator's names: a knob cell's (7 characters at most), the screen's title */
static const char *const CF_ARP_SHORT[CF_ARP_NMODES] = {"Up", "Down", "Incl", "Excl", "Random", "Order", "Repeat",
                                                        "Strum\x84", "Strum\x85", "Biotron"};
static const char *const CF_ARP_NAME[CF_ARP_NMODES] = {"Up", "Down", "Inclusive", "Exclusive", "Random", "Order",
                                                       "Repeat", "Strum up", "Strum down", "Biotron"};
static const char *const CF_ARP_RATE[CF_ARP_NRATES] = {"1/1", "1/2", "1/4", "1/4T", "1/8", "1/8T", "1/16", "1/16T",
                                                       "1/32"};

/* ------------------------------------------------------------ spelling --- */
static cf_spell_t cu_spell;
static void cu_spell_update(void)
{
    if (ui_quantize() == CF_Q_OFF)
        cf_key_spell(0, CF_SC_MAJOR, &cu_spell);
    else
        cf_key_spell(cs.chord.tonic, cs.chord.scale, &cu_spell);
}

/* GLOBAL > Reset's steps (cf_reset_poll below) */
static void cf_factory_erase(void);
static struct {
    uint8_t arm, fin, go;        /* K4 at Reset; the hold done (the last question); erasing */
    uint32_t hold, fin_ms, go_ms;   /* SAVE went down; the question came; the erase was asked */
} cfr;
#define CF_RESET_HOLD_MS 3000u
#define CF_RESET_ASK_MS 6000u
enum { CFBT_KEEP, CFBT_CONNECT, CFBT_SCAN, CFBT_UNLINK, CFBT_FORGET, CFBT_NACTION };
static uint8_t cf_bt_action;
static uint32_t cf_bt_hold;
static uint8_t cf_bt_hold_peer;
static const char *const CF_BT_ACTION[CFBT_NACTION] = {"Keep", "Connect", "Scan", "Unlink", "Forget"};
/* The device runtime has no libc string comparisons. */
static int cf_bt_status_is(const char *status, const char *text)
{
    while (*text) if (*status++ != *text++) return 0;
    return !*status;
}
static int cf_bt_status_starts(const char *status, const char *prefix)
{
    while (*prefix) if (*status++ != *prefix++) return 0;
    return 1;
}
static int cf_bt_allowed(uint32_t a)
{
    return a == CFBT_KEEP || a == CFBT_FORGET ||
           (a == CFBT_UNLINK ? cf_ble_mode() != CF_BLE_OFF : cf_ble_mode() == CF_BLE_KEYBOARD);
}
static int cf_bt_can_run(void)
{
    char status[40];
    if (cf_ble_peer_connected()) return 1;
    if (cf_bt_action == CFBT_FORGET) return 1;
    if (!cf_ble_running() || !cf_bt_allowed(cf_bt_action) || cf_bt_action == CFBT_KEEP) return 0;
    if (cf_bt_action == CFBT_UNLINK) return 1;
    cf_ble_status(status, sizeof status);
    if (cf_ble_ready() || cf_bt_status_is(status, "Connecting") || cf_bt_status_is(status, "Pairing / MIDI setup") ||
        cf_bt_status_is(status, "Disconnecting")) return 0;
    return cf_bt_action != CFBT_CONNECT || cf_ble_selected() < cf_ble_device_count();
}
static uint32_t cf_bt_hold_ms(void)
{ return !cf_ble_peer_connected() && cf_bt_action == CFBT_FORGET ? 2000u : 1000u; }
static void cf_bt_poll(void)
{
    if (!cf_bt_hold) return;
    if (cu.scr != SCR_GLO || cu.page[SCR_GLO] != GLO_OTG ||
        !((fm1_in.buttons >> panel.btn[B_SAVE]) & 1u) || !cf_bt_can_run() ||
        cf_bt_hold_peer != !!cf_ble_peer_connected()) { cf_bt_hold = 0; return; }
    if (cu.now - cf_bt_hold < cf_bt_hold_ms()) return;
    cf_bt_hold = 0;
    if (cf_bt_hold_peer) { cf_ble_disconnect(); return; }
    switch (cf_bt_action) {
    case CFBT_CONNECT: cf_message(cf_ble_connect() ? "Connecting..." : "Connection not ready"); break;
    case CFBT_SCAN: cf_ble_scan(); cf_message("Looking for MIDI keyboards"); break;
    case CFBT_UNLINK: cf_ble_disconnect(); cf_message("Disconnecting..."); break;
    case CFBT_FORGET: cf_ble_forget(); cf_message("BLE pairing cleared"); break;
    default: break;
    }
}

/* --------------------------------------------------------------- knobs --- */
static const char *const Q_NAME[3] = {"Off", "Basic", "Full"};
static const char *const ALG_NAME[CF_NALGS] = {"Top", "Top Lock", "Side", "Side Lock"};

static void kfmt(char *b, uint32_t n, const char *s) { str_cpy(b, s, n); }
static void kint(char *b, int v, const char *unit)
{
    char t[12];
    int k = 0, neg = v < 0, i;
    unsigned u = (unsigned)(neg ? -v : v);
    do {
        t[k++] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u && k < 10);
    i = 0;
    if (neg)
        b[i++] = '-';
    while (k)
        b[i++] = t[--k];
    while (unit && *unit && i < 13)
        b[i++] = *unit++;
    b[i] = 0;
}
static void kpc(char *b, int pc)
{
    char n[4];
    cf_pc_name(pc, &cu_spell, n);
    fb_signs(n, b, 8);
}

#include "cf_edit.c"                             /* (the ENV and EDIT screens' engine side) */
#include "cf_fxui.c"                             /* (the FX screen's controls) */
static void cv_turned(int d);
#include "cf_sequi.c"                            /* (the SEQUENCER screens' controls) */
#include "cf_dmui.c"                             /* (the drum machine's page, 0.6) */

/* EDIT's part keys, as printed on the unit: MONO (upper key 8) the bass, POLY (9) the chords, the next (10) the LAYER */
static uint32_t edit_key_part(int u) { return u == 8 ? CF_PART_BASS : u == 9 ? CF_PART_CHORD : CF_PART_LAYER; }
static uint32_t env_part(void)
{
    return cu.env_tgt == 2u ? CF_PART_BASS : cu.env_tgt == 3u ? CF_PART_LAYER : CF_PART_CHORD;
}
/* SAVE's pages: the chord's sound, the bass's, the LAYER's (the sequencer's third sound: the owner, 2026-10-19) */
#define CF_SAVE_NPG 3u
static uint32_t cf_save_part(void) { return cu.page[SCR_SAVE] < CF_SAVE_NPG ? cu.page[SCR_SAVE] : 0u; }

/* the first chord button SEL can edit: the first that is not Off (Side has no Off) */
static uint8_t sel_first(void)
{
    uint8_t b = 0;
    while (b + 1u < CF_TOP_NBTN && cf_is_off(&cs.chord, b))
        b++;
    return b;
}

/* the chord button SEL edits (the callers leave Off alone: cf_is_off) */
static cf_form_t *sel_form(void)
{
    int top = cs.chord.algo == CF_ALG_TOP || cs.chord.algo == CF_ALG_TOP_LOCK;
    if (top)
        return &cs.chord.top[cu.sel_btn < CF_TOP_NBTN ? cu.sel_btn : sel_first()];
    return &cs.chord.side[cu.sel_btn < CF_SIDE_NBTN ? cu.sel_btn : 0];
}

static void bio_release(void);
static const char *const bio_modes[BIO_MODES] = {"ROOTS", "CHORDS"};
static int bio_next_mode(void) { return (bio_pref.mode + 1) % BIO_MODES; }
enum { BIO_MODE_IN = 210, BIO_MODE_OUT = 1250, BIO_MODE_MS = 1460 };
static void bio_role(int mode)
{
    if (bio_pref.mode != mode) {
        bio_pref.mode = (uint8_t)mode;
        bio_release();
        /* A second HOME during the entrance keeps the card on screen. */
        uint32_t elapsed = cu.now - bio.switched;
        if (cu.scr == SCR_HOME && cf_bio_link) {
            if (!bio.switched || elapsed >= BIO_MODE_MS) bio.switched = cu.now;
            else if (elapsed > BIO_MODE_IN) bio.switched = cu.now - BIO_MODE_IN;
        }
        cu.pop = POP_NONE;
    }
}
static void bio_guide_open(void)
{
    bio.guide = 1;
    fb_full = 1;
}
static void bio_poll(void)
{
    /* Reversing ARP mid-flight retraces the same poses. Never queue input
     * behind the animation or jump a whole page after a slow frame. */
    if (bio.depth_ms != (bio.edit ? BIO_DEPTH_MS : 0)) {
        int dt = cu.frame_dt > 64u ? 64 : (int)cu.frame_dt;
        bio.depth_ms = clampi(bio.depth_ms + (bio.edit ? dt : -dt), 0, BIO_DEPTH_MS);
    }
    if (cf_bio_link && (!bio.linked || bio.session != cf_bio_session)) {
        bio.linked = 1;
        bio.session = cf_bio_session;
        bio.switched = 0;
        bio.start = cu.now;
        /* The connection card covers an already open guide, including on
         * repeat connections. Its timer gates the music, not navigation. */
        bio_guide_open();
        cf_bio_stats.guide = 'I';
        bio.intro = 1;
        if (!bio_pref.mute && !cr_safe) cf_boot_go = CF_BELL_CONNECT;
    } else if (!cf_bio_link && bio.linked) {
        if (bio.intro) cf_boot_go = CF_BELL_CANCEL;
        bio.linked = bio.intro = bio.guide = bio.level = 0;
        bio.switched = 0;
        fb_full = 1;
    }
    if (bio.switched && (cu.scr != SCR_HOME || cu.upd_left || cu.now - bio.switched >= BIO_MODE_MS))
        bio.switched = 0;
    if (bio.intro && cu.now - bio.start >= BIO_CUE_MS) {
        bio.intro = 0;
        fb_full = 1;
    }
}
static void bio_guide_done(uint8_t reason)
{
    if (bio.linked && (cf_bio_stats.guide == 'I' || cf_bio_stats.guide == '1'))
        cf_bio_stats.guide = bio.intro ? 'S' : reason;
    if (bio.intro) cf_boot_go = CF_BELL_CANCEL;
    else bio_pref.taught = 1;
    bio.intro = 0;
    bio.guide = 0;
    fb_full = 1;
}
static void ui_knob_info(int k, cf_knob_t *o)
{
    o->bar = -1;
    switch (cu.scr) {
    case SCR_HOME:
        switch (k) {
        case 0: kfmt(o->name, 12, "QUANTIZE"); kfmt(o->val, 14, Q_NAME[ui_quantize()]); break;
        case 1:
            kfmt(o->name, 12, "KEY");
            kpc(o->val, cs.chord.tonic);
            o->dis = ui_quantize() == CF_Q_OFF;
            break;
        case 2:
            kfmt(o->name, 12, "SCALE");
            kfmt(o->val, 14, CF_SCALES[cs.chord.scale].shrt);
            o->dis = ui_quantize() == CF_Q_OFF;
            break;
        default:
            kfmt(o->name, 12, "GLIDE");          /* (the chord sound's own, 0.5: cf_play.c cfp_glide_g) */
            if (trk[CF_PART_CHORD].p[P_GLIDE] > 0)
                kint(o->val, (int)cfe_glide_ms(trk[CF_PART_CHORD].p[P_GLIDE]), "ms");
            else
                kfmt(o->val, 14, "Off");
            o->bar = (int16_t)(clampi(trk[CF_PART_CHORD].p[P_GLIDE], 0, 127) * 255 / 127);
            break;
        }
        break;
    case SCR_SEL: {
        cf_form_t *f = sel_form();
        if (cf_is_off(&cs.chord, cu.sel_btn)) {
            if (k == 0) {
                kfmt(o->name, 12, "BUTTON");
                kfmt(o->val, 14, "Hold");
            }
            return;
        }
        switch (k) {
        case 0: kfmt(o->name, 12, "TYPE"); kfmt(o->val, 14, cf_type_name(f->type)); break;
        case 1: kfmt(o->name, 12, "ADD"); kfmt(o->val, 14, cf_adds_name(cf_adds_index(f->add))); break;
        case 2:
            kfmt(o->name, 12, "INV");             /* (a knob cell holds 8 characters) */
            kfmt(o->val, 14, f->inv == CF_INV_AUTO ? "Auto" : f->inv == 0 ? "Root" : f->inv == 1 ? "1st" : f->inv == 2 ? "2nd" : "3rd");
            break;
        default: {
            static const char *const DEG[] = {"Root", "2nd tone", "3rd tone", "4th tone", "5th tone", "6th tone"};
            kfmt(o->name, 12, "BASS");
            kfmt(o->val, 14, DEG[f->bass < 6 ? f->bass : 0]);
            break;
        }
        }
        break;
    }
    case SCR_ENV: {
        static const char *const N[4] = {"ATTACK", "DECAY", "SUSTAIN", "RELEASE"};
        int v = cf_env_get(env_part(), k);
        kfmt(o->name, 12, N[k]);
        cf_env_fmt(o->val, k, cf_env_val(env_part(), k));
        o->bar = (int16_t)(v * 255 / 99);
        break;
    }
    case SCR_EDIT:
        if (!cfe_info(cu.edit_part, cu.edit_sec, cu.page[SCR_EDIT], (uint32_t)k, o->name, o->val, &o->bar))
            o->name[0] = 0;
        break;
    case SCR_FX:
        cfx_knob_info(k, o);
        break;
    case SCR_BASS:
        switch (k) {
        case 0: kfmt(o->name, 12, "BASS"); kfmt(o->val, 14, cs.bass_on ? "On" : "Off"); break;
        case 1:
            kfmt(o->name, 12, "LEVEL");
            kint(o->val, cs.bass_level * 100 / 127, "%");
            o->bar = (int16_t)(cs.bass_level * 255 / 127);
            break;
        case 2:
            kfmt(o->name, 12, "OCTAVE");
            kint(o->val, cs.bass_oct, 0);
            if (cs.bass_oct > 0)
                o->val[0] = '+', kint(o->val + 1, cs.bass_oct, 0);
            break;
        default: kfmt(o->name, 12, "OCTAVER"); kfmt(o->val, 14, cs.octaver ? "On" : "Off"); break;
        }
        break;
    case SCR_SAVE: {
        uint32_t part = cf_save_part();
        if (k == 0) {
            kfmt(o->name, 12, "SAVE AS");
            kfmt(o->val, 14, cu.save_new ? "New" : "Replace");
            o->dis = cf_snd[part].kind == PK_INIT;     /* (INIT: only as new) */
        } else if (k == 1) {
            kfmt(o->name, 12, "LETTER");
            kint(o->val, cu.save_cur + 1, 0);
        } else if (k == 2) {
            char ch = cu.save_name[cu.save_cur];
            kfmt(o->name, 12, "CHAR");
            if (!ch || ch == ' ')
                kfmt(o->val, 14, "space");
            else
                o->val[0] = ch, o->val[1] = 0;
        } else {                                 /* ACTION: Save, or Delete (your sounds only) */
            kfmt(o->name, 12, "ACTION");
            kfmt(o->val, 14, cu.save_del ? "Delete" : "Save");
            o->dis = cf_snd[part].kind != PK_USER;
        }
        if (cu.save_del && k < 3)                /* (deleting: the name and the way do not matter) */
            o->dis = 1;
        break;
    }
    case SCR_ARP:
        if (bio.edit && bio_arp()) {
            static const char *const name[] = {"GROUP", "STYLE", "CHANGE", "SEED"};
            kfmt(o->name, 12, name[k]);
            if (k == 0) kfmt(o->val, 14, garden_group[ui_arp_style() >> 3]);
            if (k == 1) kfmt(o->val, 14, garden_lines[ui_arp_style()].name);
            if (k == 2) {
                kint(o->val, bio_pref.change, "%"); o->bar = bio_pref.change * 255 / 100;
            } else if (k == 3) kint(o->val, bio_pref.seed, 0);
        } else if (cu.page[SCR_ARP] == 0) {             /* Pattern: ON/OFF MODE OCTAVE RATE */
            switch (k) {
            case 0: kfmt(o->name, 12, "ON/OFF"); kfmt(o->val, 14, ui_arp_on() ? "On" : "Off"); break;
            case 1: kfmt(o->name, 12, "MODE"); kfmt(o->val, 14, CF_ARP_SHORT[ui_arp_mode() % CF_ARP_NMODES]); break;
            case 2: kfmt(o->name, 12, "OCTAVE"); kint(o->val, cs.arp.oct, 0); break;
            default:
                kfmt(o->name, 12, "RATE");
                if (CF_ARP_STRUMMING(ui_arp_mode()))   /* (Strum: the time between its notes) */
                    kint(o->val, cs.arp.strum_ms, " ms");
                else
                    kfmt(o->val, 14, CF_ARP_RATE[cs.arp.rate % CF_ARP_NRATES]);
                break;
            }
        } else {                                 /* Feel: TEMPO GATE SWING LATCH (Strum: held, no swing: dim) */
            int strum = CF_ARP_STRUMMING(ui_arp_mode());
            switch (k) {
            case 0:
                kfmt(o->name, 12, "TEMPO");
                kint(o->val, cs.bpm, 0);
                o->dis = cf_sn.ext_clock;        /* (MIDI clock in: the clock's tempo) */
                break;
            case 1:
                kfmt(o->name, 12, "GATE");
                kint(o->val, cs.arp.gate, "%");
                o->bar = (int16_t)((cs.arp.gate - 20) * 255 / 80);
                o->dis = (uint8_t)strum;
                break;
            case 2:
                kfmt(o->name, 12, "SWING");
                kint(o->val, cs.arp.swing, "%");
                o->bar = (int16_t)((cs.arp.swing - 50) * 255 / 25);
                o->dis = (uint8_t)strum;
                break;
            default: kfmt(o->name, 12, "LATCH"); kfmt(o->val, 14, cs.arp.latch ? "On" : "Off"); break;
            }
        }
        break;
    case SCR_SEQ: metro_knob_info(k, o); break;
    case SCR_DRUM: dm_knob_info(k, o); break;
    case SCR_SQ:
    case SCR_SQED: sq_knob_info(k, o); break;
    case SCR_GLO:
        switch (cu.page[SCR_GLO]) {
        case GLO_BIOTRON: {
            static const char *const response[] = {"Off", "Soft", "Normal", "High"};
            static const char *const name[] = {"MODE", "RESPONSE", "CHIME", "GUIDE"};
            kfmt(o->name, 12, name[k]);
            kfmt(o->val, 14, k == 0 ? bio_modes[bio_pref.mode] :
                 k == 1 ? response[bio_pref.response] : k == 2 ? (bio_pref.mute ? "Off" : "On") : "Replay");
            break;
        }
        case GLO_OTG: /* independent USB port role and Bluetooth link */
            if (k == 0) {
                static const char *const USB[3] = {"Auto", "Keyboard", "Computer"};
                kfmt(o->name, 12, "USB");
                kfmt(o->val, 14, USB[cf_usb_host_mode()]);
            } else if (k == 1) {
                static const char *const BT[3] = {"Off", "Phone/PC", "Keyboard"};
                kfmt(o->name, 12, "BLE");
                kfmt(o->val, 14, BT[cf_ble_mode() % 3u]);
            } else if (k == 2) {
                kfmt(o->name, 12, "DEVICE");
                if (cf_ble_selected() < cf_ble_device_count())
                    kint(o->val, (int)cf_ble_selected() + 1, 0);
                else kfmt(o->val, 14, "--");
                o->dis = (uint8_t)(cf_ble_mode() != 2u || !cf_ble_device_count());
            } else {
                kfmt(o->name, 12, "ACTION");
                kfmt(o->val, 14, CF_BT_ACTION[cf_bt_action]);
                o->dis = (uint8_t)!cf_bt_can_run();
            }
            break;
        case GLO_DISPLAY: /* Display */
            if (k == 0) { kfmt(o->name, 12, "COLOR"); kfmt(o->val, 14, CF_THEMES[cs.accent % CF_NTHEMES].name); }
            if (k == 1) {
                static const char *const BD[FL_NBD] = {"Scene", "Ripples", "None"};
                kfmt(o->name, 12, "BACKDROP");
                kfmt(o->val, 14, BD[cs.backdrop % FL_NBD]);
            }
            if (k == 2) { kfmt(o->name, 12, "BOOT SND"); kfmt(o->val, 14, cs.boot_sound ? "On" : "Off"); }
            break;
        case GLO_MIDI: /* MIDI: out on or off, the clock in (the channels: their own page, four of them since the sequencer's
                 * LAYER and DRUMS) */
            if (k == 0) { kfmt(o->name, 12, "MIDI OUT"); kfmt(o->val, 14, cs.midi_out ? "On" : "Off"); }
            if (k == 1) {                        /* MIDI clock: In (its tempo, its start / stop) or Out (the unit's) */
                kfmt(o->name, 12, "CLOCK");
                kfmt(o->val, 14, cs.clock_in == 2u ? "Out" : !cs.clock_in ? "Off" : cf_sn.ext_clock ? "In: lock" : "In");
            }
            if (k == 2) {                        /* an outside keyboard's notes (0.5): the FM-1's keys, roots, Direct */
                static const char *const NI[CF_NI_N] = {"FM-1 keys", "Roots", "Direct"};
                kfmt(o->name, 12, "NOTES IN");
                kfmt(o->val, 14, NI[cs.notes_in % CF_NI_N]);
            }
            if (k == 3) {                        /* the channel FM-1 keys and Roots listen to (0.5.1; Direct: CHORD and
                                                  * BASS CH, on Channels) */
                kfmt(o->name, 12, "IN CH");
                if (cs.in_ch > CF_INCH_ALL)
                    kint(o->val, cs.in_ch - CF_INCH_ALL, 0);
                else
                    kfmt(o->val, 14, "All");
                o->dis = (uint8_t)(cs.notes_in == CF_NI_DIRECT);
            }
            break;
        case GLO_CHANNELS: /* Channels */
            if (k == 0) { kfmt(o->name, 12, "CHORD CH"); kint(o->val, cs.ch_chord + 1, 0); }
            if (k == 1) { kfmt(o->name, 12, "BASS CH"); kint(o->val, cs.ch_bass + 1, 0); }
            if (k == 2) { kfmt(o->name, 12, "LAYER CH"); kint(o->val, cs.ch_layer + 1, 0); }
            if (k == 3) { kfmt(o->name, 12, "DRUMS CH"); kint(o->val, cs.ch_drums + 1, 0); }
            break;
        case GLO_RESET: /* Reset: K4 the first step */
            if (k == 3) {
                kfmt(o->name, 12, "ACTION");
                kfmt(o->val, 14, cfr.arm ? "Reset" : "Keep");
            }
            break;
        default: /* Play */
            if (k == 0) {
                kfmt(o->name, 12, "VELOCITY");
                kint(o->val, cs.vel, 0);
                o->bar = (int16_t)(cs.vel * 255 / 127);
            }
            if (k == 1) {
                kfmt(o->name, 12, "GLIDE");
                kfmt(o->val, 14, cs.glide_always ? "Always" : "Legato");
            }
            if (k == 2) { kfmt(o->name, 12, "LIGHTS"); kfmt(o->val, 14, cs.lights ? "Scale" : "Played"); }
            if (k == 3) {
                static const char *const RT[CF_NRT] = {"Wait", "Notes", "Slide", "Chord"};   /* (stored: STRIKE, MOVE) */
                kfmt(o->name, 12, "RETRIG");
                kfmt(o->val, 14, RT[cs.retrig % CF_NRT]);
            }
            break;
        }
        break;
    default:
        break;
    }
}

#define CF_MSG_QOFF "Quantize off: turn [KNOB1]"   /* (KEY or SCALE turned while they are dimmed) */
static void cf_xnotes_up_all(void);              /* (below: the outside notes held go up) */
static void ui_knob_turn(int k, int d)
{
    if (bio.guide || bio.intro) return;
    CFU_ENCODER(3u + (uint32_t)k, d);
    cu.knob_ms[k] = cu.now ? cu.now : 1u;
    cu.knob_last = (uint8_t)k;
    switch (cu.scr) {
    case SCR_HOME:
        if (k == 0) {
            int q = clampi(ui_quantize() + d, CF_Q_OFF, CF_Q_FULL);
            if (q != ui_quantize()) {
                bio.arp_auto &= ~BIO_AUTO_FULL;
                cs.chord.quantize = (uint8_t)q;
            }
            if (cs.chord.quantize != CF_Q_OFF && cu.pop == POP_MSG && !memcmp(cu.msg, CF_MSG_QOFF, sizeof CF_MSG_QOFF))
                cu.pop = POP_NONE;                /* (the hint below: done) */
        } else if (k == 1 && ui_quantize() != CF_Q_OFF)
            cs.chord.tonic = (uint8_t)wrapi(cs.chord.tonic + d, 12);
        else if (k == 2 && ui_quantize() != CF_Q_OFF)
            cs.chord.scale = (uint8_t)clampi(cs.chord.scale + d, 0, CF_NSCALES - 1);
        else if (k == 1 || k == 2)                /* dimmed (QUANTIZE Off): it says what wakes it, every turn (the
                                                  * owner, 2026-10-20, after a reboot: "key и scale заблокировались") */
            cf_message(CF_MSG_QOFF);
        else if (k == 3) {
            /* GLIDE: the chord sound's (0.5, the owner: "Если переключается инструмент, глайд переключается на тот
             * что был у другого инструмента"): an edit of the sound, kept as the others are (a pattern's own sound:
             * in the pattern; SAVE) */
            /* steps of about a quarter more each: Off, 6, 13, 23, 33, 44, 57, 71, 87, 105, 131, 160, 192, 236, 285,
             * 349, 420, 510, 625, 768, 944, 1158, 1463 ms (voice.c's TIME: 1 + g^2 / 8 control blocks) */
            static const uint8_t GS[] = {0, 8, 12, 16, 19, 22, 25, 28, 31, 34, 38, 42, 46, 51, 56, 62, 68, 75, 83, 92,
                                         102, 113, 127};
            int g = trk[CF_PART_CHORD].p[P_GLIDE], i = 0;
            while (i + 1 < (int)NELEM(GS) && GS[i + 1] <= g)
                i++;
            if (d < 0 && GS[i] < g)
                i++;                             /* (a value between two steps: down goes to the lower) */
            g = GS[clampi(i + d, 0, (int)NELEM(GS) - 1)];
            fm1_irq_off();
            trk[CF_PART_CHORD].p[P_GLIDE] = (int16_t)g;
            fm1_irq_on();
            cf_edited(CF_PART_CHORD);
        }
        cu_spell_update();
        cf_send_config();
        break;
    case SCR_SEL: {
        cf_form_t *f = sel_form();
        if (cf_is_off(&cs.chord, cu.sel_btn))
            break;
        if (k == 0)
            f->type = (uint8_t)clampi(f->type + d, 0, CF_NTYPES - 1);
        else if (k == 1) {
            int i = cf_adds_index(f->add);
            f->add = CF_ADDS[clampi((i < 0 ? 0 : i) + d, 0, CF_NADDS - 1)];
        } else if (k == 2)
            f->inv = (int8_t)clampi(f->inv + d, CF_INV_AUTO, 3);
        else
            f->bass = (uint8_t)clampi(f->bass + d, 0, 5);
        cf_send_config();
        break;
    }
    case SCR_ENV:
        if (cu.env_tgt == 3u) {                  /* the LAYER's own */
            cf_env_step(CF_PART_LAYER, k, d);
            cf_edited(2u);
            break;
        }
        if (cu.env_tgt != 2u)
            cf_env_step(CF_PART_CHORD, k, d);
        if (cu.env_tgt == 2u)
            cf_env_step(CF_PART_BASS, k, d);
        else if (cu.env_tgt == 0u)                   /* linked: the bass takes the chord's value */
            cf_env_set_val(CF_PART_BASS, k, cf_env_val(CF_PART_CHORD, k));
        cf_edited(cu.env_tgt == 2u ? 1u : 0u);
        if (!cu.env_tgt)
            cf_edited(1u);
        break;
    case SCR_EDIT:
        cfe_turn(cu.edit_part, cu.edit_sec, cu.page[SCR_EDIT], (uint32_t)k, d);
        cf_edited(cu.edit_part);
        break;
    case SCR_FX:
        cfx_knob_turn(k, d);
        break;
    case SCR_BASS:
        if (k == 0)
            cs.bass_on = (uint8_t)(d > 0);
        else if (k == 1)
            cs.bass_level = (uint8_t)clampi(cs.bass_level + d * 2, 0, 127);
        else if (k == 2)
            cs.bass_oct = (int8_t)clampi(cs.bass_oct + d, -2, 2);
        else
            cs.octaver = (uint8_t)(d > 0);
        cf_send_config();
        break;
    case SCR_SAVE: {
        uint32_t part = cf_save_part(), n;
        if (k == 0 && cf_snd[part].kind != PK_INIT) {
            cu.save_new = (uint8_t)(d > 0);
            cf_save_name_init();
        } else if (k == 1) {
            cu.save_cur = (uint8_t)clampi(cu.save_cur + d, 0, 11);
            for (n = str_len(cu.save_name); n <= cu.save_cur; n++)   /* (past the end: spaces up to it) */
                cu.save_name[n] = ' ';
            cu.save_name[n > str_len(cu.save_name) ? n : str_len(cu.save_name)] = 0;
        } else if (k == 3) {
            cu.save_del = (uint8_t)(d > 0 && cf_snd[part].kind == PK_USER);
        } else if (k == 2) {
            const char *p;
            int i, nc = (int)sizeof CF_NAME_CHARS - 1;
            char ch = cu.save_name[cu.save_cur] ? cu.save_name[cu.save_cur] : ' ';
            for (p = CF_NAME_CHARS; *p && *p != ch; p++)
                ;
            i = *p ? (int)(p - CF_NAME_CHARS) : 0;
            cu.save_name[cu.save_cur] = CF_NAME_CHARS[wrapi(i + d, nc)];
            if (cu.save_cur >= str_len(cu.save_name))
                cu.save_name[cu.save_cur + 1u] = 0;
        }
        break;
    }
    case SCR_ARP:
        /* A knob gesture always shows the title for the control it edits. */
        if (bio.edit && bio.depth_ms < BIO_TITLE_MS) bio.depth_ms = BIO_TITLE_MS;
        if (!bio.edit) bio.depth_ms = 0;
        if (bio.edit && bio_arp()) {
            int group = ui_arp_style() >> 3, style = ui_arp_style() & 3;
            if (k == 0) group = clampi(group + d, 0, 1);
            if (k == 1) style = clampi(style + d, 0, 3);
            int choice = group * 8 + 4 + style;
            if (choice != ui_arp_style()) {
                bio.arp_auto &= ~BIO_AUTO_TIDE;
                bio_pref.style = (uint8_t)choice;
            }
            if (k == 2) bio_pref.change = (uint8_t)clampi(bio_pref.change + d * 5, 0, 100);
            if (k == 3) bio_pref.seed = (uint8_t)clampi(bio_pref.seed + d, 1, 99);
        } else if (cu.page[SCR_ARP] == 0) {
            if (k == 0) {
                if (!bio.key_session) cu.arp_on = (uint8_t)(d > 0);
                else if (d > 0) bio.arp_auto |= BIO_AUTO_ON;
                else bio.arp_auto &= ~BIO_AUTO_ON;
            } else if (k == 1) {
                int old_mode = ui_arp_mode();
                int next = clampi(old_mode + d, 0, bio_pref.unlocked ? CF_ARP_BIOTRON : CF_ARP_STRUM_DOWN);
                if (next != old_mode) {
                    bio.arp_auto &= ~BIO_AUTO_MODE;
                    cs.arp.mode = (uint8_t)next;
                }
                if (old_mode != next && bio_arp()) bio.vine = cu.now;
#if CF_EVENT_DIAG
                if (old_mode != next) {
                    cf_diag_start(old_mode, next, fm1_ms);
                    CFD_EVENT(CFD_MAIN, CFD_CONTEXT, 1, cs.snd[0] | (uint32_t)cs.snd[1] << 16,
                              cs.bpm | (uint32_t)cs.clock_in << 16 | (uint32_t)ui_arp_on() << 24);
                    CFD_EVENT(CFD_MAIN, CFD_CONTEXT, 2,
                              cs.arp.rate | (uint32_t)cs.arp.gate << 8 | (uint32_t)cs.arp.swing << 16 | (uint32_t)cs.arp.oct << 24,
                              cs.arp.strum_ms | (uint32_t)cs.arp.latch << 8);
                }
#endif
            } else if (k == 2)
                cs.arp.oct = (uint8_t)clampi(cs.arp.oct + d, 1, 4);
            else if (CF_ARP_STRUMMING(ui_arp_mode()))
                cs.arp.strum_ms = (uint8_t)clampi(cs.arp.strum_ms + d * (cs.arp.strum_ms < 40 ? 1 : 5), 5, 250);
            else
                cs.arp.rate = (uint8_t)clampi(cs.arp.rate + d, 0, (int)CF_ARP_NRATES - 1);
        } else {
            if (k == 0 && !cf_sn.ext_clock) {
                cs.bpm = (uint16_t)clampi(cs.bpm + d, 30, 300);
                cf_send_metro();
            } else if (k == 1) {
                cs.arp.gate = (uint8_t)clampi(cs.arp.gate + d * 5, 20, 100);
            } else if (k == 2) {
                cs.arp.swing = (uint8_t)clampi(cs.arp.swing + d, 50, 75);
            } else if (k == 3) {
                cs.arp.latch = (uint8_t)(d > 0);
            }
        }
        cf_send_config();
        break;
    case SCR_SEQ: metro_knob_turn(k, d); break;
    case SCR_DRUM: dm_knob_turn(k, d); break;
    case SCR_SQ:
    case SCR_SQED: sq_knob_turn(k, d); break;
    case SCR_GLO:
        switch (cu.page[SCR_GLO]) {
        case GLO_BIOTRON:
            if (k == 0) bio_role(clampi(bio_pref.mode + d, 0, BIO_MODES - 1));
            if (k == 1) bio_pref.response = (uint8_t)clampi(bio_pref.response + d, 0, 3);
            if (k == 2) bio_pref.mute = d < 0;
            if (k == 3) bio_guide_open();
            break;
        case GLO_OTG:
            cf_bt_hold = 0;                      /* a new choice cancels an in-flight confirmation */
            if (k == 0) {
                int pos = cf_usb_host_mode() == CF_USB_COMPUTER ? 0 : (int)cf_usb_host_mode() + 1;
                pos = clampi(pos + (d > 0 ? 1 : -1), 0, 2);
                cf_usb_host_set(pos ? (uint32_t)(pos - 1) : CF_USB_COMPUTER);
            }
            else if (k == 1) {
                if (!cf_ble_set((uint32_t)clampi((int)cf_ble_mode() + (d > 0 ? 1 : -1), 0, 2)))
                    cf_message("BLE unavailable");
                cf_bt_action = cf_ble_mode() == CF_BLE_KEYBOARD ? CFBT_CONNECT : CFBT_KEEP;
            } else if (k == 2 && cf_ble_mode() == CF_BLE_KEYBOARD) cf_ble_select(d);
            else if (k == 3) {
                do { cf_bt_action = (uint8_t)wrapi((int)cf_bt_action + (d > 0 ? 1 : -1), CFBT_NACTION); }
                while (!cf_bt_allowed(cf_bt_action));
            }
            break;
        case GLO_DISPLAY:
            if (k == 0)
                cs.accent = (uint8_t)wrapi(cs.accent + d, CF_NTHEMES);
            if (k == 1)
                cs.backdrop = (uint8_t)wrapi(cs.backdrop + d, FL_NBD);
            if (k == 2) {
                cs.boot_sound = (uint8_t)(d > 0);
                if (cs.boot_sound)
                    cf_boot_go = 1;              /* (heard as it is set) */
            }
            cf_palette_build();
            break;
        case GLO_MIDI:
            if (k == 0)
                cs.midi_out = (uint8_t)(d > 0);
            if (k == 1)                          /* Off, In, Out */
                cs.clock_in = (uint8_t)clampi(cs.clock_in + (d > 0 ? 1 : -1), 0, 2);
            if (k == 2 || k == 3)                /* (the outside notes held go up first: cf_xnotes_up_all) */
                cf_xnotes_up_all();
            if (k == 2)                          /* FM-1 keys, Roots, Direct */
                cs.notes_in = (uint8_t)clampi(cs.notes_in + (d > 0 ? 1 : -1), 0, CF_NI_N - 1);
            if (k == 3 && cs.notes_in != CF_NI_DIRECT)   /* All, 1 .. 16 */
                cs.in_ch = (uint8_t)clampi(cs.in_ch + d, CF_INCH_ALL, CF_INCH_ALL + 16);
            cf_send_config();
            break;
        case GLO_CHANNELS:
            if (k == 0)
                cs.ch_chord = (uint8_t)clampi(cs.ch_chord + d, 0, 15);
            if (k == 1)
                cs.ch_bass = (uint8_t)clampi(cs.ch_bass + d, 0, 15);
            if (k == 2)
                cs.ch_layer = (uint8_t)clampi(cs.ch_layer + d, 0, 15);
            if (k == 3)
                cs.ch_drums = (uint8_t)clampi(cs.ch_drums + d, 0, 15);
            cf_send_config();
            break;
        case GLO_RESET:                                  /* Reset: K4 arms it (the steps after: SAVE) */
            if (k == 3 && !cfr.go) {
                cfr.arm = (uint8_t)(d > 0);
                cfr.fin = 0;
                cfr.hold = 0;
            }
            break;
        default:
            if (k == 0)
                cs.vel = (uint8_t)clampi(cs.vel + d * 4, 1, 127);
            if (k == 1)
                cs.glide_always = (uint8_t)(d > 0);
            if (k == 2)
                cs.lights = (uint8_t)(d > 0);
            if (k == 3)
                {                        /* Wait, Move, Strike: from holding the chord to striking it */
                    static const uint8_t ORD[CF_NRT] = {CF_RT_WAIT, CF_RT_MOVE, CF_RT_STRIKE, CF_RT_CHORD};
                    int i = 0;
                    while (i < CF_NRT - 1 && ORD[i] != cs.retrig)
                        i++;
                    cs.retrig = ORD[clampi(i + (d > 0 ? 1 : -1), 0, CF_NRT - 1)];
                }
            cf_send_config();
            break;
        }
        break;
    default:
        break;
    }
}

/* --------------------------------------------------------- the left side --- */
static void cf_pop(uint32_t kind, uint32_t ms)
{
    /* Never hide feedback from a new gesture under the mode card. */
    bio.switched = 0;
    cu.pop = (uint8_t)kind;
    cu.pop_until = cu.now + ms;
}
static void cf_message(const char *s)
{
    uint32_t i;
    str_cpy(cu.msg, s, sizeof cu.msg);
    for (i = 0; cu.msg[i] && cu.msg[i] != '\n'; i++)
        ;
    cf_pop(POP_MSG, cu.msg[i] ? 2000u : 1200u);  /* (two lines: longer to read; 2 s, as the first take's hint) */
}
/* what the kept files (upreset.c, fm6_store.c) say goes into the message popup */
static void ui_message(const char *s) { cf_message(s); }
static void ui_say(const char *a, const char *b)
{
    char m[24];
    str_cpy(m, a, sizeof m);
    str_cpy(m + str_len(m), b, (uint32_t)(sizeof m - str_len(m)));
    cf_message(m);
}

static uint32_t screen_pages(uint32_t scr)
{
    if (scr == SCR_GLO)
        return bio_pref.unlocked ? GLO_NPAGE : GLO_BIOTRON;                        /* Display, MIDI, OTG & BLE, Channels, Play, Reset (cf_state.h) */
    if (scr == SCR_ENV)
        return 3u;                               /* chord + bass, chord, bass */
    if (scr == SCR_ARP)
        return 2u;                               /* Pattern, Feel */
    if (scr == SCR_SAVE)
        return CF_SAVE_NPG;                      /* the chord's sound, the bass's, the LAYER's (a pattern's copy: OCT+
                                                  * held on the SEQUENCER, cf_sequi.c) */
    if (scr == SCR_EDIT)
        return cfe_npages(cu.edit_part, cu.edit_sec);
    return 1u;
}

/* a page turned (SELECT): which way, when; the picture slides in from that side, that arrow lights (cf_views.c) */
static uint32_t cv_turn_ms;
static int8_t cv_turn_dir;
static void cv_turned(int d)
{
    cv_turn_ms = cu.now ? cu.now : 1u;
    cv_turn_dir = (int8_t)(d > 0 ? 1 : -1);
}

static void ui_select(int d)                     /* SELECT: the bass sound, or a screen's page */
{
    CFU_ENCODER(0u, d);
    if (bio.intro) return;
    if (bio.guide) {
        int step = bio.guide + d;
        if (step > 3 && bio.guide == 3) bio_guide_done('F');
        else {
            int page = clampi(step, 1, 3);
            if (page != bio.guide) cv_turned(d);
            bio.guide = (uint8_t)page;
        }
        return;
    }
    if (cu.scr == SCR_ARP) {
        if (bio.edit) return;
        bio.depth_ms = 0;                         /* prefer the new SELECT slide over a closing ARP */
    }
    if (cu.scr == SCR_DRUM) {                    /* the drum machine: the rhythm (OCT+ held: the pattern it goes into) */
        if (dmc.down)
            dm_copy_turn(d);
        else
            dm_select(d);
        return;
    }
    if (cu.scr == SCR_SEQ) {                     /* the METRONOME: where its SEQ goes, the SEQUENCER or the drum machine
                                                  * (it took the bass sound, as HOME's SELECT; the bass sound stays on
                                                  * HOME and the other pages) */
        int v = clampi(dm_seq_to + d, 0, 1);
        if (v != dm_seq_to)
            cv_turned(d);
        dm_seq_to = (uint8_t)v;
        return;
    }
    if (cu.scr == SCR_SQ) {                      /* SEQUENCER: the top row, the patterns A..J and the song (0.7, knob swap
                                                  * B: the upper knob turns the top row, the owner's pick) */
        sq_algo(d);
        return;
    }
    if (cu.scr == SCR_SQED) {                    /* a track: its step (DRUMS: its bar) */
        sq_carry_turn(d);
        return;
    }
    if (cu.scr == SCR_ENV) {                     /* chord + bass (linked: the bass follows), chord, bass, the LAYER */
        cu.env_tgt = (uint8_t)wrapi(cu.env_tgt + d, 4);
        cv_turned(d);
        if (cu.env_tgt < 3u) {                   /* (the LAYER's page leaves the chord and bass linked or not) */
            cs.env_link = (uint8_t)(cu.env_tgt == 0u);
            if (cs.env_link)
                cf_env_follow(), cf_edited(1u);
        }
        cf_send_config();                        /* (the keys play the LAYER on its page) */
        return;
    }
    if (cu.scr == SCR_EDIT) {
        int was = cu.page[SCR_EDIT];
        cu.page[SCR_EDIT] = (uint8_t)clampi(cu.page[SCR_EDIT] + d, 0, (int)screen_pages(SCR_EDIT) - 1);
        if (cu.page[SCR_EDIT] != was)
            cv_turned(d);
        return;
    }
    if (cu.scr == SCR_FX) {                      /* FX: the effect along the chain */
        cu.fx_pos = (uint8_t)clampi(cu.fx_pos + d, 0, CFX_N - 1);
        return;
    }
    if (screen_pages(cu.scr) > 1u) {
        cu.page[cu.scr] = (uint8_t)wrapi(cu.page[cu.scr] + d, (int)screen_pages(cu.scr));
        cv_turned(d);
        if (cu.scr == SCR_SAVE)
            cf_send_config();                    /* (the LAYER's page: the keys play its sound) */
        if (cu.scr == SCR_SAVE) {                /* the other part: its sound, its name */
            uint32_t part = cf_save_part();
            cu.save_del = 0;
            cu.save_new = cf_snd[part].kind == PK_INIT || !(cu.edited[part] || cf_snd[part].kind == PK_USER);
            cf_save_name_init();
        }
        return;
    }
    if (cu.scr == SCR_SEL) {                     /* SEL: SELECT picks the button to edit, as the keys do */
        int nb = (cs.chord.algo == CF_ALG_TOP || cs.chord.algo == CF_ALG_TOP_LOCK) ? CF_TOP_NBTN : CF_SIDE_NBTN;
        cu.sel_btn = (uint8_t)wrapi(cu.sel_btn + d, nb);
        return;
    }
    cf_snd_step(CF_PART_BASS, d);
    if (cs.env_link)
        cf_env_follow();
    ui_snd_heard(CF_PART_BASS);
    cf_pop(POP_SOUND_BASS, 1200);
}
static void ui_presets(int d)                    /* PRESETS: the chord sound (a sequencer's track open: its sound) */
{
    if (bio.guide || bio.intro) return;
    CFU_ENCODER(2u, d);
    if (dm_holding()) {                          /* (EDIT held in DRUMS: a rhythm for them, cf_dmui.c) */
        dm_hold_turn(d);
        return;
    }
    if (cu.scr == SCR_SQED || (cu.scr == SCR_SQ && squ.pat < SQ_NPAT)) {
        sq_presets(d);                           /* (the pattern's own sound for the frame's track: 0.5) */
        return;
    }
    cf_snd_step(CF_PART_CHORD, d);
    if (cs.env_link)                             /* linked: the bass takes the new sound's envelope */
        cf_env_follow();
    ui_snd_heard(CF_PART_CHORD);
    cf_pop(POP_SOUND_CHORD, 1200);
}
static void ui_algo(int d)                       /* ALGORITHM: the chord algorithm (FX: moves the effect) */
{
    if (bio.guide || bio.intro) return;
    CFU_ENCODER(1u, d);
    if (cu.scr == SCR_FX) {
        cfx_move(d);
        return;
    }
    if (cu.scr == SCR_SQ) {                      /* SEQUENCER: the frame in the list under the tabs, the track (the
                                                  * song: the place) (0.7: it was SELECT's) */
        sq_pick(d);
        return;
    }
    {   /* ALGORITHM turns through the Lock variants first (the owner's order): Top Lock, Top, Side Lock, Side. The
         * stored ids stay CF_ALG_*: only the knob's order is this one. */
        static const uint8_t ORDER[CF_NALGS] = {CF_ALG_TOP_LOCK, CF_ALG_TOP, CF_ALG_SIDE_LOCK, CF_ALG_SIDE};
        int at = 0;
        while (at < CF_NALGS - 1 && ORDER[at] != cs.chord.algo)
            at++;
        cs.chord.algo = ORDER[clampi(at + d, 0, CF_NALGS - 1)];
    }
    cu.sel_btn = cs.chord.algo >= CF_ALG_SIDE ? 0u : sel_first();
    cf_send_config();
    cf_pop(POP_ALGO, 1400);
}

/* --------------------------------------------------------------- buttons --- */
/* the sound of the sequencer's track left last (the chord's, the bass's, the LAYER's; 0xFF: none yet): EDIT, ENV and
 * SAVE open on it (the owner, 2026-10-19: what was edited before HOME is what the editors take) */
static uint8_t cu_ctx = 0xFF, cu_env_prev;
static void ui_ctx_from_track(uint32_t trk)
{
    static const uint8_t PART[SQ_NTRK] = {CF_PART_CHORD, CF_PART_BASS, CF_PART_LAYER, 0xFF};
    uint8_t p = PART[trk % SQ_NTRK];
    if (p == 0xFFu)
        return;                                  /* (DRUMS: the editors stay as they were) */
    cu_ctx = p;
    cu.edit_part = p;
    cu.page[SCR_EDIT] = 0;
    if (p == CF_PART_LAYER && cu.env_tgt != 3u) {   /* (ENV: the LAYER's page; back to where it was after) */
        cu_env_prev = cu.env_tgt;
        cu.env_tgt = 3;
    } else if (p != CF_PART_LAYER && cu.env_tgt == 3u) {
        cu.env_tgt = cu_env_prev < 3u ? cu_env_prev : (cs.env_link ? 0u : 1u);
    }
}

static void ui_open(uint32_t scr)
{
    cf_bt_hold = 0;
    uint32_t was = cu.scr;
    bio.edit = 0;
    bio.depth_ms = 0;
    bio.switched = 0;
    if (sq_screen(was) && !sq_screen(scr) && scr != SCR_SEQ)
        ui_ctx_from_track(squ.trk);
    cu.scr = (uint8_t)(scr == was && scr != SCR_HOME ? SCR_HOME : scr);
    if (cu.scr == SCR_SEQ && was != SCR_SEQ)
        dm_seq_to = 0;                           /* (the carousel starts on the SEQUENCER: SEQ twice opens it, as before) */
    if (cu.scr == SCR_SEL && cf_is_off(&cs.chord, cu.sel_btn))
        cu.sel_btn = sel_first();
    if ((was == SCR_SEQ || sq_screen(was)) != (cu.scr == SCR_SEQ || sq_screen(cu.scr)))
        cf_send_metro();
    if (sq_screen(was) || sq_screen(cu.scr) || was == SCR_EDIT || cu.scr == SCR_EDIT || was == SCR_ENV ||
        cu.scr == SCR_ENV || was == SCR_SAVE || cu.scr == SCR_SAVE)   /* (the LAYER open or left: where the keys play,
                                                  * cf_send_config) */
        cf_send_config();
    squ.help = squ.help_hold = 0;
    if (cu.scr != was) {                         /* a hold begun on one screen does nothing on the next: OCT+ held in a
                                                  * track and let go on the SEQUENCER copied a pattern, SEL held cleared
                                                  * a track there at once, REC let go on HOME started a take (a review,
                                                  * 2026-10-19) */
        squ.oct_down = squ.sel_down = 0;
        squ.ocpy = squ.cpy = 0;
        cu.rec_hold = 0;
    }
}

/* GLOBAL > Reset: everything the user made goes (cf_backup.c cf_factory_erase), after three steps, each its own
 * gesture (the owner, 2026-10-19: "полный резет, с подтверждениями несколькими"): K4 to Reset; SAVE held 3 s; SAVE
 * once more within 6 s. Leaving the page, letting SAVE go early or the 6 s passing undoes them */
static int cf_reset_page(void) { return cu.scr == SCR_GLO && cu.page[SCR_GLO] == GLO_RESET; }
static void cf_reset_poll(void)                  /* every frame */
{
    uint32_t now = cu.now;
    if (cfr.go) {                                /* (a frame or two of "Resetting" on the screen first) */
        if (now - cfr.go_ms > 250u && cfr.go == 1u) {
            cfr.go = 2;
            cf_factory_erase();                  /* (the unit restarts; the emulator says what to do) */
            cf_message("Reset done: restart");
        }
        return;
    }
    if (!cf_reset_page()) {
        cfr.arm = cfr.fin = 0;
        cfr.hold = 0;
        return;
    }
    if (cfr.hold) {
        if (!((fm1_in.buttons >> panel.btn[B_SAVE]) & 1u)) {
            cfr.hold = 0;                        /* (let go early: nothing) */
            cf_message("Hold [SAVE] 3 seconds");
        } else if (now - cfr.hold >= CF_RESET_HOLD_MS) {
            cfr.hold = 0;
            cfr.fin = 1;
            cfr.fin_ms = now;
        }
    }
    if (cfr.fin && now - cfr.fin_ms > CF_RESET_ASK_MS) {
        cfr.fin = cfr.arm = 0;
        cf_message("Reset cancelled");
    }
}
/* SAVE on the Reset page: the next step, or how to begin */
static void cf_reset_save(void)
{
    if (cfr.go)
        return;
    if (cfr.fin) {
        cfr.fin = 0;
        cfr.go = 1;
        cfr.go_ms = cu.now;
        cf_post(CFE_SEQ, 0, 0, 0);               /* (the sequencer stops) */
    } else if (cfr.arm) {
        cfr.hold = cu.now ? cu.now : 1u;
    } else {
        cf_message("Turn [KNOB4] to Reset");
    }
}

/* REC went down: the audio side marks the moment, as the scan saw it (the frame lets a button through later than the
 * keys: a chord struck just after REC can get there first), and the chord begun since is the take's (0.6.1) */
static void cf_rec_down(void)
{
    uint32_t age = (fm1_ticks() - CF_BTN_T0(panel.btn[B_REC] % 14u)) / FM1_TICKS_PER_US / 1000u;
    cf_post(CFE_SEQ, 8, age <= 250u ? age : 0u, 0);
}
static void ui_button(uint32_t b)
{
    CFU_BUTTON(b);
    /* Playing and changing octave are not navigation. Keep the guide
     * through the handoff, while HOME and page shortcuts still work. */
    if (bio.guide && b != B_OCTDN && b != B_OCTUP && b != B_PLAY) {
        bio_guide_done(b == B_HOME ? 'H' : 'B');
        if (b == B_HOME) { ui_open(SCR_HOME); return; }
    }
    if (cfr.go)                                  /* (erasing: no button any more) */
        return;
    if (cu.scr == SCR_GLO && cu.page[SCR_GLO] == GLO_OTG && b == B_SAVE) {
        if (cf_bt_can_run()) {
            cf_bt_hold_peer = (uint8_t)!!cf_ble_peer_connected();
            cf_bt_hold = cu.now ? cu.now : 1u;
        }
        else cf_message(cf_bt_action == CFBT_KEEP ? "Turn [KNOB4] to choose" : "Follow the step on screen");
        return;
    }
    if (cf_reset_page() && b == B_SAVE) {
        cf_reset_save();
        return;
    }
    if (cfr.fin && b != B_SAVE) {                /* (the last question: any other button says no) */
        cfr.fin = cfr.arm = 0;
        cf_message("Reset cancelled");
        return;
    }
    if (cu.scr == SCR_DRUM) {                    /* the rhythm machine: the SEQUENCER's grammar (the owner on rc3: "когда в
                                                  * неё заходишь не должны нажиматься кнопки других вкладок, как и в
                                                  * секвенсоре", "гло должна быть с подсказками"): HOME and SEQ leave, the
                                                  * other pages' buttons do nothing and are dark, GLO shows the help */
        if (b == B_FX || b == B_ENV || b == B_LFO || b == B_ARP || b == B_SAVE)
            return;
        if ((b == B_PLAY || b == B_REC) && dm_copying()) {   /* (OCT+ held, a pattern picked: called off, as the EDIT
                                                  * hold is) */
            dmc.off = 1;
            return;
        }
        if (b == B_EDIT) {                       /* (EDIT opens, as in the SEQUENCER: the rhythm as a new pattern, its
                                                  * DRUMS; rc5) */
            dm_make_pattern();
            return;
        }
        if (b == B_GLO) {
            squ.glo_down = cu.now ? cu.now : 1u;
            return;
        }
    }
    if (cu.scr == SCR_SQED && squ.sel_down && !squ.cpy &&
        (b == B_PLAY || b == B_REC || b == B_EDIT || b == B_OCTUP))
        squ.sel_off = 1;                         /* (SEL held in a track: these call its clear off, and do their own) */
    if (sq_screen(cu.scr)) {                     /* the sequencer's own: EDIT / SEL open, SEL clears, SAVE back, GLO */
        if (cu.scr == SCR_SQED && b == B_ARP) {  /* ARP in a track: its own arpeggiator on / off (CHORDS, LAYER) */
            sq_arp_toggle();
            return;
        }
        if (cu.scr == SCR_SQED && b == B_EDIT) { /* EDIT held in a track: SELECT moves the frame's chord */
            sq_edit_press();
            return;
        }
        if (b == B_FX || b == B_ENV || b == B_LFO || b == B_ARP ||
            (cu.scr == SCR_SQ && b == B_SAVE))   /* (SAVE: nothing on the SEQUENCER; a pattern's copy is OCT+'s) */
            return;                              /* (no way out to another screen here but HOME and SEQ: the owner,
                                                  * 2026-10-19; their lights are off) */
        if (cu.scr == SCR_SQ && b == B_EDIT) {
            if (sq_open()) {
                ui_open(SCR_SQED);
                squ.nofr = 0;                    /* (opened: the frame where it was) */
                sq_hint_once(SQH_TRACK);         /* (the first track opened: the way back) */
            }
            return;
        }
        if (cu.scr == SCR_SQ && b == B_SCL) {      /* SEL takes one thing out of the frame, never many: on the song its
                                                  * pattern (the pattern stays); a track: nothing at a tap, held 1 s it
                                                  * is cleared (sq_sel_poll) */
            if (squ.pat == SQ_SONGPG) {
                sq_song_remove();
            } else {
                squ.sel_down = cu.now ? cu.now : 1u;
                squ.cpy = 0;
                sqh.busy = 0;                    /* (an action of its own: one undo) */
                sq_undo_poll();
            }
            return;
        }
        if (cu.scr == SCR_SQED && b == B_SCL) {   /* (a tap clears on its release, a hold let go clears the window, held
                                                  * with SELECT turned it erases: sq_sel_poll; a take: nothing) */
            if (squ_rec_on())
                return;
            squ.sel_down = cu.now ? cu.now : 1u;
            squ.cpy = squ.sel_off = squ.sel_cue = 0;
            sqh.busy = 0;                        /* (SEL begins an action of its own: undo takes back the erase
                                                  * alone, not what was written just before) */
            sq_undo_poll();
            return;
        }
        if (cu.scr == SCR_SQED && b == B_SAVE) {
            ui_open(SCR_SQ);
            return;
        }
        if (b == B_GLO) {
            squ.glo_down = cu.now ? cu.now : 1u;
            return;
        }
        if ((b == B_PLAY || b == B_REC) && dm_holding()) {   /* (EDIT held in DRUMS: called off, cf_dmui.c) */
            dm_hold_cancel();
            return;
        }
        if (b == B_PLAY) {                       /* the pattern shown round, or the song from the place picked */
            sq_play();
            return;
        }
        if (b == B_REC) {                        /* a tap: a take; held 1 s: undo (cf_loop_poll) */
            cu.rec_hold = cu.now ? cu.now : 1u;
            cu.rec_fired = 0;
            cf_rec_down();
            return;
        }
    }
    switch (b) {
    case B_HOME:
        if (cu.scr == SCR_HOME && cf_bio_link) {
            bio_role(bio_next_mode());
        } else ui_open(SCR_HOME);
        break;
    case B_SCL:                                  /* (the drum machine: SEL takes the rhythm's own KIT and SWING back) */
        if (cu.scr == SCR_DRUM)
            dm_sel();
        else
            ui_open(SCR_SEL);
        break;
    case B_ENV: ui_open(SCR_ENV); break;
    case B_LFO: ui_open(SCR_BASS); break;
    case B_EDIT: ui_open(SCR_EDIT); break;
    case B_GLO: ui_open(SCR_GLO); break;
    case B_FX: ui_open(SCR_FX); break;
    case B_ARP:
        if (cu.scr == SCR_ARP && bio_arp()) {
            bio.edit ^= 1;
            cv_turn_ms = 0;
            cu.pop = POP_NONE;
        } else ui_open(SCR_ARP);
        break;         /* (its ON/OFF is K1 there, as an effect's: the owner's) */
    case B_SEQ:                                  /* METRONOME, again the SEQUENCER (or the drum machine: the METRONOME's
                                                  * carousel), again HOME */
        if (cu.scr == SCR_SEQ) {
            /* Opening the sequencer must keep the playing pattern or song selected. */
            if (!dm_seq_to && cf_sn.sq_on)
                squ.pat = (uint8_t)(cf_sn.sq_song ? SQ_SONGPG : cf_sn.sq_pat % SQ_NPAT);
            ui_open(dm_seq_to ? SCR_DRUM : SCR_SQ);
        } else
            ui_open(sq_screen(cu.scr) || cu.scr == SCR_DRUM ? SCR_HOME : SCR_SEQ);
        break;
    case B_SAVE:                                 /* on SAVE: held 1 s saves, a tap goes HOME (cf_save_poll) */
        if (cu.scr == SCR_SAVE) {
            cu.save_hold = cu.now ? cu.now : 1u;
        } else {
            cf_save_open();
        }
        break;
    case B_PLAY:                                 /* the last pattern plays / stops (cf_sequi.c sq_home_play) */
        if (cu.scr == SCR_DRUM)
            dm_page_play();
        else
            sq_home_play();
        break;
    case B_REC:                                  /* a tap records a new pattern, a hold undoes (cf_rec_poll) */
        cu.rec_hold = cu.now ? cu.now : 1u;
        cu.rec_fired = 0;
        cf_rec_down();
        break;
    case B_OCTDN:
    case B_OCTUP:
        if (b == B_OCTUP && (cu.scr == SCR_SQED || (cu.scr == SCR_SQ && squ.pat < SQ_NPAT)) &&
            !((fm1_in.buttons >> panel.btn[B_OCTDN]) & 1u)) {   /* held with SELECT turned (a track) it copies the
                                                  * frame's bar, with ALGORITHM turned (SEQUENCER) the pattern; a tap is
                                                  * OCT+ on its release (sq_oct_poll) */
            squ.oct_down = cu.now ? cu.now : 1u;
            squ.ocpy = 0;
            break;
        }
        if (b == B_OCTUP && cu.scr == SCR_DRUM && !((fm1_in.buttons >> panel.btn[B_OCTDN]) & 1u)) {
            dm_copy_press();                     /* (the rhythm page: held with SELECT turned it copies the rhythm into a
                                                  * pattern; a tap is OCT+ on its release, cf_dmui.c dm_copy_poll) */
            break;
        }
        if ((fm1_in.buttons & ((1u << panel.btn[B_OCTDN]) | (1u << panel.btn[B_OCTUP]))) ==
            ((1u << panel.btn[B_OCTDN]) | (1u << panel.btn[B_OCTUP]))) {
            cs.chord.octave = 0;                 /* both: back to 0, and every note let go */
            squ.oct_down = 0;                    /* (the OCT+ waiting for its release on the sequencer's screens: not
                                                  * after this; it left the octave at +1) */
            squ.ocpy = 0;
            dm_copy_cancel();                    /* (.. nor the rhythm page's) */
            cf_post(CFE_PANIC, 0, 0, 0);
        } else {
            cs.chord.octave = (int8_t)clampi(cs.chord.octave + (b == B_OCTUP ? 1 : -1), -3, 3);
        }
        cf_send_config();
        cf_pop(POP_OCTAVE, 900);
        break;
    default: break;
    }
}

/* ---------------------------------------------------------------- SAVE --- */
/* SAVE keeps a part's sound (cf_sound.c cf_snd_save): SELECT the part (the one being edited, else the chord, opens),
 * K1 over itself or as new (a sound not edited: as new), K2 the letter, K3 what it is; SAVE held 1 s saves */
static void cf_save_name_init(void)
{
    uint32_t part = cf_save_part(), n;
    str_cpy(cu.save_name, cf_snd[part].name, sizeof cu.save_name);
    n = str_len(cu.save_name);
    if (cu.save_new && n + 2u <= 12u)            /* a new one: its name with a 2, to tell them apart */
        str_cpy(cu.save_name + n, " 2", 3);
    cu.save_cur = (uint8_t)(str_len(cu.save_name) ? str_len(cu.save_name) - 1u : 0u);
}
static void cf_save_open(void)
{
    uint32_t part = cu.scr == SCR_EDIT ? cu.edit_part : cu.scr == SCR_ENV ? env_part() : cu_ctx < 3u ? cu_ctx :
                    (!cu.edited[0] && cu.edited[1]) ? 1u : (!cu.edited[0] && cu.edited[2]) ? 2u : 0u;
    cu.page[SCR_SAVE] = (uint8_t)part;
    cu.save_new = cf_snd[part].kind == PK_INIT || !(cu.edited[part] || cf_snd[part].kind == PK_USER);
    cu.save_hold = 0;
    cu.save_del = 0;
    cf_save_name_init();
    ui_open(SCR_SAVE);
}
/* a user sound replaced (m: it now) or deleted (m 0): every pattern that keeps it as its own takes it as it is now,
 * or goes back to HOME's sound (its tweak on it with it), so no pattern keeps a sound that is gone (its letter on HOME,
 * PRESETS turning its sound) */
static void ui_snd_slot_changed(uint32_t slot, const cf_snd_t *m)
{
    uint32_t p, t;
    for (p = 0; p < SQ_NPAT; p++)
        for (t = 0; t < 3u; t++) {
            const cf_sref_t *r = &cfps.r[p][t];
            if (!r->own || r->kind != PK_USER || r->slot != slot)
                continue;
            if (m) {
                cfps_set(p, t, m);
            } else {
                cfps_set(p, t, 0);
                cfk_drop(p + 1u, t);
            }
        }
}
static void cf_save_delete(void)
{
    uint32_t part = cf_save_part();
    char b[24], nm[13];
    int res;
    cf_sref_t home[3];
    uint32_t cur = sq_cur_pat(), slot = cf_snd[part].slot;
    str_cpy(nm, cf_snd[part].name, sizeof nm);
    sq_home_keep(home);
    res = cf_snd_delete(part);
    if (res) {
        cf_message(res == -1 ? "Only your sounds delete" : res == -3 ? "Safe mode: no saving" : "Delete error");
        return;
    }
    sq_home_put(home);                           /* (the row moved: HOME's sounds follow, as what they are) */
    cfk_drop(cur < SQ_NPAT && cfps.r[cur][part].own ? cur + 1u : 0u, part);
    ui_snd_slot_changed(slot, 0);                /* (only a user sound deletes: its slot) */
    cu.edited[part] = 0;
    cu.save_del = 0;
    str_cpy(b, "Deleted ", sizeof b);
    str_cpy(b + str_len(b), nm, 13);
    cf_message(b);
    ui_open(SCR_HOME);
}
static void cf_save_do(void)
{
    uint32_t part = cf_save_part(), i, n;
    char name[13], b[24], num[4];
    int res;
    str_cpy(name, cu.save_name, sizeof name);
    for (n = str_len(name); n && name[n - 1u] == ' '; n--)   /* (no trailing spaces) */
        name[n - 1u] = 0;
    for (i = 0; name[i] == ' '; i++)
        ;
    {
        cf_sref_t home[3];
        uint32_t cur = sq_cur_pat();
        int own = cur < SQ_NPAT && cfps.r[cur][part].own;
        sq_home_keep(home);
        res = cf_snd_save(part, cu.save_new, name + i);
        if (res) {
            cf_message(res == -1 ? "No free slot (32 used)" : res == -2 ? "INIT: save it as new" :
                       res == -3 ? "Safe mode: no saving" : "Save error");
            return;
        }
        sq_home_put(home);                       /* (the row moved: HOME's sounds follow, as what they are) */
        if (!cu.save_new && cf_snd[part].kind == PK_USER)
            ui_snd_slot_changed(cf_snd[part].slot, &cf_snd[part]);   /* (replaced, maybe renamed: who keeps it) */
        if (own) {                               /* (the pattern's own sound is the saved one now, its tweak in it) */
            cfps_set(cur, part, &cf_snd[part]);
            cfk_drop(cur + 1u, part);
            cfk_take(part, cur + 1u);
        } else {
            if (part == CF_PART_LAYER)
                cs.snd_layer = (uint16_t)cf_snd_pos(part);
            else
                cs.snd[part] = (uint16_t)cf_snd_pos(part);
            cfk_drop(0, part);
            cfk_take(part, 0);
        }
    }
    cu.edited[part] = 0;
    snd_num(cf_snd_pos(part), num);
    str_cpy(b, "Saved ", sizeof b);
    str_cpy(b + str_len(b), num, 4);
    str_cpy(b + str_len(b), " ", 2);
    str_cpy(b + str_len(b), cf_snd[part].name, 13);
    cf_message(b);
    ui_open(SCR_HOME);
}
/* every frame: PLAY and REC, a tap (on its release) or a hold. PLAY held 0.6 s: the LOOPER screen; REC tapped: the
 * loop's action and the LOOPER screen; REC held 1 s: the last layer undone (as ChoralRoot's) */
static void cf_rec_poll(void)
{
    if (cf_sn.ext_clock && cf_sn.ext_bpm >= 30u && cf_sn.ext_bpm <= 300u && cf_sn.ext_bpm != cs.bpm) {
        cs.bpm = cf_sn.ext_bpm;                  /* (MIDI clock in: the tempo it makes, on the knobs; the audio side
                                                  * has it already) */
        fm1_irq_off();
        cfp_cfg.bpm = cs.bpm;
        fm1_irq_on();
    }
    if (cu.rec_hold && sq_screen(cu.scr)) {      /* the sequencer: a tap records, held 1 s undoes (as on HOME) */
        int held = (fm1_in.buttons >> panel.btn[B_REC]) & 1u;
        if (held && !cu.rec_fired && cu.now - cu.rec_hold >= 1000u) {
            cu.rec_fired = 1;
            sq_home_undo();                      /* (as on HOME: a take under way dropped, else the last change; an
                                                  * undone take shows the pattern before it) */
            if (cu.scr == SCR_SQED && sq_empty(sq_cur()))
                ui_open(SCR_SQ);                 /* (the pattern back to nothing: its tracks) */
            else if (cu.scr == SCR_SQED)
                sq_clamp();
        } else if (!held) {
            if (!cu.rec_fired)
                sq_rec_tap();
            cu.rec_hold = 0;
        }
        return;
    }
    if (cu.rec_hold) {                           /* away from the sequencer: a tap a new pattern, held 1 s undo */
        int held = (fm1_in.buttons >> panel.btn[B_REC]) & 1u;
        if (held && !cu.rec_fired && cu.now - cu.rec_hold >= 1000u) {
            cu.rec_fired = 1;
            sq_home_undo();
        } else if (!held) {
            if (!cu.rec_fired) {
                if (cu.scr == SCR_DRUM)
                    dm_page_rec();
                else
                    sq_home_rec();
            }
            cu.rec_hold = 0;
        }
    }
}

/* every frame: SAVE held on the SAVE screen */
static void cf_save_poll(void)
{
    int held;
    if (!cu.save_hold)
        return;
    held = (fm1_in.buttons >> panel.btn[B_SAVE]) & 1u;
    if (cu.scr != SCR_SAVE) {
        cu.save_hold = 0;
    } else if (held && cu.now - cu.save_hold >= 1000u) {
        cu.save_hold = 0;
        if (cu.save_del)
            cf_save_delete();
        else
            cf_save_do();
    } else if (!held) {                          /* a tap: back HOME, as every screen's own button */
        cu.save_hold = 0;
        ui_open(SCR_HOME);
    }
}

/* ------------------------------------------------------------- the keys --- */
/* on SEL a chord button pressed is also picked for editing (it still plays) */
static void ui_note_key_aged(int key, int down, int age_ms);
/* HOME's PRESETS / SELECT changed the sound you hear (0.5): the current pattern's own, if it has one, else HOME's */
static void ui_snd_heard(uint32_t part)
{
    uint32_t cur = sq_cur_pat();
    if (cur < SQ_NPAT && cfps.r[cur][part].own) {
        cfps_set(cur, part, &cf_snd[part]);
        cfk_drop(cur + 1u, part);                /* (another sound: its tweak goes) */
        cfk_take(part, cur + 1u);
        return;
    }
    if (part == CF_PART_CHORD)
        cs.snd[0] = (uint16_t)cf_snd_pos(CF_PART_CHORD);
    else if (part == CF_PART_BASS)
        cs.snd[1] = (uint16_t)cf_snd_pos(CF_PART_BASS);
    cfk_drop(0, part);
    cfk_take(part, 0);
}
static void ui_note_key(int key, int down) { ui_note_key_aged(key, down, -1); }
static void ui_note_key_aged(int key, int down, int age_ms)   /* age_ms: -1 the scan's (CF_KEY_T0) */
{
    int idx;
    if (sq_key(key, down))                       /* (DRUMS: the keys pick the drum and set the steps) */
        return;
    if (cu.scr == SCR_EDIT && cf_key_is_upper(key)) {   /* EDIT: OP1..OP6 PIT GLO pick, MONO / POLY: bass / chords */
        int u = 0, k;
        for (k = 0; k < key; k++)
            u += cf_key_is_upper(k);
        if (down) {
            if (u < CFE_NSEC) {
                cu.edit_sec = (uint8_t)u;
                cu.page[SCR_EDIT] = (uint8_t)clampi(cu.page[SCR_EDIT], 0, (int)cfe_npages(cu.edit_part, (uint32_t)u) - 1);
            } else if (u >= 8 && u <= 10) {      /* MONO the bass's sound, POLY the chord's (the keys' print: the
                                                  * owner, 2026-10-19), the next the LAYER's */
                cu.edit_part = (uint8_t)edit_key_part(u);
                cu.page[SCR_EDIT] = 0;
                cf_send_config();                /* (the keys play the sound edited: the LAYER's too) */
            }
        }
        return;
    }
    if (down && cu.scr == SCR_SEL && cf_key_role_cfg(&cs.chord, key, &idx) == CF_ROLE_BUTTON &&
        !cf_is_off(&cs.chord, idx))
        cu.sel_btn = (uint8_t)idx;
    {                                            /* (a key down goes with its age: how long ago the scan saw it closed,
                                                  * hal/fm1_input.h note_t0. A frame may draw for tens of ms before the
                                                  * keys are read: a take puts the chord where it was played, not where
                                                  * the frame let it through. The owner, 2026-10-20: a take from HOME
                                                  * "квантизируется не супер по таймингу") */
        uint32_t age = !down ? 0u : age_ms >= 0 ? (uint32_t)age_ms : (fm1_ticks() - CF_KEY_T0(key % 27)) / FM1_TICKS_PER_US / 1000u;
        cf_post(CFE_KEY, (uint32_t)key, age <= 250u ? age : 0u, down);   /* (longer: stale, none) */
    }
}

/* the keys, between the frame's tile rows too. Keys that changed in one scan went at once: the ones let go first,
 * then the chord buttons pressed, then the roots, so the new chord sounds with its new buttons (in key order a root
 * could come first and strike with the old ones: the owner heard the last chord slip in) */
/* an outside keyboard's notes (NOTES IN FM-1 keys or Roots; cf_out.c cf_xq): FM-1 keys folds each note by octaves
 * into F3..G5 and presses that key (the FM-1's own key down too: nothing more); Roots sends it as a root at its
 * pitch, but on the SEQUENCER's DRUMS row, where the keys are drum pads, as a key. A note goes up the way it went down */
static uint8_t bio_note[128] __attribute__((section(".pool")));
/* During the boot logo and the connection cue keep only keys still
 * down, in press order. Never play back a backlog of old MIDI events. */
static uint8_t bio_pending[128] __attribute__((section(".pool")));
static void bio_wait_key(unsigned n, int down)
{
    unsigned i = 0;
    while (i < bio.pending && bio_pending[i] != n) ++i;
    if (down) {
        if (i == bio.pending && i < sizeof bio_pending) bio_pending[bio.pending++] = (uint8_t)n;
    } else if (i < bio.pending) {
        --bio.pending;
        for (; i < bio.pending; ++i) bio_pending[i] = bio_pending[i + 1];
    }
}
static uint32_t bio_pulse;
static void bio_key(uint32_t n, int down, uint32_t age)
{
    uint32_t v = bio_note[n], k;
    if (down) {
        uint32_t op = bio.waiting ? CFE_BIO_HELD : CFE_BIO_KEY;
        if (v) return;
        bio_pulse = fm1_ms;
        if (bio_pref.mode == BIO_ROOTS) {
            bio_note[n] = 0xff;
            if (cu.xnote[n] != 0xff) {
                ++cu.xroots;
                if (cf_post(op, CF_KEY_EXT + n, age <= 250u ? age : 0u, 1)) cf_bio_stats.roots++;
            }
            return;
        }
        for (k = n; k < 53u; k += 12u) {}
        while (k > 79u) k -= 12u;
        k -= 53u;
        int idx;
        int role = cf_key_role_cfg(&cs.chord, k, &idx);
        if (role == CF_ROLE_BUTTON && cf_is_off(&cs.chord, idx))
            return;
        bio_note[n] = (uint8_t)(k + 1u);
        if (cu.xcnt[k]++ == 0u) {
            cu.xkeys |= 1u << k;
            if (!(cu.pkeys & (1u << k)) && cf_post(op, k, age <= 250u ? age : 0u, 1) &&
                role == CF_ROLE_ROOT) cf_bio_stats.roots++;
        }
    } else if (v) {
        bio_note[n] = 0;
        if (v == 0xff) {
            if (cu.xnote[n] != 0xff) {
                if (cu.xroots) --cu.xroots;
                cf_post(CFE_ROOT, n, 0, 0);
            }
        } else {
            k = v - 1u;
            if (cu.xcnt[k] && --cu.xcnt[k] == 0u) {
                cu.xkeys &= ~(1u << k);
                if (!(cu.pkeys & (1u << k))) cf_post(CFE_KEY, k, 0, 0);
            }
        }
    }
}
static void bio_release(void)
{
    bio.pending = 0;
    for (unsigned n = 0; n < 128; ++n)
        if (bio_note[n]) bio_key(n, 0, 0);
    cf_post(CFE_BIO_RELEASE, 0, 0, 0);
}
static uint8_t cf_xsource[128] __attribute__((section(".pool"))); /* USB=1, TRS=2, BLE=4; shared pitches */
static void cf_xnote_up(uint32_t n)              /* outside note n let go: its root, or the FM-1 key it pressed */
{
    uint32_t v = cu.xnote[n & 127u], k;
    cu.xnote[n & 127u] = 0;
    cf_xsource[n & 127u] = 0;
    if (v == 0xFFu) {
        if (bio_note[n] == 0xff) return;
        if (cu.xroots)
            cu.xroots--;
        cf_post(CFE_ROOT, n, 0, 0);
    } else if (v) {
        k = v - 1u;
        if (cu.xcnt[k] && --cu.xcnt[k] == 0u) {
            cu.xkeys &= ~(1u << k);
            if (!((cu.pkeys >> k) & 1u))
                ui_note_key((int)k, 0);
        }
    }
}
/* NOTES IN or IN CH changed: every outside note still down goes up (its note-off may no longer get through: a key
 * held while IN CH moved to another channel stayed down for good) */
static void cf_xnotes_up_all(void)
{
    uint32_t n;
    for (n = 0; n < 128u; n++)
        if (cu.xnote[n])
            cf_xnote_up(n);
}
static void cf_xq_drain(void)
{
    uint32_t w, lost, lost_w[3], n;
    fm1_irq_off();
    w = cf_xq_w;
    lost = cf_xlost;
    for (n = 0; n < 3u; n++) lost_w[n] = cf_xlost_w[n];
    cf_xlost = 0;
    fm1_irq_on();
    /* MIDI can precede the very first display frame. Bind HOLD and the
     * gate to the USB session now, even during the ordinary boot logo. */
    uint32_t session = cf_bio_link ? cf_bio_session : 0;
    if (session != bio.key_session) {
        if (bio.key_session) {
            bio_release();
            cf_post(CFE_BIO_DETACH, 0, 0, 0);
        }
        bio.key_session = session;
        bio.waiting = session != 0;
        memset(bio.track_manual, 0, sizeof bio.track_manual);
        bio.arp_auto = session ? BIO_AUTO_ON | BIO_AUTO_MODE | BIO_AUTO_TIDE | BIO_AUTO_FULL : 0;
        cu_spell_update();
        if (session) {
            bio_pref.unlocked = 1;
            bio.vine = cu.now;
            cf_post(CFE_BIO_ATTACH, 0, 0, 0);
        } else if (!bio_arp()) {
            bio.edit = 0;
            bio.depth_ms = 0;
        }
        cf_send_config();
    } else if ((lost & 1u) && session) bio_release();
    if (lost)
        for (n = 0; n < 128u; n++)
            if (cf_xsource[n] & lost) {
                cf_xsource[n] &= (uint8_t)~lost;
                if (!cf_xsource[n]) cf_xnote_up(n);
            }
    while (cf_xq_r != w) {
        uint32_t e = cf_xq[cf_xq_r % CF_XQ], n = e & 0x7Fu, down = (e >> 7) & 1u, k;
        uint32_t source = (e >> 8) & CF_MKEYS, at = cf_xq_r;
        uint32_t age = fm1_ms - cf_xq_ms[cf_xq_r % CF_XQ];
        cf_xq_r++;
        if ((lost & source) && (int32_t)(at - lost_w[source == 4u ? 2u : source == 2u ? 1u : 0u]) < 0)
            continue;
        if (e & 0x800u) {
            if (!session) continue;
            if (bio.waiting) {
                bio_wait_key(n, down);
                continue;
            }
            /* Some plants refresh the same held root with an adjacent
             * Off/On pair in one USB frame. The pattern owns the gate.
             * A zero-length gap must not silence it until the next attack.
             * Do not look ahead beyond this batch or delay a real release. */
            if (!down && bio_note[n] == 0xff && cf_bio_link && cfp_cfg.arp_on &&
                ui_arp_mode() == CF_ARP_BIOTRON && cf_xq_r != w &&
                cf_xq[cf_xq_r % CF_XQ] == (e | 0x80u) &&
                cf_xq_ms[cf_xq_r % CF_XQ] - cf_xq_ms[at % CF_XQ] <= 1u) {
                cf_xq_r++;
                bio_pulse = fm1_ms;
                continue;
            }
            if (cf_bio_link || !down) bio_key(n, down, age);
            continue;
        }
        cu.idle_ms = 0;
        if (down) {
            cf_xsource[n] |= (uint8_t)source;
            if (cu.xnote[n])
                continue;                        /* (already down: a repeated note-on) */
            if (cs.notes_in == CF_NI_ROOTS && !sq_frame_trk(SQ_DRUMS)) {
                cu.xnote[n] = 0xFF;
                if (bio_note[n] == 0xff) continue;
                cu.xroots++;
                cf_post(CFE_ROOT, n, age <= 250u ? age : 0u, 1);
                continue;
            }
            for (k = n; k < 53u; k += 12u)
                ;
            while (k > 79u)
                k -= 12u;
            k -= 53u;
            cu.xnote[n] = (uint8_t)(k + 1u);
            if (cu.xcnt[k]++ == 0u) {
                cu.xkeys |= 1u << k;
                if (!((cu.pkeys >> k) & 1u))
                    ui_note_key_aged((int)k, 1, age <= 250u ? (int)age : 0);
            }
        } else {
            cf_xsource[n] &= (uint8_t)~source;
            if (!cf_xsource[n]) cf_xnote_up(n);
        }
    }
    /* Wait for both the picture and the last audio block. HOME cancels
     * the cue with its normal 4-block fade. GUIDE is already playable. */
    if (bio.waiting && bio.linked && session == bio.session && !bio.intro &&
        !cf_boot_go && !(cfb.bio && cfb.on) && cf_bio_link && session == cf_bio_session &&
        cf_evq_w - cf_evq_r < CF_EVQ - CF_NKEYS) {  /* room for every distinct key and READY */
        unsigned first = bio_pref.mode == BIO_ROOTS && bio.pending > CF_MAX_ROOTS ? bio.pending - CF_MAX_ROOTS : 0;
        for (unsigned i = first; i < bio.pending; ++i) bio_key(bio_pending[i], 1, 0);
        cf_post(CFE_BIO_READY, 0, 0, 0);
        bio.pending = bio.waiting = 0;
    }
}

static void cf_ui_pump(void)
{
    /* tap: a key pressed and let go since the last read (the scan keeps its press, hal/fm1_input.h notes_pressed): a
     * frame that drew longer than the press lost it. Right after power-on (the intro, the first full redraw) a quick
     * tap on a chord button went that way, and the roots played single notes (the owner, 2026-10-21: "после включения
     * если выбрать тип аккорда и начать играть, то сначала играются по одной ноте") */
    uint32_t now = fm1_in.notes, tap = fm1_input_note_edges() & ~now & ~cu.pkeys & ((1u << CF_NKEYS) - 1u);
    uint32_t ch = ((now ^ cu.pkeys) | tap) & ~cu.xkeys, k, pass;   /* (a key held from outside too: no change) */
    if (!cu.booted)
        return;
    if (ch) {
        for (pass = 0; pass < 3u; pass++)
            for (k = 0; k < CF_NKEYS; k++)
                if ((ch >> k) & 1u) {
                    int down = (int)(((now | tap) >> k) & 1u), idx;
                    int btn = cf_key_role_cfg(&cs.chord, (int)k, &idx) == CF_ROLE_BUTTON;
                    if ((uint32_t)(down ? (btn ? 1 : 2) : 0) == pass)
                        ui_note_key((int)k, down);
                }
        for (k = 0; k < CF_NKEYS; k++)           /* (a tap's release, after the roots it went with) */
            if ((tap >> k) & 1u & ~(cu.xkeys >> k))
                ui_note_key((int)k, 0);
        cu.idle_ms = 0;
    }
    cu.pkeys = now;
    cf_xq_drain();
    cu.keys = cu.pkeys | cu.xkeys;
}

/* Storage's suspended windows service musical keys and the MIDI note queue.
 * cf_ui_pump/sq_key only change RAM and post audio events: no preset load,
 * backup, save, screen navigation, or nested use of storage.c's scratch buffer.
 * sq_save_write snapshots the pattern/song that these keys can edit. */
static void cf_flash_input(void)
{
    cu.now = fm1_ms;
    cf_ui_pump();
}

static void cf_ui_input(void)
{
    uint32_t rel = 0, pr = fm1_input_edges(&rel), i;
    int32_t d;
    CFU_INPUT();
    CFU_MARK(CFU_SOUNDS);
    sq_home_poll();                              /* (a take from HOME ended: its bars, before its undo is kept) */
    sq_snd_poll();                               /* (the current pattern's sounds: 0.5) */
    cf_glide_migrate();                          /* (the old GLIDE into HOME's sound, once) */
    sq_undo_poll();                              /* (before the input: the state an edit starts from) */
    CFU_MARK(CFU_NOTES);
    cf_ui_pump();
    CFU_MARK(CFU_SEQUENCE);
    cf_save_poll();
    cf_reset_poll();
    cf_bt_poll();
    cf_rec_poll();
    sq_glo_poll();
    sq_write_poll();
    sq_rec_poll();
    sq_sel_poll();
    sq_oct_poll();
    sq_edit_poll();
    sq_save_poll();
    dm_poll();                                   /* (the drum machine: what was chosen last, its settings kept) */
    CFU_MARK(CFU_CONTROLS);
    for (i = 0; i < 14u; i++)
        if ((pr >> i) & 1u) {
            uint32_t b = panel_btn_of(i);
            if (b < NB)
                ui_button(b);
            cu.idle_ms = 0;
        }
    if ((d = panel_enc(EN_SELECT)) != 0)
        ui_select(d), cu.idle_ms = 0;
    if ((d = panel_enc(EN_PRESET)) != 0)
        ui_presets(d), cu.idle_ms = 0;
    if ((d = panel_enc(EN_ALGO)) != 0)
        ui_algo(d), cu.idle_ms = 0;
    for (i = 0; i < 4u; i++)
        if ((d = panel_enc(EN_K1 + i)) != 0)
            ui_knob_turn((int)i, d), cu.idle_ms = 0;
    /* The audio ISR can start exactly the content local PLAY would choose,
     * without calling UI routines or mutating the stored pattern/song. */
    if (cu.scr == SCR_DRUM || (!sq_screen(cu.scr) && dmr.last)) {
        uint32_t r = dm_cur();
        cft_target = 2u | r << 8 | dm_kit(r) << 16 | dm_swing(r) << 24;
    } else if (sq_screen(cu.scr)) {
        cft_target = squ.pat < SQ_NPAT ? 1u | (uint32_t)squ.pat << 8 :
                     sq_st.song.n ? 1u | SQ_NPAT << 8 : 0u;
    } else if (sqk.song && sq_st.song.n) {
        cft_target = 1u | SQ_NPAT << 8;
    } else {
        cft_target = sqk.last < SQ_NPAT && sq_has(sqk.last) ? 1u | (uint32_t)sqk.last << 8 : 0u;
    }

    CFU_MARK(CFU_SETTINGS);
    st_async_poll();                              /* one slice after full input, also in the idle loop */
    CFU_MARK(CFU_IDLE);
}

/* ------------------------------------------------------------ key caps --- */
static void ui_keycap(int key, cf_keycap_t *o)
{
    int idx, role = cf_key_role_cfg(&cs.chord, key, &idx), down = (cu.keys >> key) & 1u;
    const cf_chord_out_t *out = &cf_sn.out;
    if (sq_keycap(key, o))
        return;
    if (cu.scr == SCR_EDIT && cf_key_is_upper(key)) {
        int u = 0, k;
        for (k = 0; k < key; k++)
            u += cf_key_is_upper(k);
        if (u < CFE_NSEC) {
            str_cpy(o->top, cfe_key_name(cu.edit_part, (uint32_t)u), 8);
            o->style = u == cu.edit_sec ? KC_ON : KC_BTN;
        } else if (u >= 8 && u <= 10) {
            str_cpy(o->top, u == 8 ? "BAS" : u == 9 ? "CHD" : "LAY", 8);
            o->style = edit_key_part(u) == cu.edit_part ? KC_SOUNDING : KC_BTN;
        } else {
            o->style = KC_OFF;
        }
        return;
    }
    if (role == CF_ROLE_BUTTON) {
        const cf_form_t *f = cf_button_form(&cs.chord, idx);
        int hold = cf_is_off(&cs.chord, idx), on = hold ? out->hold : (out->buttons >> idx) & 1u;
        o->btn = 1;
        if (hold)
            str_cpy(o->top, "HOLD", 8);          /* (the Off form's key: HOLD since 0.5, lit while on) */
        else
            cf_form_label(f, o->top);
        /* held and in the chord: pressed; latched (Lock): lit; held but left out of the chord (a minor button with
         * a major one, cf_chord.c cfc_used): plain, so it plainly does not count */
        o->style = down && on ? KC_DOWN : on ? KC_ON : KC_BTN;
        if (cu.scr == SCR_SEL && idx == cu.sel_btn && !down)
            o->style = KC_SOUNDING;
        return;
    }
    {
        int n = cf_key_root_note(&cfc_shadow, key), pc = n % 12, i, sounding = 0;
        char nm[4];
        cf_pc_name(pc, &cu_spell, nm);
        str_cpy(o->top, nm, 8);
        if (ui_quantize() != CF_Q_OFF)
            cf_numeral(cs.chord.scale, cs.chord.tonic, pc, o->bot);
        if (o->bot[0]) {                         /* the degree as a digit, its flat or sharp kept (bVII -> b7) */
            int d = 0, j, v = 0, k = 0;
            char acc = o->bot[0] == 'b' || o->bot[0] == '#' ? o->bot[0] : 0;
            for (j = 0; o->bot[j]; j++) {
                char ch = o->bot[j];
                if (ch == 'I' || ch == 'i')
                    v++;
                else if (ch == 'V' || ch == 'v')
                    d = v ? 5 - v : 5, v = 0;
            }
            d += v;
            if (acc)
                o->bot[k++] = acc;
            o->bot[k++] = (char)('0' + (d >= 1 && d <= 7 ? d : 0));
            o->bot[k] = 0;
        }
        for (i = 0; i < cf_sn.n; i++)
            sounding |= cf_sn.note[i] % 12 == pc;
        o->style = down ? KC_DOWN : (out->sounding && out->root_pc == pc) ? KC_SOUNDING :
                   (ui_quantize() != CF_Q_OFF && pc == cs.chord.tonic) ? KC_SCALE : KC_ROOT;
        (void)sounding;
    }
}

/* ----------------------------------------------------------- the lights --- */
static uint8_t cu_led_pos[41];
static void cf_led_init(void)
{
    uint32_t id, p, r;
    for (id = 0; id < 41u; id++) {
        cu_led_pos[id] = 0xFF;
        for (p = 0; p < FM1_NCOL; p++)
            for (r = 1; r < 5u; r++)
                if (FM1_KEYMAP[r][p] == (int8_t)id)
                    cu_led_pos[id] = (uint8_t)((p << 3) | r);
    }
}
static void cf_led(uint8_t *m, uint32_t id, int on)
{
    uint8_t q = cu_led_pos[id % 41u];
    if (q != 0xFF && on)
        m[q >> 3] |= (uint8_t)(1u << (q & 7u));
}

/* the sequencer's lights. The buttons say what works here: EDIT blinks on the tracks (open one), SAVE (back) and SEL
 * (clear, when there is something to clear) are up in a track, REC goes dark (it does nothing here), PLAY is up when
 * there is something to play. The keys: DRUMS as a drum machine's (the lower keys the drum's steps in the bar, a
 * running light on the step that plays; the upper keys the drums, the one picked lit, those that strike in the bar
 * dim, each flashing as it sounds); CHORDS / BASS / LAYER light as on HOME (below). Returns 1 when the key is lit
 * here (the keys' rules below skip it) */
static int sq_key_led(uint32_t k, uint8_t *lit, uint8_t *mid, uint8_t *dim, uint8_t *faint)
{
    const sq_pat_t *p = sq_cur();
    uint32_t id = 14u + k;
    if (cu.scr == SCR_SQ && squ.pat == SQ_NPAT) {   /* the song: the patterns' keys (the frame's lit, the others with
                                                  * steps dim, the empty ones faint); the lower keys dark */
        int j, u = 0;
        if (!cf_key_is_upper((int)k))
            return 1;
        for (j = 0; j < (int)k; j++)
            u += cf_key_is_upper(j);
        if (u < (int)SQ_NPAT)
            cf_led((cu.keys >> k) & 1u || (sq_st.song.n && sq_st.song.pat[squ.slot] == u) ? lit :
                   sq_has((uint32_t)u) ? dim : faint, id, 1);
        return 1;
    }
    if (cu.scr == SCR_SQ && squ.pat < SQ_NPAT && squ.trk == SQ_DRUMS) {   /* the Drums row: the drums on the upper
                                                  * keys (the picked one lit, each flashing as it sounds), the lower
                                                  * keys dark */
        int j, i = 0;
        if (!cf_key_is_upper((int)k))
            return 1;
        for (j = 0; j < (int)k; j++)
            i += cf_key_is_upper(j);
        if (i < (int)SQ_NLANE)
            cf_led((cu.keys >> k) & 1u || i == squ.lane ||
                   ((int32_t)(cf_sn.now_ms - cf_sn.sq_lane_t[i]) < 110 && cf_sn.sq_lane_t[i]) ? lit : faint, id, 1);
        return 1;
    }
    if (cu.scr != SCR_SQED || (cu.keys >> k) & 1u)
        return 0;
    if (squ.trk == SQ_DRUMS) {
        int j, i = 0, st = SQ_ST(p);
        for (j = 0; j < (int)k; j++)
            i += cf_key_is_upper(j) == cf_key_is_upper((int)k);
        if (cf_key_is_upper((int)k)) {
            if (i >= (int)SQ_NLANE)
                return 1;
            if ((int32_t)(cf_sn.now_ms - cf_sn.sq_lane_t[i]) < 110 && cf_sn.sq_lane_t[i])
                cf_led(lit, id, 1);
            else
                cf_led(i == squ.lane ? lit : p->hit[i][squ.bar] ? dim : faint, id, 1);
            return 1;
        }
        if (i >= st)
            return 1;
        {                                        /* the picked drum's hits full, the beats lit less under them (the
                                                  * owner, 2026-10-20: "доли слегка подсвечиваются на клавишах, а
                                                  * поставленные на дорожку барабаны светятся во всю"); the running
                                                  * light full on an empty step and dark on a hit, so it shows there
                                                  * too */
            int hit = (p->hit[squ.lane][squ.bar] >> i) & 1u;
            if (cf_sn.sq_on && cf_sn.sq_pat == squ.pat &&   /* (the song's too) */
                sq_trk_bar(p, SQ_DRUMS, cf_sn.sq_n) == squ.bar && cf_sn.sq_bt &&
                (int)(cf_sn.sq_t * (uint32_t)st / cf_sn.sq_bt) == i)
                cf_led(lit, id, !hit);
            else if (hit)
                cf_led(lit, id, 1);
            else if ((i * cs.beats) % st == 0)  /* (the middle level: dim was hard to see in daylight, "ещё бы чуть
                                                  * поярче", the owner, 2026-10-20; nothing lies between dim and it) */
                cf_led(mid, id, 1);
        }
        return 1;
    }
    /* CHORDS / BASS / LAYER: the keys light as on HOME, as the screen's caps do: what they play and write (held, the
     * buttons latched in Lock, the scale). They showed the step under the frame (blinking) or the chord playing while
     * the caps showed the keys' own: a latched m9 on the screen, the step's sus2 sus4 on the keys (the owner,
     * 2026-10-19, a video; "как на HOME"). The step's chord is its name over the grid and its flower */
    return 0;
}

static void cf_leds(void)
{
    uint8_t lit[FM1_NCOL] = {0}, mid[FM1_NCOL] = {0}, dim[FM1_NCOL] = {0}, faint[FM1_NCOL] = {0};
    static const uint8_t SCR_BTN[SCR_N] = {B_HOME, B_SCL, B_ENV, B_LFO, B_EDIT, B_GLO, B_FX, B_ARP, B_SEQ, B_SAVE,
                                           B_SEQ, B_SEQ, B_SEQ};
    const cf_chord_out_t *out = &cf_sn.out;
    uint32_t k, blink = (cu.now / 250u) & 1u, sq = sq_screen(cu.scr), rm = cu.scr == SCR_DRUM;
    /* buttons: the open screen lit, the others dim; PLAY with the beat. The sequencer: only what works there is up
     * (HOME, SEQ, GLO here; EDIT, SAVE, SEL, PLAY, REC below); the other screens' buttons do nothing there, dark */
    for (k = 0; k < SCR_N; k++)                  /* (the rhythm machine: as the sequencer, cf_dmui.c) */
        if ((!sq && !rm) || SCR_BTN[k] == B_HOME || SCR_BTN[k] == B_SEQ || SCR_BTN[k] == B_GLO)
            cf_led(k == cu.scr ? lit : dim, panel.btn[SCR_BTN[k]], 1);
    if (rm && dm_tweaked(dm_cur()))              /* (SEL: the rhythm's own KIT and SWING back, when it has the user's) */
        cf_led(dim, panel.btn[B_SCL], 1);
    if (rm)                                      /* (EDIT: the rhythm as a new pattern; no empty letter: faint) */
        cf_led(sq_home_free() >= 0 ? mid : faint, panel.btn[B_EDIT], 1);
    if (sq) {                                    /* the sequencer: what works here (sq_key_led's note) */
        const sq_pat_t *p = sq_cur();
        int has = squ.pat == SQ_NPAT ? 1 : !sq_empty(p) && (p->nev || sq_drums(p));
        if (cu.scr == SCR_SQ && squ.pat == SQ_NPAT) {   /* the song: EDIT and SEL work on the frame's pattern */
            has = sq_st.song.n != 0;
            cf_led(has ? mid : faint, panel.btn[B_EDIT], 1);
            cf_led(has ? mid : faint, panel.btn[B_SCL], 1);
        } else if (cu.scr == SCR_SQ) {           /* (SEL held clears the track: up when it has something) */
            cf_led(blink ? mid : dim, panel.btn[B_EDIT], 1);
            if (sq_track_has(p, squ.trk))
                cf_led(dim, panel.btn[B_SCL], 1);
        } else {
            int clear = squ.trk != SQ_DRUMS && !squ.nofr && sq_at(p, squ.trk, squ.bar, squ.step) >= 0;
            /* (DRUMS: SEL nothing) */
            cf_led(mid, panel.btn[B_SAVE], 1);
            if (squ.mv || clear)                 /* (EDIT held + SELECT moves the frame's chord: up on a chord) */
                cf_led(squ.mv ? lit : mid, panel.btn[B_EDIT], 1);
            if (squ.trk != SQ_DRUMS)
                cf_led(clear ? mid : faint, panel.btn[B_SCL], 1);
            if (squ.trk == SQ_CHORDS || squ.trk == SQ_LAYER)   /* (ARP: the track's own, lit while on) */
                cf_led((p->arp >> squ.trk) & 1u ? lit : dim, panel.btn[B_ARP], 1);
        }
        if (cf_sn.sq_on)
            cf_led((int32_t)(cf_sn.now_ms - cf_sn.beat_ms) < 120 ? lit : mid, panel.btn[B_PLAY], 1);
        else
            cf_led(has ? mid : faint, panel.btn[B_PLAY], 1);
        if (cf_sn.sq_rec != 0xFFu)               /* REC: a take lit, its count-in blinking; on a track: ready (dim) */
            cf_led(cf_sn.sq_cin ? (blink ? lit : faint) : lit, panel.btn[B_REC], 1);
        else if (squ.pat < SQ_NPAT)
            cf_led(dim, panel.btn[B_REC], 1);
    } else {
        if (sqk.on)                              /* REC: a take from here lit, its count-in blinking (as in a track) */
            cf_led(cf_sn.sq_cin || !sqk.seen ? (blink ? lit : faint) : lit, panel.btn[B_REC], 1);
        else
            cf_led(dim, panel.btn[B_REC], 1);
        if (cf_sn.running)                       /* PLAY: with the beat while it runs; a pattern to play: mid */
            cf_led((int32_t)(cf_sn.now_ms - cf_sn.beat_ms) < 120 ? lit : mid, panel.btn[B_PLAY], 1);
        else
            cf_led((sqk.song && sq_st.song.n) || (sqk.last < SQ_NPAT && sq_has(sqk.last)) || dmr.last ? mid : dim,
                   panel.btn[B_PLAY], 1);       /* (a rhythm chosen last: PLAY plays it, cf_dmui.c) */
        if (cf_sn.sq_on)                         /* the sequencer plays elsewhere: SEQ up, as ARP is */
            cf_led(mid, panel.btn[B_SEQ], 1);
    }
    if (ui_arp_on() && !sq && !rm)                        /* the arpeggiator plays: ARP lit wherever it opens (not on the
                                                  * sequencer: it does nothing there) */
        cf_led(lit, panel.btn[B_ARP], 1);
    cf_led(cs.chord.octave < 0 ? (cs.chord.octave < -1 ? lit : mid) : faint, panel.btn[B_OCTDN], 1);
    cf_led(cs.chord.octave > 0 ? (cs.chord.octave > 1 ? lit : mid) : faint, panel.btn[B_OCTUP], 1);
    /* keys: held lit; the effective chord buttons lit, the others faint; the chord's root mid; the scale dim */
    for (k = 0; k < CF_NKEYS; k++) {
        int idx, role = cf_key_role_cfg(&cs.chord, (int)k, &idx), id = (int)(14u + k);
        if (sq_key_led(k, lit, mid, dim, faint))
            continue;
        if ((cu.keys >> k) & 1u) {
            cf_led(lit, (uint32_t)id, 1);
            continue;
        }
        if (cu.scr == SCR_EDIT && cf_key_is_upper((int)k)) {
            int u = 0, j;
            for (j = 0; j < (int)k; j++)
                u += cf_key_is_upper(j);
            if (u == cu.edit_sec || (u >= 8 && u <= 10 && edit_key_part(u) == cu.edit_part))
                cf_led(lit, (uint32_t)id, 1);
            else if (u < 11)
                cf_led(blink ? dim : faint, (uint32_t)id, 1);
            continue;
        }
        if (role == CF_ROLE_BUTTON) {
            if (cf_is_off(&cs.chord, idx) ? out->hold : (out->buttons >> idx) & 1u)   /* (HOLD: lit while on, as on the
                                                                                       * screen) */
                cf_led(lit, (uint32_t)id, 1);
            else if (cu.scr == SCR_SEL && idx == cu.sel_btn)
                cf_led(blink ? mid : dim, (uint32_t)id, 1);
            else
                cf_led(faint, (uint32_t)id, 1);
        } else if (role == CF_ROLE_ROOT) {
            int pc = cf_key_root_note(&cfc_shadow, (int)k) % 12;
            if (out->sounding && pc == out->root_pc)
                cf_led(mid, (uint32_t)id, 1);
            else if (cs.lights && ui_quantize() != CF_Q_OFF && pc == cs.chord.tonic)
                cf_led(dim, (uint32_t)id, 1);
        }
    }
    for (k = 0; k < FM1_NCOL; k++) {
        fm1_led_faint[k] = faint[k];
        fm1_led_dim[k] = dim[k];
        fm1_led_dim2[k] = mid[k];
        fm1_led[k] = lit[k];
    }
}

/* the GLIDE of 0.4.x / 0.5-rc1, one setting for every sound: HOME's chord sound takes it, as an edit of it, the
 * first time it is the one playing (not a pattern's own: 0.5, each sound its own, cf_play.c cfp_glide_g); the setting
 * goes to 0 for good. Every frame until then (cheap) */
static void cf_glide_migrate(void)
{
    uint32_t want, g = 0;
    if (!cs.glide_ms || cfk_own[CF_PART_CHORD] != 0u || cf_stage[CF_PART_CHORD].ready)
        return;
    want = (uint32_t)cs.glide_ms * FS / (1000u * CTL);
    while (g < 127u && 1u + g * g / 8u < want)
        g++;
    if (!trk[CF_PART_CHORD].p[P_GLIDE] && g) {
        fm1_irq_off();
        trk[CF_PART_CHORD].p[P_GLIDE] = (int16_t)g;
        fm1_irq_on();
        cf_edited(CF_PART_CHORD);
    }
    cs.glide_ms = 0;
}

/* ------------------------------------------------------------ the plant --- */
static uint32_t cu_last_serial;
static uint8_t cu_last_onset, cu_last_arp, cu_last_src;
/* a sequencer chord's flower quality from its pitch classes over the root (the keys' come from their type) */
static uint8_t cf_fl_quality(uint32_t mask, int single)
{
    if (single)
        return FL_Q_SINGLE;
    if (mask & 1u << 4)
        return (mask & 1u << 8) && !(mask & 1u << 7) ? FL_Q_AUG : FL_Q_MAJOR;
    if (mask & 1u << 3)
        return (mask & 1u << 6) && !(mask & 1u << 7) ? FL_Q_DIM : FL_Q_MINOR;
    return mask & 1u << 5 ? FL_Q_SUS4 : mask & 1u << 2 ? FL_Q_SUS2 : FL_Q_MAJOR;
}
static void cf_feed_plant(uint32_t dt)
{
    const cf_chord_out_t *o = &cf_sn.out;
    uint32_t i, lvl = 0, src, ser;
    /* the Top algorithms grow a plant, the Side ones a coral coloured by the key */
    flora_set_species(&flo, cs.chord.algo >= CF_ALG_SIDE ? FL_SP_CORAL : FL_SP_PLANT);
    flora_set_key(&flo, cs.chord.tonic);
    flo.backdrop = cs.backdrop;
    /* what the flower shows: the keys' chord while they sound, else the sequencer's CHORDS track's while it plays,
     * as if played by hand (0.5, the owner: "то, что играется в секвенсоре я бы хотел, чтобы на главной
     * отображалось на цветочке"), else nothing */
    src = o->sounding && o->n ? 1u : cf_sn.sq_on && cf_sn.sq_dn ? 2u : 0u;
    ser = src == 2u ? cf_sn.sq_dser : o->serial;
    if (src != cu_last_src || ser != cu_last_serial) {
        fl_chord_t c;
        int strike = src == 2u && (ser != cu_last_serial || cu_last_src != 2u);
        cu_last_src = (uint8_t)src;
        cu_last_serial = ser;
        if (src == 1u) {
            static const uint8_t QT[CF_NTYPES] = {FL_Q_SINGLE, FL_Q_MAJOR, FL_Q_MINOR, FL_Q_DIM, FL_Q_AUG,
                                                   FL_Q_SUS2, FL_Q_SUS4, FL_Q_MAJOR};
            c.n = (uint8_t)(o->n > 8 ? 8 : o->n);
            for (i = 0; i < c.n; i++)
                c.note[i] = o->note[i];
            c.root = o->root_pc;
            c.quality = o->single ? FL_Q_SINGLE : QT[o->type < CF_NTYPES ? o->type : 1];
            c.bass = (int8_t)(cf_sn.nb ? cf_sn.bass[cf_sn.nb - 1] : -1);
            flora_set_chord(&flo, &c);
        } else if (src == 2u) {
            c.n = cf_sn.sq_dn;
            for (i = 0; i < c.n; i++)
                c.note[i] = cf_sn.sq_dnote[i];
            c.root = (uint8_t)(cf_sn.sq_droot % 12u);
            c.quality = cf_fl_quality(cf_sn.sq_dmask, cf_sn.sq_dsingle);
            c.bass = (int8_t)(cf_sn.sq_bn ? cf_sn.sq_bass[cf_sn.sq_bn - 1] : -1);
            flora_set_chord(&flo, &c);
            if (strike)                          /* (each chord the sequencer strikes sparkles, as the keys' onset) */
                for (i = 0; i < c.n; i++)
                    flora_note_on(&flo, c.note[i], cs.vel);
        } else {
            c.n = 0;
            flora_set_chord(&flo, &c);
        }
    }
    if (cf_sn.onset != cu_last_onset) {
        cu_last_onset = cf_sn.onset;
        if (!cf_sn.arp_on)                       /* (the arpeggiator: a pulse a note, below) */
            for (i = 0; i < cf_sn.n; i++)
                flora_note_on(&flo, cf_sn.note[i], cs.vel);
    }
    if (cf_sn.arp_steps != cu_last_arp) {        /* each note the arpeggiator plays sparkles out of its branch */
        cu_last_arp = cf_sn.arp_steps;
        if (cf_sn.arp_on)
            flora_note_on(&flo, cf_sn.arp_note, cs.vel);
    }
    for (i = 0; i < NVOICE; i++) {               /* loudness: the chord part's strongest voice */
        int32_t e = trk[CF_PART_CHORD].v[i].active ? trk[CF_PART_CHORD].v[i].env_out : 0;
        if (e < 0)
            e = -e;
        if ((uint32_t)e > lvl)
            lvl = (uint32_t)e;
    }
    if (cf_bio_link && bio_pref.response) {
        /* The captured signal hovered around 64, often changing by only
         * one count. Give these small changes visible range. */
        int target = bio_cc_seen && cu.now - bio_cc_ms < 2200u ?
            clampi(52+((int)bio_cc-64)*5,0,108) : 0;
        int pulse = (int)(cu.now - bio_pulse);
        if (bio_pulse && pulse >= 0 && pulse < 280) target += (280 - pulse) / 6;
        target = clampi(target * bio_pref.response / 2, 0, 127);
        bio.level = (uint8_t)((bio.level * 3 + target + (target > bio.level ? 3 : 0)) / 4);
        lvl += (uint32_t)bio.level * 160;
    } else bio.level = 0;
    flora_set_level(&flo, (uint16_t)(lvl > 32767u ? 65535u : lvl * 2u));
    flora_tick(&flo, dt);
}

/* the sound editor's part (fm6_store.c: a DX7 voice received goes there), -1 when it is not open */
static int cf_editing_part(void) { return cu.scr == SCR_EDIT ? (int)cu.edit_part : -1; }
static void cf_edited(uint32_t part)
{
    if (part < 3u) {
        cu.edited[part] = 1;
        cfk_on[part] = 1;                        /* (kept over a power-off: cf_settings.c) */
        cfk_gen[part] = cf_snd_gen[part];
    }
}

/* ------------------------------------------------------------------ init --- */
static void cf_ui_init(void)
{
    if (!cfs_loaded)                             /* (cf_splash read the settings record: they stay) */
        cs_defaults(&cs);
    cu.scr = SCR_HOME;
    cu.sel_btn = sel_first();
    cf_led_init();
    cf_palette_build();
    cu_spell_update();
    cf_out_init();
    if (!cr_safe) {
        sq_load();                               /* the sequencer's patterns and song */
        cfps_load();                             /* .. their own sounds (0.5) */
        cfk_load();                              /* .. the sounds' tweaks (put on them as they load: cfk_take) */
        sq_from_loop();                          /* (a loop kept by 0.3.1 or before, or restored: a pattern now) */
        dm_load();                               /* (the drum machine's settings: in the loop's object, after it) */
        sq_resume();                             /* (what PLAY on HOME played before the power-off) */
        /* A stale page would replace the resumed selection on the first frame. */
        if (sqk.song && sq_st.song.n)
            squ.pat = SQ_SONGPG;
        else if (sqk.last < SQ_NPAT)
            squ.pat = sqk.last;
    } else {
        sq_defaults();
    }
    if (cfs_loaded) {                            /* the sounds the parts had before the power-off */
        cf_snd_load_index(CF_PART_CHORD, cs.snd[0]);
        cf_snd_load_index(CF_PART_BASS, cs.snd[1]);
    } else {                                     /* a new unit: FM ORGAN for the chords (the owner's pick), a round bass */
        if (!cf_snd_find(CF_PART_CHORD, ENGI_FM6, "ORGAN"))
            cf_snd_load_index(CF_PART_CHORD, 1);
#if FELUCCA_VA
        if (!cf_snd_find(CF_PART_BASS, ENGI_VA, "DEEP SUB"))
#endif
            cf_snd_load_index(CF_PART_BASS, 0);
    }
    cs.snd[0] = (uint16_t)cf_snd_pos(CF_PART_CHORD);
    cs.snd[1] = (uint16_t)cf_snd_pos(CF_PART_BASS);
    if (cs.snd_layer != 0xFFFFu)                 /* the LAYER's sound; a new unit's: a soft lead, else the second sound */
        cf_snd_load_index(CF_PART_LAYER, cs.snd_layer);
#if FELUCCA_VA
    else if (!cf_snd_find(CF_PART_LAYER, ENGI_VA, "SOFT LEAD"))
#else
    else
#endif
        cf_snd_load_index(CF_PART_LAYER, 2);
    cs.snd_layer = (uint16_t)cf_snd_pos(CF_PART_LAYER);
    cf_drums_init();
    sq_home_poll();                              /* (the pattern PLAY plays, if none was kept) */
    sq_snd_force = 1;
    sq_snd_poll();                               /* (.. its own sounds, every sound's tweak on it: 0.5) */
    cf_glide_migrate();
    cu.env_tgt = cs.env_link ? 0u : 1u;
    cu.arp_on = cs.arp_keep;                     /* (the arpeggiator as it was at the power-off: cf_settings.c) */
    if (cs.env_link)
        cf_env_follow();
    cf_click_sound = cs.click;
    cf_send_config();
    cf_send_metro();
    if (!flo.nseg)
        flora_init(&flo, 0xC0A1F10Eu, FLW / 2, FLH + 1);   /* (the stem comes up from the bottom edge) */
    cu.idle_ms = 0x7FFFFFFF;                     /* (the intro runs until the first touch) */
    fb_full = 1;                                 /* (main.c cleared the panel after the splash) */
    cu.last_ms = fm1_ms;
    cu.booted = 1;
}

static void cf_ui_frame(void)                    /* ui_leds: the snapshot, the plant, the lights */
{
    /* A popup/scene excursion hidden between host reads must invalidate that
     * interval too. Notes may change within a scene; hold one chord for cadence. */
    CFR_FRAME_BEGIN(cu.scr == SCR_HOME && !cu.pop && fm1_ms > 4000u ?
        1u | (uint32_t)cs.snd[0] << 1 | (uint32_t)cs.chord.algo << 17 |
        (uint32_t)cs.chord.tonic << 19 | (uint32_t)(cs.chord.octave + 3) << 23 : 0u);
    CFU_MARK(CFU_FRAME);
    uint32_t now = fm1_ms, dt = now - cu.last_ms;
    cu.last_ms = now;
    cu.frame_dt = dt;
    cu.now = now;
    cu.idle_ms += dt;
    cu.frames++;
    cf_snapshot();
    cf_feed_plant(dt);
    cf_leds();
    if (cu.pop && (int32_t)(cu.now - cu.pop_until) > 0)
        cu.pop = POP_NONE;
    CFU_MARK(CFU_IDLE);
}
