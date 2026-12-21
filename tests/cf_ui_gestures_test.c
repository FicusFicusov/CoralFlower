/* SPDX-License-Identifier: GPL-3.0-only */
/* Exercise the sequencer through the browser emulator's button/key/encoder API.
 * Each named scenario runs in a fresh process. Gestures use the same inputs
 * as cf_headless.c; migration seeds legacy flash before boot and edits RAM.
 * See .github/workflows/check.yml for the build and scenario list. */
#include <stdint.h>
static int test_flash_erase(uint32_t off);
static int test_flash_program(uint32_t off, const void *src, uint32_t n);
#define EMU_FLASH_ERASE test_flash_erase
#define EMU_FLASH_PROGRAM test_flash_program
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

static unsigned flash_erases, flash_programs, flash_objects[OBJ_COUNT];
static void flash_count(uint32_t off)
{
    for (unsigned obj = 0; obj < OBJ_COUNT; obj++)
        if ((off & ~4095u) == st_sector(obj, 0) || (off & ~4095u) == st_sector(obj, 1))
            flash_objects[obj]++;
}
static int test_flash_erase(uint32_t off)
{
    off &= ~4095u;
    if (off >= sizeof emu_flash) return -8;
    flash_erases++; flash_count(off);
    emu_stall_blocks += (EMU_ERASE_MS * 44100u / 1000u + HALF_FRAMES - 1u) / HALF_FRAMES;
    st_holes += (uint32_t)audio_loud(); emu_stalls++;
    memset(emu_flash + off, 255, 4096); emu_flash_sync(off, 4096);
    return 0;
}
static int test_flash_program(uint32_t off, const void *src, uint32_t n)
{
    if (off > sizeof emu_flash || n > sizeof emu_flash - off || (off & 255u) + n > 256u) return -8;
    flash_programs++; flash_count(off);
    for (unsigned i = 0; i < n; i++) emu_flash[off + i] &= ((const uint8_t *)src)[i];
    emu_flash_sync(off, n);
    return 0;
}

/* Seed the actual pre-boot image, including a nonzero 256-byte sound-log entry.
 * Direct fixture construction must not use today's 512-byte writer. */
static sq_store_t migration_old;
static struct {
    uint32_t magic;
    uint8_t npat, ntrk, rsv[2];
    cf_sref_t r[SQ_OLD_NPAT][3];
    uint32_t check;
} migration_sounds;
static void migration_entry(unsigned obj, unsigned entry, const void *data, unsigned n)
{
    st_hdr_t h;
    unsigned base = st_sector(obj, 0), head = entry ? 256u + entry * 256u : 0u;
    unsigned body = entry ? head + sizeof h : 256u;
    memset(&h, 255, sizeof h);
    h.magic = ST_MAGIC; h.type = obj; h.slot = 0; h.seq = entry + 1; h.len = n;
    h.rsv[0] = entry ? entry : 0xffffffffu;
    h.crc = st_crc32(data, n); h.hcrc = st_crc32(&h, sizeof h - 4);
    memcpy(web_stage + base + head, &h, sizeof h);
    memcpy(web_stage + base + body, data, n);
}
static void seed_migration(unsigned mute)
{
    memset(web_stage, 255, sizeof web_stage); web_flash_stage_len(sizeof web_stage);
    migration_old.magic = SQ_MAGIC;
    migration_old.size = __builtin_offsetof(sq_store_t, pat) + SQ_OLD_NPAT * sizeof(sq_pat_t);
    migration_old.song.mute = mute;
    migration_old.song.n = 2; migration_old.song.pat[0] = 2; migration_old.song.pat[1] = 7;
    for (unsigned p = 0; p < SQ_OLD_NPAT; p++) {
        sq_fresh(&migration_old.pat[p], 4);
        migration_old.pat[p].hit[p][0] = 1u << p;
    }
    migration_old.check = cfs_fnv(&migration_old.song, migration_old.size - __builtin_offsetof(sq_store_t, song));
    for (unsigned k = 0; k * SQ_CHUNK < migration_old.size; k++) {
        unsigned n = migration_old.size - k * SQ_CHUNK;
        if (n > SQ_CHUNK) n = SQ_CHUNK;
        migration_entry(sq_chunk_obj(k), 0, (uint8_t *)&migration_old + k * SQ_CHUNK, n);
    }
    uint8_t stale[SQ_CHUNK]; memset(stale, 0xa5, sizeof stale);
    migration_entry(sq_chunk_obj(6), 0, stale, sq_chunk_len(6));
    migration_sounds.magic = CFPS_MAGIC; migration_sounds.npat = SQ_OLD_NPAT; migration_sounds.ntrk = 3;
    migration_sounds.check = cfs_fnv(&migration_sounds, sizeof migration_sounds - 4);
    migration_entry(OBJ_CFPSND, 0, &migration_sounds, sizeof migration_sounds);
    migration_sounds.r[7][1].own = 1; migration_sounds.r[7][1].kind = PK_INIT;
    migration_sounds.check = cfs_fnv(&migration_sounds, sizeof migration_sounds - 4);
    migration_entry(OBJ_CFPSND, 1, &migration_sounds, sizeof migration_sounds);
    cs_defaults(&cs);
    cs.snd[0] = cs.snd[1] = cs.snd_layer = 0;
    cs.boot_sound = cs.glide_ms = cs.env_link = 0;
    cs.resume = CF_RESUME_ON;
    cs.mark = 0;                                  /* exercise settings normalization too */
    cf_settings_record();
    migration_entry(CF_SET_OBJ, 0, &cf_rec, sizeof cf_rec);
}
static void check_migration_patterns(void)
{
    for (unsigned p = 0; p < SQ_OLD_NPAT; p++) {
        sq_pat_t expected = migration_old.pat[p];
        if (!(migration_old.song.mute & SQ_MUTE_OWN))
            expected.mute = migration_old.song.mute & ((1u << SQ_NTRK) - 1u);
        CHECK(!memcmp(&sq_st.pat[p], &expected, sizeof expected), "A..H bytes preserved with legacy song mutes applied");
    }
}
static void check_migration_ram(void)
{
    static sq_pat_t empty[2];
    check_migration_patterns();
    CHECK(!memcmp(&sq_st.pat[8], empty, sizeof empty), "migration clears I/J despite stale seventh object");
    CHECK(sq_st.size == sizeof sq_st && sq_st.check == cfs_fnv(&sq_st.song, sizeof sq_st - __builtin_offsetof(sq_store_t, song)),
          "RAM migration has new size and consistent checksum");
    CHECK(!sq_dirty, "migration alone does not schedule a sequence save");
    for (unsigned k = 0; k < SQ_NCHUNK; k++) {
        unsigned n = sq_chunk_len(k), off = k * SQ_CHUNK;
        int same = off + n <= migration_old.size && !memcmp((uint8_t *)&sq_st + off, (uint8_t *)&migration_old + off, n);
        if (!migration_old.song.mute || migration_old.song.mute == SQ_MUTE_OWN)
            CHECK(same == (k >= 1 && k <= 4), "byte comparison identifies unchanged chunks 1..4");
        CHECK((sq_saved[k] == cfs_fnv((uint8_t *)&sq_st + off, n)) == same, "saved hashes match actual unchanged bytes only");
    }
    CHECK(!memcmp(cfps.r, migration_sounds.r, sizeof migration_sounds.r), "newest old sound-log entry loads intact");
    cf_sref_t no_sounds[2][3] = {0};
    CHECK(!memcmp(&cfps.r[8], no_sounds, sizeof no_sounds) && cfps_valid(&cfps), "I/J sounds empty and RAM checksum valid");
}
static void check_migration(void)
{
    web_step(60000);
    check_migration_ram();
    if (flash_erases || flash_programs)
        for (unsigned obj = 0; obj < OBJ_COUNT; obj++)
            if (flash_objects[obj]) fprintf(stderr, "boot wrote object %u: %u operations\n", obj, flash_objects[obj]);
    CHECK(!flash_erases && !flash_programs, "old-store boot and 60 seconds idle perform zero erases/programs");
    CHECK(!memcmp(emu_flash, web_stage, sizeof emu_flash), "power loss before first edit leaves entire old flash unchanged");
    /* Discard migrated RAM and storage caches as on power loss; run the same
     * boot loaders again against the untouched old image, without a flush. */
    memset(&sq_st, 0xa5, sizeof sq_st); memset(&cfps, 0xa5, sizeof cfps);
    memset(sq_saved, 0, sizeof sq_saved); memset(st_blank, 0, sizeof st_blank);
    sq_dirty = 0; st_cfps_legacy = 0;
    CHECK(cf_settings_load(), "settings remain readable after power loss");
    sq_load(); cfps_load();
    check_migration_ram();
    web_step(3000);
    CHECK(!flash_erases && !flash_programs, "second boot migrates again without writing");
    unsigned pending = 0;
    for (unsigned k = 0; k < SQ_NCHUNK; k++)
        if (sq_saved[k] != cfs_fnv((uint8_t *)&sq_st + k * SQ_CHUNK, sq_chunk_len(k))) pending |= 1u << k;
    sq_st.pat[2].hit[0][0] ^= 1u; sq_touch();
    unsigned edited = ((uint8_t *)&sq_st.pat[2].hit[0][0] - (uint8_t *)&sq_st) / SQ_CHUNK;
    CHECK(edited >= 1 && edited <= 4, "fixture edit falls outside chunks 0, 5, 6");
    unsigned written = pending | 1u | (1u << edited);
    web_step(4000);
    CHECK(!sq_dirty && flash_programs, "first real edit completes normal autosave");
    for (unsigned k = 0; k < SQ_NCHUNK; k++)
        CHECK(!!flash_objects[sq_chunk_obj(k)] == !!(written & (1u << k)),
              "autosave writes only edited chunk plus chunks changed by migration");
    static sq_store_t disk;
    for (unsigned k = 0; k < SQ_NCHUNK; k++)
        CHECK(st_load(sq_chunk_obj(k), (uint8_t *)&disk + k * SQ_CHUNK, sq_chunk_len(k)) == (int)sq_chunk_len(k),
              "saved chunks have new format lengths");
    CHECK(!memcmp(&disk, &sq_st, sizeof disk), "stored new-format bytes and checksum equal edited RAM");
    migration_old.pat[2].hit[0][0] ^= 1u;
    memset(&sq_st, 0xa5, sizeof sq_st); sq_load();
    check_migration_patterns();
    CHECK(sq_st.size == sizeof sq_st && sq_st.check == disk.check, "new-format reload accepts stored checksum");
    CHECK(sq_empty(&sq_st.pat[8]) && sq_empty(&sq_st.pat[9]), "new-format reload keeps I/J empty");
    CHECK(!flash_objects[OBJ_CFPSND], "sequence edit does not rewrite unchanged pattern sounds");
    cfps.r[0][0] = migration_sounds.r[7][1];
    web_step(4000);
    cfps_rec_t sounds;
    CHECK(st_load(OBJ_CFPSND, &sounds, sizeof sounds) == sizeof sounds && cfps_valid(&sounds) && !st_cfps_legacy,
          "first sound edit converts the old 256-byte log to 512-byte entries");
    CHECK(sounds.r[0][0].own && sounds.r[7][1].own && !sounds.r[8][0].own && !sounds.r[9][2].own,
          "sound migration keeps old references, the edit and empty I/J");
    if (!test_failed) printf("MIGRATION boot_erases=0 boot_programs=0 saved_mask=0x%02x power_cut=readable\n", written);
}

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

/* I/J use the same physical controls, undo and idle autosave as A..H. */
static void check_ten_patterns(void)
{
    sq_pat_t saved[2];
    tap_button(EMU_B_SEQ);
    tap_button(EMU_B_SEQ);
    turn_knob(EMU_E_SELECT, 8);
    CHECK(cu.scr == SCR_SQ && squ.pat == 8, "SELECT reaches I");
    for (unsigned p = 8; p < 10; p++) {
        CHECK(squ.pat == p && sq_empty(&sq_st.pat[p]), "new pattern starts empty");
        tap_button(EMU_B_EDIT);
        tap_key(7 + (p - 8) * 2);
        turn_knob(EMU_E_K3, -3);
        web_step(800);
        CHECK(sq_st.pat[p].nev == 1, "a chord is recorded in I/J");
        tap_button(EMU_B_SAVE);
        if (p == 8) turn_knob(EMU_E_SELECT, 1);
    }
    CHECK(squ.pat == 9, "SELECT reaches J after I");
    /* A separate mute action, then undo and redo without changing its notes. */
    web_step(800);
    turn_knob(EMU_E_K4, 1);
    web_step(800);
    CHECK(sq_st.pat[9].mute & 1u, "J can be muted");
    undo_or_redo();
    CHECK(!(sq_st.pat[9].mute & 1u) && sq_st.pat[9].nev == 1, "J undo preserves notes");
    undo_or_redo();
    CHECK(sq_st.pat[9].mute & 1u, "J redo restores mute");
    undo_or_redo();
    web_step(8000);
    CHECK(!sq_dirty, "idle Autosave completed without a backup LIST");
    saved[0] = sq_st.pat[8]; saved[1] = sq_st.pat[9];
    sq_defaults(); sq_load();
    CHECK(!memcmp(saved, &sq_st.pat[8], sizeof saved), "I and J survive a save and reload");
    for (unsigned p = 8; p < 10; p++) {
        cs.resume = CF_RESUME_ON | p;
        sqk.last = 0xff; sq_resume();
        CHECK(sqk.last == p, "power-on resume keeps I/J without truncation");
    }
    turn_knob(EMU_E_SELECT, 1);
    CHECK(squ.pat == SQ_SONGPG, "SELECT reaches SONG after J");
    unsigned upper = 0;
    for (unsigned key = 0; key < CF_NKEYS; key++) {
        if (!cf_key_is_upper((int)key)) continue;
        if (upper == 8 || upper == 9) tap_key(key);
        upper++;
    }
    CHECK(sq_st.song.n == 2 && sq_st.song.pat[0] == 8 && sq_st.song.pat[1] == 9,
          "ninth and tenth upper keys append I and J in order");
    upper = 0;
    for (unsigned key = 0; key < CF_NKEYS; key++) {
        if (!cf_key_is_upper((int)key)) continue;
        cf_keycap_t cap = {0};
        CHECK(sq_keycap((int)key, &cap), "song owns its upper keys");
        if (upper == 8) CHECK(cap.top[0] == 'I' && cap.style == KC_BTN, "I key has a filled pattern");
        if (upper == 9) CHECK(cap.top[0] == 'J' && cap.style == KC_ON, "J in the frame is lit");
        if (upper == 0) CHECK(cap.style == KC_OFF, "empty A key stays dark");
        upper++;
    }
    turn_knob(EMU_E_ALGO, -1);
    tap_button(EMU_B_PLAY);
    CHECK(sqp.song && sqp.pat == 8, "song starts playing I");
    for (unsigned i = 0; i < 200 && sqp.pat == 8; i++) web_step(50);
    CHECK(sqp.song && sqp.pat == 9, "song advances to J");
    tap_button(EMU_B_PLAY);
    web_step(8000);
    sq_defaults(); sq_load();
    CHECK(sq_st.song.n == 2 && sq_st.song.pat[0] == 8 && sq_st.song.pat[1] == 9,
          "song containing I/J survives Autosave and reload");

    /* On HOME the transport can resume a different selection from the last
     * editor page. Opening SEQ must follow it, including a song in progress. */
    tap_button(EMU_B_HOME);
    for (unsigned song = 0; song < 2; song++) {
        squ.pat = 8;
        sqk.song = 0;
        cs.resume = CF_RESUME_ON | (song ? CF_RESUME_SONG : 9u);
        sq_resume();
        tap_button(EMU_B_PLAY);
        CHECK(cf_sn.sq_on && !!cf_sn.sq_song == !!song && cf_sn.sq_pat == (song ? 8 : 9),
              "HOME plays the resumed selection");
        tap_button(EMU_B_SEQ);
        tap_button(EMU_B_SEQ);
        CHECK(cu.scr == SCR_SQ && squ.pat == (song ? SQ_SONGPG : 9),
              "SEQ opens on the playing pattern or SONG");
        CHECK(song ? sqk.song : sqk.last == 9, "opening the editor preserves the next PLAY");
        tap_button(EMU_B_PLAY);
        tap_button(EMU_B_HOME);
    }
}

/* Buttons, encoder and note keys keep editing while the previous snapshot is
 * being saved. NOR timing/audio continuity are covered by cf_settings_async_test. */
static void check_background_gesture(void)
{
    tap_button(EMU_B_SEQ); tap_button(EMU_B_SEQ); tap_button(EMU_B_EDIT);
    tap_key(7);
    CHECK(sq_st.pat[0].nev == 1, "first real note gesture creates the baseline pattern");
    st_async_drain(); sq_save_write();
    CHECK(!sq_dirty, "explicit baseline flush completed");
    web_step(1000);                              /* consume emulator stalls from the explicit baseline flush */
    for (unsigned k = 0; k < SQ_NCHUNK; k++) st_check_blank(sq_chunk_obj(k));
    turn_knob(EMU_E_SELECT, 1); tap_key(9);
    CHECK(sq_st.pat[0].nev == 2, "second note gesture makes an autosave pending");
    st_async_drain();
    sq_changed_ms = cu.now - CF_SET_QUIET_MS;       /* expire only the autosave debounce */
    unsigned commands = flash_erases + flash_programs;
    sq_save_poll();
    CHECK(st_async_busy() && st_async.source == sq_save_view.chunk,
          "pattern owns an immutable queued background job");
    CHECK(commands == flash_erases + flash_programs, "queueing itself performs no flash program or erase");
    uint32_t snapshot = cfs_fnv(st_async.source, st_async.len);
    web_enc(EMU_E_SELECT, 1); web_step(15);
    web_keys(1u << 11); web_step(35);
    CHECK(st_async_busy(), "third gesture is handled before the background job completes");
    CHECK(sq_st.pat[0].nev == 3 && squ.step == 2,
          "encoder and note key edit the live pattern while its old snapshot saves");
    CHECK(snapshot == cfs_fnv(st_async.source, st_async.len), "live gesture never alters the queued snapshot");
    CHECK(sq_dirty, "edit during save remains dirty");
    web_keys(0); web_step(20);
    sq_pat_t expected = sq_st.pat[0];
    web_step(8000);
    CHECK(!sq_dirty, "later autosave persists the gesture without a backup flush");
    sq_load();
    CHECK(!memcmp(&expected, &sq_st.pat[0], sizeof expected), "all three gestures survive a reload");
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "one gesture scenario is required (see check.yml)\n");
        return 2;
    }
    int migration = str_eq(argv[1], "migration") || str_eq(argv[1], "migration-mutes") || str_eq(argv[1], "migration-muted");
    if (migration) seed_migration(str_eq(argv[1], "migration-mutes") ? 0u : str_eq(argv[1], "migration-muted") ? 3u : SQ_MUTE_OWN);
    web_boot();
    web_step(1900);
    if (migration) check_migration();
    else if (str_eq(argv[1], "ten-patterns")) check_ten_patterns();
    else if (str_eq(argv[1], "background-save")) check_background_gesture();
    else if (str_eq(argv[1], "copy-other")) check_rhythm_copy(0, -1);
    else if (str_eq(argv[1], "copy-same")) check_rhythm_copy(1, -1);
    else if (str_eq(argv[1], "copy-empty")) check_rhythm_copy(2, -1);
    else if (str_eq(argv[1], "copy-cancel-play")) check_rhythm_copy(0, EMU_B_PLAY);
    else if (str_eq(argv[1], "copy-cancel-rec")) check_rhythm_copy(0, EMU_B_REC);
    else if (str_eq(argv[1], "sel-bars")) check_clear_cue(CHANGE_BARS);
    else if (str_eq(argv[1], "sel-position")) check_clear_cue(CHANGE_POSITION);
    else if (str_eq(argv[1], "sel-drum")) check_clear_cue(CHANGE_DRUM);
    else {
        fprintf(stderr, "unknown gesture scenario: %s\n", argv[1]);
        return 2;
    }
    printf("%s: %u checks, %u failed\n", argv[1], test_checks, test_failed);
    return test_failed ? 1 : 0;
}
