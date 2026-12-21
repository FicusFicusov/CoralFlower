/* SPDX-License-Identifier: GPL-3.0-only */
/* Included by cf_settings_async_test.c: real recorder, loader and background
 * writer against the NOR model. These cuts are not physical device timings. */
static void seq_reboot(unsigned chip)
{
    sim_on = sim_nor_only = sim_irq_off = st_io_active = 0;
    memset(&st_async, 0, sizeof st_async);
    memset(st_blank, 0, sizeof st_blank);
    memset(&st_flash, 0, sizeof st_flash);
    fnor_reset(emu_flash, chip, 1);
    st_flash_identify(chip ? 0xB36014u : 0x856014u);
    st_runtime = 0;
    sq_dirty = 0;
    memset(&sq_st, 0, sizeof sq_st);
    sq_load();
    cu.now = fm1_ms; cu.booted = 1;
    cr_safe = cfs_restore_lock = 0;
    sq_retry_ms = 0;
    sq_changed_ms = cu.now - CF_SET_QUIET_MS;
}

static void seq_record(unsigned pat, unsigned trk, unsigned bar, unsigned note, unsigned rootkey)
{
    sqr_ev_t e = {0};
    squ.rtrk = (uint8_t)trk; squ.rr = sqp_rw; squ.ropen = 0;
    e.kind = trk == SQ_DRUMS ? 3 : 1;
    e.pat = (uint8_t)pat; e.bar = (uint8_t)bar;
    e.n = trk == SQ_DRUMS ? note % SQ_NLANE : 3;
    e.note[0] = (uint8_t)note; e.note[1] = (uint8_t)(note + 4); e.note[2] = (uint8_t)(note + 7);
    e.root = (uint8_t)(note % 12); e.nb = 2;
    e.bass[0] = (uint8_t)(note - 12); e.bass[1] = (uint8_t)note;
    e.mask = 0x91; e.btns = 1; e.rkey = (uint8_t)rootkey; e.h = 3;
    sqp_rpush(&e); sq_rec_poll();
    if (trk != SQ_DRUMS) {
        e.kind = 2; e.dur = 96;
        sqp_rpush(&e); sq_rec_poll();
    }
}

static void seq_fixture(unsigned count)
{
    sqp_stop(); sq_defaults(); memset(&sqh, 0, sizeof sqh);
    cs.beats = sq_beats = 4; cs.chord.octave = 0; cs.chord.algo = CF_ALG_TOP_LOCK;
    for (unsigned p = 0; p < count; p++) {
        sq_fresh(&sq_st.pat[p], cs.beats);
        for (unsigned t = 0; t < SQ_DRUMS; t++)
            seq_record(p, t, t, 48 + p, t ? CF_KEY_EXT + 60 : 7);
        seq_record(p, SQ_DRUMS, 0, p, 0);
        sq_st.song.pat[p] = (uint8_t)p;
    }
    sq_st.song.n = (uint8_t)count;
    for (unsigned k = 0; k < SQ_NCHUNK; k++)
        sq_saved[k] = ~cfs_fnv((uint8_t *)&sq_st + k * SQ_CHUNK, sq_chunk_len(k));
    sq_save_write();
    CHECK(!sq_dirty, "multi-pattern baseline saved");
}

/* Cut each erase/program after its first cooperative slice, at the next NOR
 * command. The model partially applies the interrupted destination. Polling
 * status commands are not additional erase/program operations. */
static void seq_background(unsigned cut_op, int reverse)
{
    unsigned spins = 0;
    sim_nor_only = 1;
    if (reverse) {
        unsigned k = 5;
        memcpy(sq_save_view.chunk, (uint8_t *)&sq_st + k * SQ_CHUNK, sq_chunk_len(k));
        sq_save_view.index = k;
        sq_save_view.hash = cfs_fnv(sq_save_view.chunk, sq_chunk_len(k));
        CHECK(st_async_put_ref(sq_chunk_obj(k), sq_save_view.chunk, sq_chunk_len(k),
                              ST_ROLL, sq_save_done) == 0, "data-first fixture queues real background chunk");
    }
    while ((sq_dirty || st_async_busy()) && spins++ < 1000000u) {
        if (!st_async_busy()) sq_save_poll();
        unsigned before = fnor.programs + fnor.erases;
        if (st_async_busy()) st_async_poll();
        unsigned after = fnor.programs + fnor.erases;
        if (after != before && after == cut_op) {
            CHECK(fnor.op != 0, "cut point is an unfinished erase/program operation");
            fnor.cut_at = fnor.events + 1u;
        }
    }
    CHECK(!sq_dirty && !st_async_busy(), "all background chunks finish");
    sim_nor_only = 0;
}

static void seq_power_cuts(unsigned chip)
{
    static uint8_t baseline[sizeof emu_flash];
    static sq_store_t before;
    static sq_pat_t after;
    seq_reboot(chip); seq_fixture(8); before = sq_st;
    memcpy(baseline, emu_flash, sizeof baseline);
    sq_fresh(&sq_st.pat[8], 4);
    seq_record(8, SQ_CHORDS, 0, 60, 7);
    seq_record(8, SQ_LAYER, 1, 65, CF_KEY_EXT + 65);
    seq_record(8, SQ_DRUMS, 0, 4, 0);
    /* Both the plain lead-in and its recorded Biotron answer must
     * survive a cut between the checksum and pattern chunks. */
    sq_ev_t answer = sq_st.pat[8].ev[0];
    answer.bar = 2;
    answer.btns |= 0x8000u | (GARDEN_TIDE << 11);
    CHECK(sq_put_played(&sq_st.pat[8], &answer) >= 0, "record Tide into the recovery fixture");
    after = sq_st.pat[8];
    for (unsigned reverse = 0; reverse < 2; reverse++) {
        memcpy(emu_flash, baseline, sizeof baseline); seq_reboot(chip);
        sq_st.pat[8] = after; sq_dirty = 1;
        seq_background(0, reverse);
        unsigned ops = fnor.programs + fnor.erases;
        printf("SEQUENCE SWEEP chip=%u data_first=%u flash_ops=%u\n", chip, reverse, ops); fflush(stdout);
        CHECK(ops > 2, "cut sweep spans both checksum and pattern chunks");
        seq_reboot(chip);
        CHECK(!memcmp(&sq_st.pat[8], &after, sizeof after) && !sq_dirty,
              "complete multi-chunk save reboots cleanly");
        unsigned repaired = 0;
        for (unsigned cut = 1; cut <= ops; cut++) {
            memcpy(emu_flash, baseline, sizeof baseline); seq_reboot(chip);
            sq_st.pat[8] = after; sq_dirty = 1;
            int jump = setjmp(fnor_jump);
            if (!jump) { seq_background(cut, reverse); CHECK(0, "every requested operation is interrupted"); }
            else CHECK(jump == 2, "power cut, not driver panic");
            seq_reboot(chip);
            CHECK(!memcmp(sq_st.pat, before.pat, 8u * sizeof(sq_pat_t)),
                  "power cut keeps patterns A through H byte-for-byte");
            CHECK(!memcmp(&sq_st.song, &before.song, sizeof before.song), "power cut keeps the song");
            CHECK(!memcmp(&sq_st.pat[8], &before.pat[8], sizeof after) ||
                  !memcmp(&sq_st.pat[8], &after, sizeof after), "pattern I is exactly old or new, never torn");
            if (sq_dirty) {
                repaired++;
                CHECK(sq_st.check == cfs_fnv(&sq_st.song, sizeof sq_st - __builtin_offsetof(sq_store_t, song)),
                      "repaired checksum describes the recovered store");
                static sq_store_t recovered;
                recovered = sq_st;
                seq_background(0, 0); seq_reboot(chip);
                CHECK(!sq_dirty && !memcmp(&sq_st, &recovered, sizeof recovered),
                      "normal background save persists repair without changing recovered patterns");
            }
        }
        CHECK(repaired, "cut sweep reaches an intact but mixed-generation store");
        printf("SEQUENCE CUT chip=%u data_first=%u flash_ops=%u cuts=%u repairs=%u\n",
               chip, reverse, ops, ops, repaired);
    }
}

static int seq_overlaps(unsigned pat, unsigned chunk)
{
    unsigned a = __builtin_offsetof(sq_store_t, pat) + pat * sizeof(sq_pat_t);
    unsigned b = chunk * SQ_CHUNK;
    return a < b + sq_chunk_len(chunk) && b < a + sizeof(sq_pat_t);
}

static void seq_missing_chunks(unsigned chip)
{
    static uint8_t baseline[sizeof emu_flash];
    static sq_store_t before, expected;
    static const sq_pat_t empty;
    seq_reboot(chip); seq_fixture(SQ_NPAT); before = sq_st;
    memcpy(baseline, emu_flash, sizeof baseline);
    for (unsigned mode = 0; mode < 3; mode++)
      for (unsigned k = 1; k < SQ_NCHUNK; k++) {
        memcpy(emu_flash, baseline, sizeof baseline); seq_reboot(chip);
        if (mode == 1) {
            CHECK(st_save(sq_chunk_obj(k), (uint8_t *)&sq_st + k * SQ_CHUNK, sq_chunk_len(k) - 1u) == 0,
                  "short later chunk has a valid record CRC");
        } else {
            for (unsigned copy = 0; copy < 2; copy++)
                memset(emu_flash + st_sector(sq_chunk_obj(k), copy), 255, ST_SECTOR);
        }
        if (mode == 2) {
            sq_st.song.mute = 1;
            CHECK(st_save(sq_chunk_obj(0), &sq_st, sq_chunk_len(0)) == 0,
                  "legacy song mute has valid record CRC and a stale global checksum");
        }
        seq_reboot(chip); expected = before;
        if (mode == 2) expected.song.mute = SQ_MUTE_OWN | 1u;
        for (unsigned p = 0; p < SQ_NPAT; p++) {
            if (seq_overlaps(p, k)) expected.pat[p] = empty;
            CHECK(!memcmp(&sq_st.pat[p], &expected.pat[p], sizeof(sq_pat_t)),
                  "missing chunk clears only overlapping patterns, including both edges");
        }
        CHECK(!memcmp(&sq_st.song, &expected.song, sizeof expected.song) && sq_dirty,
              "missing later chunk retains song and schedules repair");
        for (unsigned j = 0; j < SQ_NCHUNK; j++) {
            uint32_t h = cfs_fnv((uint8_t *)&sq_st + j * SQ_CHUNK, sq_chunk_len(j));
            int changed = !j || j == k || memcmp((uint8_t *)&before + j * SQ_CHUNK,
                                                (uint8_t *)&sq_st + j * SQ_CHUNK, sq_chunk_len(j));
            CHECK(sq_saved[j] == (changed ? ~h : h), "only missing or changed chunks are unsaved");
        }
        expected = sq_st;
        seq_background(0, 0); seq_reboot(chip);
        CHECK(!sq_dirty && !memcmp(&sq_st, &expected, sizeof expected), "missing chunk repair survives reboot");
    }
    memcpy(emu_flash, baseline, sizeof baseline);
    for (unsigned copy = 0; copy < 2; copy++)
        memset(emu_flash + st_sector(sq_chunk_obj(0), copy), 255, ST_SECTOR);
    seq_reboot(chip);
    for (unsigned p = 0; p < SQ_NPAT; p++)
        CHECK(!memcmp(&sq_st.pat[p], &empty, sizeof empty), "missing chunk zero retains default behavior");
    printf("SEQUENCE MISSING chip=%u chunks=1..6 erased=PASS short=PASS legacy_mute=PASS default_chunk0=PASS\n", chip);
}

static void seq_header_paths(unsigned chip)
{
    static uint8_t baseline[sizeof emu_flash];
    static sq_store_t before;
    static const sq_pat_t empty;
    seq_reboot(chip); seq_fixture(SQ_NPAT);
    /* A healthy checksum keeps today's exact load semantics, even for fields
     * a repair would normalize. This deliberately does not run the player. */
    sq_st.pat[9].kit = 255; sq_st.pat[9].steps[0][0] = 5;
    sq_save_write(); before = sq_st;
    memcpy(baseline, emu_flash, sizeof baseline);
    seq_reboot(chip);
    CHECK(!sq_dirty && !memcmp(&sq_st, &before, sizeof before), "healthy load never sanitizes or dirties bytes");
    for (unsigned k = 0; k < SQ_NCHUNK; k++)
        CHECK(sq_saved[k] == cfs_fnv((uint8_t *)&sq_st + k * SQ_CHUNK, sq_chunk_len(k)),
              "healthy load preserves saved hashes");
    for (unsigned kind = 0; kind < 3; kind++) {
        memcpy(emu_flash, baseline, sizeof baseline); seq_reboot(chip);
        if (kind == 0) sq_st.magic ^= 1u;
        if (kind == 1) sq_st.size--;
        CHECK(st_save(sq_chunk_obj(0), &sq_st, sq_chunk_len(0) - (kind == 2)) == 0,
              "invalid header or short first chunk saved with valid record CRC");
        seq_reboot(chip);
        CHECK(!sq_st.song.n && sq_st.song.mute == SQ_MUTE_OWN, "invalid header keeps default song");
        for (unsigned p = 0; p < SQ_NPAT; p++)
            CHECK(!memcmp(&sq_st.pat[p], &empty, sizeof empty), "invalid header keeps default patterns");
    }
    printf("SEQUENCE HEADER healthy_exact=PASS bad_magic=PASS bad_size=PASS short_chunk0=PASS\n");
}

static void seq_sanitize_noop(void)
{
    static sq_store_t before;
    sq_defaults(); before = sq_st; sq_sanitize();
    CHECK(!memcmp(&sq_st, &before, sizeof before), "sanitizer preserves all-zero empty patterns");
    seq_fixture(SQ_NPAT);
    for (unsigned beats = 2; beats <= 7; beats++)
        for (unsigned kit = 0; kit < SQ_NKIT; kit++)
            for (unsigned grid = 0; grid < (unsigned)SQ_NKS; grid++) {
                cs.beats = sq_beats = (uint8_t)beats;
                for (unsigned p = 0; p < SQ_NPAT; p++) {
                    sq_pat_t *v = &sq_st.pat[p];
                    v->kit = SQ_KIT_ORDER[kit];
                    v->swing = p & 1u ? 100 : 0;
                    v->arp = (p & 1u) ? (1u << SQ_CHORDS) | (1u << SQ_LAYER) : 0;
                    v->mute = (uint8_t)(p & 15u);
                    for (unsigned l = 0; l < SQ_NLANE; l++) {
                        v->dkit[l] = SQ_KIT_ORDER[(kit + l) % SQ_NKIT];
                        v->dlev[l] = (uint8_t)(l & 1u ? 100 : 0);
                    }
                    for (unsigned t = 0; t < SQ_NTRK; t++) {
                        sq_set_bars(v, t, 1u + p % SQ_BARS);
                        sq_set_start(v, t, SQ_BARS - (1u + p % SQ_BARS));
                        for (unsigned b = 0; b < SQ_BARS; b++) sq_set_steps(v, t, b, SQ_KS[grid]);
                    }
                }
                before = sq_st; sq_sanitize();
                CHECK(!memcmp(&sq_st, &before, sizeof before), "sanitizer is byte-for-byte no-op on every kit/grid/metre");
            }
    sq_defaults(); sq_fresh(&sq_st.pat[0], 4); sq_st.pat[0].bars = 0;
    before = sq_st; sq_sanitize();
    CHECK(!memcmp(&sq_st, &before, sizeof before), "empty initialized pattern remains unchanged");
    printf("SEQUENCE SANITIZE firmware_stores=%u recorded_tracks=3 empty=PASS\n", 6u * SQ_NKIT * SQ_NKS);
}

static uint32_t seq_random(uint32_t *seed)
{
    *seed ^= *seed << 13; *seed ^= *seed >> 17; *seed ^= *seed << 5;
    return *seed;
}

static void seq_sanitize_fuzz(void)
{
    uint32_t seed = 0x51a7c0deu;
    for (unsigned trial = 0; trial < 300; trial++) {
        for (unsigned i = 0; i < sizeof sq_st; i++) ((uint8_t *)&sq_st)[i] = (uint8_t)seq_random(&seed);
        sq_sanitize();
        CHECK(sq_st.song.n <= SQ_SONG && !(sq_st.song.mute & ~(SQ_MUTE_OWN | 15u)), "fuzz song bounds");
        for (unsigned i = 0; i < SQ_SONG; i++) CHECK(sq_st.song.pat[i] < SQ_NPAT, "fuzz song pattern index");
        for (unsigned p = 0; p < SQ_NPAT; p++) {
            const sq_pat_t *v = &sq_st.pat[p];
            CHECK(v->bars <= SQ_BARS && v->nev <= SQ_NEV, "fuzz pattern counts");
            if (!v->bars) continue;
            CHECK(v->kit < SQ_NKIT && v->follow <= 1 && v->tonic < 12 && v->scale < CF_NSCALES,
                  "fuzz pattern key and kit");
            CHECK(v->swing <= 100 && !(v->arp & ~0x55u) && !(v->mute & ~15u), "fuzz pattern levels and flags");
            for (unsigned l = 0; l < SQ_NLANE; l++)
                CHECK(v->dkit[l] < SQ_NKIT && v->dlev[l] <= 100, "fuzz drum kit and level");
            for (unsigned t = 0; t < SQ_NTRK; t++) {
                CHECK(v->ts[t] < SQ_BARS && v->tb[t] >= 1 && v->ts[t] + v->tb[t] <= SQ_BARS,
                      "fuzz track window");
                for (unsigned b = 0; b < SQ_BARS; b++) {
                    unsigned valid = 0;
                    for (unsigned k = 0; k < (unsigned)SQ_NKS; k++) valid |= v->steps[t][b] == SQ_KS[k];
                    CHECK(valid, "fuzz grid is a supported steps value");
                }
            }
            for (unsigned i = 0; i < v->nev; i++) {
                const sq_ev_t *e = &v->ev[i];
                CHECK(e->trk < SQ_DRUMS && e->bar < SQ_BARS && e->n <= 6 && e->nb <= 2,
                      "fuzz event indices and note counts");
                CHECK(e->len >= 1 && e->pos < 7u * SQ_UB && e->root < 12 && !(e->mask & ~0xfffu),
                      "fuzz event timing and chord");
                CHECK(!(e->algo_oct & ~(31u | SQ_BIO_FULL)) && ((e->algo_oct >> 2) & 7u) <= 6,
                      "fuzz recorded algorithm and octave");
                CHECK(!(e->algo_oct & SQ_BIO_FULL) || (e->trk != SQ_BASS && sq_bio_style(e)),
                      "saved Full is limited to Biotron steps");
                CHECK(!(e->btns & ~SQ_BUTTONS) || (e->trk != SQ_BASS && sq_bio_style(e) &&
                      sq_bio_style(e) < 16), "only valid R slots on synth tracks");
                for (unsigned n = 0; n < e->n; n++) CHECK(e->note[n] <= 127, "fuzz active note range");
                for (unsigned n = 0; n < e->nb; n++) CHECK(e->bass[n] <= 127, "fuzz active bass range");
            }
        }
        for (unsigned beats = 2; beats <= 7; beats++) {
            sq_beats = (uint8_t)beats;
            for (unsigned p = 0; p < SQ_NPAT; p++) {
                const sq_pat_t *v = &sq_st.pat[p];
                CHECK(sq_len(v) >= 1 && sq_len(v) <= SQ_BARS, "fuzz length helper");
                for (unsigned t = 0; t < SQ_NTRK; t++)
                    for (unsigned b = 0; b < SQ_BARS; b++) {
                        unsigned steps = sq_steps(v, t, b);
                        CHECK(steps >= 1 && steps <= SQ_MAXST && SQ_U % steps == 0, "fuzz steps helper");
                    }
                sqp_start(p, 0);
                for (unsigned tick = 0; tick < beats * SQ_PPQN; tick++) sqp_tick1();
                sqp_stop();
            }
        }
    }
    printf("SEQUENCE FUZZ seed=51a7c0de stores=300 metres=2..7 player_ticks=PASS\n");
}

static void seq_recovery_tests(unsigned chip)
{
    st_async_drain(); sim_on = 0;
    seq_power_cuts(chip);
    seq_missing_chunks(chip);
    seq_header_paths(chip);
    seq_sanitize_noop();
    seq_sanitize_fuzz();
}
