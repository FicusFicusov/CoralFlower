/* SPDX-License-Identifier: GPL-3.0-only */
/* Exercise the sequencer through the browser emulator's button/key/encoder API.
 * Each named scenario runs in a fresh process. The firmware state is read only
 * for assertions; setup and actions use the same inputs as cf_headless.c.
 * See .github/workflows/check.yml for the build and scenario list. */
#include "../tools/emu/web/emu_web.c"

static unsigned test_checks, test_failed;
static uint32_t test_buttons;
#define CHECK(condition, message) do { \
    test_checks++; \
    if (!(condition)) { \
        test_failed++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, message); \
    } \
} while (0)

static void hold_button(unsigned button, int down)
{
    if (down)
        test_buttons |= 1u << button;
    else
        test_buttons &= ~(1u << button);
    web_buttons(test_buttons);
    web_step(20);
}

static void tap_button(unsigned button)
{
    hold_button(button, 1);
    web_step(40);
    hold_button(button, 0);
    web_step(40);
}

static void turn_knob(unsigned knob, int steps)
{
    web_enc((int)knob, steps);
    web_step(40);
}

static void tap_key(unsigned key)
{
    web_keys(1u << key);
    web_step(20);
    web_keys(0);
    web_step(20);
}

static void undo_or_redo(void)
{
    hold_button(EMU_B_REC, 1);
    web_step(1300);
    hold_button(EMU_B_REC, 0);
    web_step(200);
}

static void open_rhythm_page(void)
{
    tap_button(EMU_B_HOME);
    tap_button(EMU_B_SEQ);
    turn_knob(EMU_E_SELECT, 1);
    tap_button(EMU_B_SEQ);
    CHECK(cu.scr == SCR_DRUM, "rhythm page opened");
}

static void check_rhythm_copy(unsigned target, int cancel_button)
{
    sq_pat_t before[SQ_NPAT], copied;
    tap_button(EMU_B_SEQ);
    tap_button(EMU_B_SEQ);
    tap_button(EMU_B_EDIT);
    tap_key(7);                                  /* C4 */
    web_step(800);
    CHECK(sq_st.pat[0].nev == 1, "A contains the chord played in its editor");
    tap_button(EMU_B_SAVE);
    hold_button(EMU_B_OCTUP, 1);
    turn_knob(EMU_E_SELECT, 1);
    hold_button(EMU_B_OCTUP, 0);
    web_step(800);
    CHECK(squ.pat == 1 && sq_st.pat[1].nev == 1, "A copied to B, B selected");
    memcpy(before, sq_st.pat, sizeof before);

    open_rhythm_page();
    hold_button(EMU_B_OCTUP, 1);
    turn_knob(EMU_E_SELECT, (int)target + 1);
    CHECK(dmc.on && dmc.tgt == target, "rhythm copy chose the requested target");
    if (cancel_button >= 0)
        tap_button((unsigned)cancel_button);
    hold_button(EMU_B_OCTUP, 0);
    web_step(800);
    if (cancel_button >= 0) {
        CHECK(!memcmp(before, sq_st.pat, sizeof before), "cancelled copy preserves every pattern");
        undo_or_redo();
        CHECK(!sq_has(1) && !memcmp(&before[0], &sq_st.pat[0], sizeof before[0]),
              "cancelled copy preserves the preceding A-to-B undo action");
        return;
    }

    CHECK(sq_drums(&sq_st.pat[target]), "rhythm copied into the target");
    CHECK(sq_st.pat[target].nev == before[target].nev &&
          !memcmp(sq_st.pat[target].ev, before[target].ev, before[target].nev * sizeof before[target].ev[0]),
          "rhythm copy preserves the target's notes");
    for (unsigned i = 0; i < SQ_NPAT; i++)
        if (i != target)
            CHECK(!memcmp(&before[i], &sq_st.pat[i], sizeof before[i]), "copy preserves other patterns");
    copied = sq_st.pat[target];
    undo_or_redo();
    CHECK(!memcmp(before, sq_st.pat, sizeof before), "undo restores every pattern to before the rhythm copy");
    undo_or_redo();
    CHECK(!memcmp(&copied, &sq_st.pat[target], sizeof copied), "redo restores the copied rhythm exactly");
    for (unsigned i = 0; i < SQ_NPAT; i++)
        if (i != target)
            CHECK(!memcmp(&before[i], &sq_st.pat[i], sizeof before[i]), "undo/redo preserves other patterns");
}

enum { CHANGE_BARS, CHANGE_POSITION, CHANGE_DRUM };
static void check_clear_cue(unsigned change)
{
    sq_pat_t before, cleared;
    open_rhythm_page();
    tap_button(EMU_B_EDIT);
    CHECK(cu.scr == SCR_SQED && squ.trk == SQ_DRUMS && squ.lane == 0, "Kick editor opened");
    turn_knob(EMU_E_K3, 1);                        /* two active bars */
    hold_button(EMU_B_OCTUP, 1);
    turn_knob(EMU_E_SELECT, 1);                    /* copy the rhythm's bar into bar 2 */
    hold_button(EMU_B_OCTUP, 0);
    turn_knob(EMU_E_SELECT, -1);
    turn_knob(EMU_E_K3, -1);                       /* bar 2 stays stored outside the one-bar window */
    web_step(800);
    before = sq_st.pat[0];
    CHECK(before.hit[0][0] && before.hit[0][1] && before.hit[1][0] && before.hit[1][1],
          "both bars contain Kick and Snare hits before clearing");
    hold_button(EMU_B_SEL, 1);
    web_step(650);
    CHECK(cu.pop == POP_MSG && str_eq(cu.msg, "let go: clear Kick, bar 1\nturn [SELECT]: erase"),
          "initial cue names Kick in bar 1");

    unsigned lane = 0, first = 0, end = 1;
    const char *expected;
    if (change == CHANGE_BARS) {
        turn_knob(EMU_E_K3, 1);
        end = 2;
        expected = "let go: clear Kick, bars 1-2\nturn [SELECT]: erase";
    } else if (change == CHANGE_POSITION) {
        turn_knob(EMU_E_K4, 1);
        first = 1;
        end = 2;
        expected = "let go: clear Kick, bar 2\nturn [SELECT]: erase";
    } else {
        tap_key(3);                               /* G#3, the Snare key */
        lane = 1;
        expected = "let go: clear Snare, bar 1\nturn [SELECT]: erase";
    }
    web_step(150);
    CHECK(squ.lane == lane && sq_ts(sq_cur(), SQ_DRUMS) == first &&
          sq_tbars(sq_cur(), SQ_DRUMS) == end - first, "input changed the actual clear scope");
    CHECK(cu.pop == POP_MSG && str_eq(cu.msg, expected), "held SEL cue follows the new clear scope");
    CHECK(!memcmp(before.hit, sq_st.pat[0].hit, sizeof before.hit), "holding SEL has not cleared any hits");
    hold_button(EMU_B_SEL, 0);
    web_step(200);
    for (unsigned l = 0; l < SQ_NLANE; l++)
        for (unsigned b = 0; b < SQ_BARS; b++) {
            uint32_t want = l == lane && b >= first && b < end ? 0 : before.hit[l][b];
            CHECK(sq_st.pat[0].hit[l][b] == want, "release clears exactly the announced drum and bars");
        }
    cleared = sq_st.pat[0];
    undo_or_redo();
    CHECK(!memcmp(before.hit, sq_st.pat[0].hit, sizeof before.hit), "undo restores all drum hits");
    undo_or_redo();
    CHECK(!memcmp(&cleared, &sq_st.pat[0], sizeof cleared), "redo restores the clear and its range");
}

static int trs_input;

static void realtime(unsigned status)
{
    if (trs_input)
        um_byte(status);
    else if (!web_midi_in(0x0Fu | status << 8))
        CHECK(0, "USB MIDI input queue full");
}

static void clocks(unsigned count, unsigned ms)
{
    while (count--) {
        realtime(0xF8);
        web_step(ms);
    }
}

static void check_midi_transport(void)
{
    tap_button(EMU_B_GLO);
    turn_knob(EMU_E_SELECT, 1);
    turn_knob(EMU_E_K1, -1);                     /* MIDI OUT Off, CLOCK In, notes only on channel 2 */
    turn_knob(EMU_E_K2, 1);
    turn_knob(EMU_E_K4, 2);
    tap_button(EMU_B_HOME);
    realtime(0xFB);                              /* no cursor and no recorded pattern yet */
    clocks(2, 15);
    CHECK(!sqp.on && cfm.running, "empty HOME follows the beat alone");
    realtime(0xFC);
    web_step(20);
    tap_button(EMU_B_SEQ);
    tap_button(EMU_B_SEQ);
    turn_knob(EMU_E_SELECT, 1);
    tap_button(EMU_B_EDIT);
    tap_key(7);
    turn_knob(EMU_E_SELECT, (int)(SQ_ST(sq_cur()) / 2) - squ.step);
    tap_key(9);
    tap_button(EMU_B_SAVE);
    tap_button(EMU_B_HOME);
    web_step(150);
    CHECK(sq_st.pat[1].nev == 2 && sqk.last == 1 && !sqp.on, "recorded pattern B selected from HOME");

    unsigned serial = sqp.dser;
    realtime(0xF8);                              /* precedes Start in the same block */
    realtime(0xFA);
    web_step(250);
    CHECK(!sqp.on && sqp.dser == serial, "Start waits for its first clock");
    clocks(1, 20);
    CHECK(sqp.on && sqp.pat == 1 && !sqp.t && sqp.dser == serial + 1, "first pulse plays B at zero once");
    clocks(24, 20);
    CHECK(sqp.t == SQ_PPQN && cfm.beats_done == 2 && !cfm.acc, "25th clock lands on beat two");
    web_step(600);
    CHECK(!cfx_in.active && sqp.t == SQ_PPQN && !cfm.acc, "clock loss freezes both positions");
    realtime(0xF8);
    realtime(0xFC);
    realtime(0xF8);
    web_step(30);
    unsigned next = sqp.nu, phase = cfm.acc;
    CHECK(!sqp.on && !cfm.running && sqp.t == SQ_PPQN + 4, "only the clock before Stop advances");
    CHECK(!sqp.n && !sqp.nb && !sqp.ln && !sqp.aon && !sqp.doff, "Stop releases sequencer notes");
    clocks(12, 10);
    realtime(0xFC);
    realtime(0xFB);
    web_step(350);
    CHECK(!sqp.on && sqp.t == SQ_PPQN + 4 && sqp.nu == next && cfm.acc == phase, "Continue waits at saved position");
    clocks(1, 17);
    CHECK(sqp.on && sqp.pat == 1 && sqp.t == SQ_PPQN + 8 && cfm.acc == phase * 2 &&
          sqp.dser == serial + 1, "Continue advances the next clock without retriggering the downbeat");
    realtime(0xFB);                              /* already playing */
    clocks(1, 23);
    CHECK(sqp.t == SQ_PPQN + 12, "repeated Continue preserves phase");

    clocks(21, 20);
    CHECK(sqp.t == 2 * SQ_PPQN && sqp.dser == serial + 2, "mid-bar chord sounds exactly on beat three after Continue");

    realtime(0xFA);
    realtime(0xF8);
    realtime(0xF8);
    realtime(0xFC);
    web_step(30);
    CHECK(!sqp.on && sqp.t == 4 && sqp.dser == serial + 3, "batched restart sounds zero once, then stops at 4");
    realtime(0xFB);
    clocks(95, 10);
    CHECK(sqp.nbar == 1 && !sqp.t && sqp.dser == serial + 4, "resume reaches the silent second bar on time");
    clocks(3 * 96, 10);
    CHECK(sqp.nbar == 4 && !sqp.bar && !sqp.t && sqp.dser == serial + 5, "four-bar pattern wraps back to its first note");
    realtime(0xFC);
    web_step(25);
    CHECK(web_midi_out_take() == 0, "MIDI OUT Off suppresses all output");

    /* While paused, select empty C in the editor. Continue belongs to B; a new Start takes C. */
    tap_button(EMU_B_SEQ);
    tap_button(EMU_B_SEQ);
    turn_knob(EMU_E_SELECT, 1);
    realtime(0xFB);
    clocks(1, 20);
    CHECK(sqp.on && sqp.pat == 1 && sqp.nbar == 4 && sqp.t == 4, "Continue keeps B after selection changes");
    realtime(0xFA);
    clocks(1, 20);
    CHECK(sqp.on && sqp.pat == 2 && !sqp.nbar && !sqp.t, "Start takes the newly selected pattern C");
    realtime(0xFC);
    web_step(20);
    turn_knob(EMU_E_SELECT, SQ_NPAT);             /* append B twice; the UI frame is now on the second slot */
    tap_key(3);
    tap_key(3);
    CHECK(sq_st.song.n == 2 && squ.slot == 1, "two song slots prepared");
    realtime(0xFA);
    clocks(1, 20);
    CHECK(sqp.song && !sqp.slot && sqp.pat == 1 && !sqp.t, "song Start begins with its first slot");
    realtime(0xFC);
    web_step(20);
    turn_knob(EMU_E_SELECT, 1 - SQ_NPAT);
    tap_button(EMU_B_HOME);

    tap_button(EMU_B_GLO);
    turn_knob(EMU_E_K1, 1);                      /* MIDI OUT On, Clock still In */
    realtime(0xFA);
    clocks(1, 20);
    CHECK(sqp.n && sqp.pat == 1, "Stop test begins with a sounding chord");
    realtime(0xFC);
    web_step(20);
    unsigned notes = 0, offs = 0, outgoing_rt = 0;
    for (uint32_t packet; (packet = web_midi_out_take()) != 0;) {
        unsigned status = (packet >> 8) & 0xFFu;
        notes += (status >> 4) == 9;
        offs += (status >> 4) == 8;
        outgoing_rt += status >= 0xF8;
    }
    CHECK(notes && offs && !outgoing_rt, "sequenced notes can go out without echoing real-time input");

    realtime(0xFA);
    realtime(0xFC);
    clocks(1, 30);
    CHECK(!sqp.on && !cfm.running, "Stop before the downbeat cancels the pending Start");
    CHECK(!um.drops, "TRS MIDI input did not overflow");

    turn_knob(EMU_E_K2, -1);                     /* CLOCK Off: internal transport */
    tap_button(EMU_B_HOME);
    realtime(0xFA);
    clocks(1, 30);
    CHECK(!sqp.on, "MIDI Start ignored in internal-clock mode");
    tap_button(EMU_B_PLAY);
    unsigned tick = sqp.t;
    realtime(0xFC);
    web_step(80);
    CHECK(sqp.on && sqp.t > tick, "panel PLAY runs internally and ignores external Stop");
    tap_button(EMU_B_PLAY);
    CHECK(!sqp.on, "panel STOP works on internal clock");

    tap_button(EMU_B_GLO);
    turn_knob(EMU_E_K2, 1);
    turn_knob(EMU_E_K2, 1);                      /* CLOCK Out */
    while (web_midi_out_take()) {}
    tap_button(EMU_B_HOME);
    tap_button(EMU_B_PLAY);
    web_step(150);
    tap_button(EMU_B_PLAY);
    unsigned start = 0, stop = 0, pulse = 0;
    for (uint32_t packet; (packet = web_midi_out_take()) != 0;) {
        unsigned status = (packet >> 8) & 0xFFu;
        start += status == 0xFA;
        stop += status == 0xFC;
        pulse += status == 0xF8;
    }
    CHECK(start == 1 && stop == 1 && pulse > 1, "panel transport still sends clock in master mode");
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "one gesture scenario is required (see check.yml)\n");
        return 2;
    }
    web_boot();
    web_step(1900);
    if (str_eq(argv[1], "copy-other")) check_rhythm_copy(0, -1);
    else if (str_eq(argv[1], "copy-same")) check_rhythm_copy(1, -1);
    else if (str_eq(argv[1], "copy-empty")) check_rhythm_copy(2, -1);
    else if (str_eq(argv[1], "copy-cancel-play")) check_rhythm_copy(0, EMU_B_PLAY);
    else if (str_eq(argv[1], "copy-cancel-rec")) check_rhythm_copy(0, EMU_B_REC);
    else if (str_eq(argv[1], "sel-bars")) check_clear_cue(CHANGE_BARS);
    else if (str_eq(argv[1], "sel-position")) check_clear_cue(CHANGE_POSITION);
    else if (str_eq(argv[1], "midi-transport")) check_midi_transport();
    else if (str_eq(argv[1], "trs-transport")) { trs_input = 1; check_midi_transport(); }
    else if (str_eq(argv[1], "sel-drum")) check_clear_cue(CHANGE_DRUM);
    else {
        fprintf(stderr, "unknown gesture scenario: %s\n", argv[1]);
        return 2;
    }
    printf("%s: %u checks, %u failed\n", argv[1], test_checks, test_failed);
    return test_failed ? 1 : 0;
}
