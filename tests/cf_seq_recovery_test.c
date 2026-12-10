/* SPDX-License-Identifier: GPL-3.0-only */
/* Included by cf_settings_async_test.c: real recorder, loader and blocking
 * writer against the NOR model. These cuts are not physical device timings. */
static void seq_reboot(unsigned chip)
{
    sim_on = sim_irq_off = st_io_active = 0;
    memset(&st_async, 0, sizeof st_async);
    memset(st_blank, 0, sizeof st_blank);
    memset(&st_flash, 0, sizeof st_flash);
    fnor_reset(emu_flash, chip, 1);
    st_flash.jedec = chip ? 0xB36014u : 0x856014u;
    st_runtime = 0;
    sq_dirty = 0;
    sq_load();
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
        CHECK(sq_st.pat[p].nev == SQ_DRUMS, "baseline has notes on each melodic track");
        sq_st.song.pat[p] = (uint8_t)p;
    }
    sq_st.song.n = (uint8_t)count;
    for (unsigned k = 0; k < SQ_NCHUNK; k++)
        sq_saved[k] = ~cfs_fnv((uint8_t *)&sq_st + k * SQ_CHUNK, sq_chunk_len(k));
    sq_save_write();
    CHECK(!sq_dirty, "multi-pattern baseline saved");
}

/* The blocking writer walks upward, even when A and I change together. For
 * the opposite generation mix, commit I first through the same record writer,
 * then let sq_save_write persist the outstanding checksum. */
static void seq_write(unsigned cut, int data_first)
{
    fnor.cut_op = cut;
    sim_on = 1;
    if (data_first) {
        unsigned k = 5;
        const uint8_t *src = (const uint8_t *)&sq_st + k * SQ_CHUNK;
        CHECK(!st_save(sq_chunk_obj(k), src, sq_chunk_len(k)), "data-first pattern chunk committed");
        sq_saved[k] = cfs_fnv(src, sq_chunk_len(k));
    }
    sq_save_write();
    sim_on = 0;
}

static void seq_cut(unsigned cut, int data_first)
{
    switch (setjmp(fnor_jump)) {
    case 0:
        seq_write(cut, data_first);
        CHECK(0, "every requested erase/program must be interrupted");
        break;
    case 2:
        CHECK(fnor.op && fnor.programs + fnor.erases == cut, "power cut inside requested flash operation");
        break;
    default:
        CHECK(0, "driver panic instead of power cut");
    }
}

static void seq_power_cuts(unsigned chip)
{
    static uint8_t baseline[sizeof emu_flash];
    static sq_store_t before, edited, recovered;
    /* Only the NOR clock runs during this sweep. Audio, USB and UI autosave
     * have already been exercised by the enclosing test. */
    next_timer = next_audio = next_sof = next_midi = UINT64_MAX;
    seq_reboot(chip); seq_fixture(8); before = sq_st;
    memcpy(baseline, emu_flash, sizeof baseline);
    sq_fresh(&sq_st.pat[8], 4);
    seq_record(8, SQ_CHORDS, 0, 60, 7);
    seq_record(8, SQ_LAYER, 1, 65, CF_KEY_EXT + 65);
    seq_record(8, SQ_DRUMS, 0, 4, 0);
    CHECK(sq_st.pat[8].nev == 2, "pattern I has two recorded notes");
    edited = sq_st;
    for (unsigned mode = 0; mode < 3; mode++) {
        int data_first = mode == 2;
        edited.pat[0] = before.pat[0];
        if (mode == 1) edited.pat[0].swing = 75;
        memcpy(emu_flash, baseline, sizeof baseline); seq_reboot(chip);
        sq_st = edited; sq_dirty = 1;
        seq_write(0, data_first);
        unsigned ops = fnor.programs + fnor.erases;
        CHECK(fnor.erases == 2 && fnor.programs > 2, "save writes both changed chunks");
        seq_reboot(chip);
        CHECK(!sq_dirty && !memcmp(sq_st.pat, edited.pat, sizeof edited.pat) &&
              !memcmp(&sq_st.song, &before.song, sizeof before.song), "complete save reboots cleanly");
        unsigned repaired = 0;
        for (unsigned cut = 1; cut <= ops; cut++) {
            memcpy(emu_flash, baseline, sizeof baseline); seq_reboot(chip);
            sq_st = edited; sq_dirty = 1;
            seq_cut(cut, data_first); seq_reboot(chip);
            CHECK(!memcmp(&sq_st.song, &before.song, sizeof before.song), "cut keeps the song");
            CHECK(!memcmp(&sq_st.pat[1], &before.pat[1], 7u * sizeof(sq_pat_t)), "cut keeps patterns B through H");
            CHECK(!memcmp(&sq_st.pat[0], &before.pat[0], sizeof(sq_pat_t)) ||
                  !memcmp(&sq_st.pat[0], &edited.pat[0], sizeof(sq_pat_t)), "pattern A is exactly old or new");
            int new_i = !memcmp(&sq_st.pat[8], &edited.pat[8], sizeof(sq_pat_t));
            CHECK(new_i || !memcmp(&sq_st.pat[8], &before.pat[8], sizeof(sq_pat_t)), "pattern I is exactly old or new");
            if (sq_dirty) {
                repaired++;
                CHECK(new_i == data_first, "mixed store contains the generation committed first");
                CHECK(!memcmp(&sq_st.pat[0], &edited.pat[0], sizeof(sq_pat_t)), "cut retains the committed A edit");
                CHECK(sq_st.check == cfs_fnv(&sq_st.song, sizeof sq_st - __builtin_offsetof(sq_store_t, song)),
                      "repaired checksum describes the recovered store");
                recovered = sq_st;
                sq_save_write(); seq_reboot(chip);
                CHECK(!sq_dirty && !memcmp(&sq_st, &recovered, sizeof recovered), "repair persists through reboot");
            }
        }
        CHECK(repaired, "sweep reaches an intact but mixed-generation store");
        printf("SEQUENCE CUT chip=%u edit=%s data_first=%d flash_ops=%u cuts=%u repairs=%u\n",
               chip, mode == 1 ? "A+I" : "I", data_first, ops, ops, repaired);
    }
}

static int seq_overlaps(unsigned pat, unsigned chunk)
{
    unsigned a = __builtin_offsetof(sq_store_t, pat) + pat * sizeof(sq_pat_t);
    unsigned b = chunk * SQ_CHUNK;
    return a < b + sq_chunk_len(chunk) && b < a + sizeof(sq_pat_t);
}

static void seq_check_defaults(void)
{
    static const sq_store_t defaults = { .song = { .mute = SQ_MUTE_OWN } };
    CHECK(!memcmp(&sq_st, &defaults, sizeof defaults), "invalid first chunk loads exact factory defaults");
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
        sq_save_write(); seq_reboot(chip);
        CHECK(!sq_dirty && !memcmp(&sq_st, &expected, sizeof expected), "missing chunk repair survives reboot");
    }
    memcpy(emu_flash, baseline, sizeof baseline);
    for (unsigned copy = 0; copy < 2; copy++)
        memset(emu_flash + st_sector(sq_chunk_obj(0), copy), 255, ST_SECTOR);
    seq_reboot(chip);
    seq_check_defaults();
    printf("SEQUENCE MISSING chip=%u chunks=1..6 erased short legacy_mute missing_chunk0\n", chip);
}

static void seq_header_paths(unsigned chip)
{
    static uint8_t baseline[sizeof emu_flash];
    static sq_store_t before;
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
        seq_check_defaults();
    }
    printf("SEQUENCE HEADER healthy_exact bad_magic bad_size short_chunk0\n");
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
    printf("SEQUENCE SANITIZE firmware_stores=%u empty_patterns_checked\n", 6u * SQ_NKIT * SQ_NKS);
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
            if (!v->bars) {
                CHECK(!v->nev, "empty grid has no recorded events");
                continue;
            }
            CHECK(v->kit < SQ_NKIT && v->follow <= 1 && v->tonic < 12 && v->scale < CF_NSCALES,
                  "fuzz pattern key and kit");
            CHECK(v->swing <= 100 && !(v->arp & ~5u) && !(v->mute & ~15u), "fuzz pattern levels and flags");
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
                CHECK(e->note[0] <= 127 && !(e->btns & ~((1u << CF_TOP_NBTN) - 1u)), "fuzz first note and buttons");
                CHECK(!(e->algo_oct & ~31u) && (e->algo_oct >> 2) <= 6, "fuzz recorded algorithm and octave");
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
    printf("SEQUENCE FUZZ seed=51a7c0de stores=300 metres=2..7 player_ticks_checked\n");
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
