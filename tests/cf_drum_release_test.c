/* SPDX-License-Identifier: GPL-3.0-only */
/* DREAM BELLS ringing beside a fifth percussion lane. The regression is a
 * lost pitch between chord attacks; no MIDI Note On asks for its replacement.
 * GPT's rc25 test; here without its voice-pool internals (VOICE_BUDGET_AFTER_BLOCK is GPT's design only): the
 * chord's release tails must survive the drums' fifth lane, with core 1 on. */
#include "../tools/emu/web/emu_web.c"
#include <assert.h>

static const uint8_t pitches[] = {54, 58, 61, 68};
static const uint8_t kit[] = {36, 38, 39, 42};
static track_t *const chord = &trk[0], *const drums = &trk[DRUM_PART0];

static void render_halves(unsigned count)
{
    int16_t output[HALF_FRAMES * 2u];
    for (unsigned i = 0; i < count; i++)
        emu_fw_audio(output, HALF_FRAMES);
}

static voice_t *sounding(track_t *part, uint8_t note)
{
    for (unsigned i = 0; i < NVOICE; i++) {
        voice_t *v = &part->v[i];
        if (v->active && v->stage != 4u && v->note == note) return v;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int mixed = argc > 1 && !strcmp(argv[1], "mixed");
    unsigned chord_notes = NELEM(pitches) - (unsigned)mixed;
    web_boot();
    web_step(2200);
    uint32_t index = cf_snd_index(0, ENGI_VA, pool_pos_factory(ENGI_VA, 29));
    web_enc(EMU_E_PRESETS, (int)index - (int)cf_snd_pos(0));
    web_step(300);
    assert(chord->engine == ENGI_VA && trk_vmode(chord) == V_POLY &&
           !strcmp(cf_snd[0].name, "DREAM BELLS"));
    for (unsigned i = 0; i < chord_notes; i++)
        trk_note_on(chord, pitches[i], 100);
    render_halves(43);
    if (mixed) {
        cf_pool_load(1, ENGI_FM6, pool_pos_factory(ENGI_FM6, 0));
        render_halves(4);
        assert(trk[1].engine == ENGI_FM6 && trk[1].eng_req == ENGI_FM6);
        trk[1].p[P_VOICE] = V_POLY;
        trk_note_on(&trk[1], 72, 100);
        trk_note_on(&trk[1], 76, 100);
        assert(voice_units(&trk[1]) == 1);
    }
    for (unsigned i = 0; i < chord_notes; i++)
        trk_note_off(chord, pitches[i]);
    for (unsigned i = 0; i < NELEM(kit); i++)
        trk_note_on(drums, kit[i], 100);
    render_halves(2);
    assert(cr_dualcore_active());
#ifdef VOICE_BUDGET_AFTER_BLOCK
    /* Inline host jobs have no worker clock. Supply explicit timing inputs
     * for the same bundle rendered above, independent of host CPU speed. */
    assert(voice_pool.bundled && voice_pool.on_time);
    cf_c1.unit_ticks = 50;
    cf_c1.drum_estimate = 120;
    vl_mark[0] = (uint16_t)vl_mark_of(chord);
    vl_drum_cost[0] = 480;
    voice_pool.last_half_us = VL_TARGET - 480;
    assert(!voice_has_room(drums));  /* the full expected margin is required */
    voice_pool.last_half_us = 1600;
    voice_budget_before_block(2700u * FM1_TICKS_PER_US, 0u, FM1_TICKS_PER_US);
    assert(!voice_has_room(drums));  /* this IRQ has already arrived late */
    voice_budget_before_block(0u, 0u, FM1_TICKS_PER_US);
    cf_c1.bundle_total++;
    voice_budget_after_block(VL_TARGET * FM1_TICKS_PER_US / 4u + 1u, CTL, FM1_TICKS_PER_US);
    assert(!voice_has_room(drums));  /* late prefix even before the first extra voice */
    cf_c1.bundle_total++;
    voice_budget_after_block(200u * FM1_TICKS_PER_US, CTL, FM1_TICKS_PER_US);
    uint32_t mark = cf_c1.estimate_mark;
    cf_c1.estimate_mark ^= 1u << 8;
    assert(!voice_has_room(drums));  /* the last bundle belongs to a different patch */
    cf_c1.estimate_mark = mark;
#endif
    unsigned kills = voice_kills;
    trk_note_on(drums, 46, 100);
    render_halves(2);
    for (unsigned i = 0; i < chord_notes; i++) {
        voice_t *v = sounding(chord, pitches[i]);
        if (!v) fprintf(stderr, "DREAM BELLS lost release pitch %u on the open hat\n", pitches[i]);
        assert(v && !v->gate && v->s[7] > 0);
    }
    for (unsigned i = 0; i < NELEM(kit); i++) assert(sounding(drums, kit[i]));
    assert(sounding(drums, 46) && voice_kills == kills);
#ifdef VOICE_BUDGET_AFTER_BLOCK
    assert(voice_pool.expanded && voices_busy_of(drums) == VBUDGET + 2u);
    if (mixed) {
        /* Prefer the two released one-unit FM voices over a held bass. */
        for (unsigned i = 0; i < chord_notes; i++)
            trk_note_on(chord, pitches[i], 100);
        trk_note_off(&trk[1], 72);
        trk_note_off(&trk[1], 76);
    }
    /* A refused job or a late prefix immediately restores the serial pool. */
    if (!mixed) cf_c1.bundle_total++;
    voice_budget_after_block(mixed ? 0u : VL_TARGET * FM1_TICKS_PER_US,
                             HALF_FRAMES, FM1_TICKS_PER_US);
    assert(!voice_pool.expanded && voices_busy_of(drums) == VBUDGET);
    assert(voice_kills == kills + (mixed ? 2u : 1u) && sounding(drums, 46));
#endif
    puts("PASS chord release tails survive the drums' fifth lane");
    return 0;
}
