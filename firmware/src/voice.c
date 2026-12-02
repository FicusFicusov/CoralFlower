/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* Voice allocation, envelopes, LFO and per-track rendering.
 * Runs in the audio ISR.
 *
 * Each synth part has its own NVOICE voices (so MONO / LEGATO / UNISON keep using
 * v[0..]; POLY uses the engine's cap, NPOLY or FM6's 16), but the parts' sounding voices
 * share one budget of VBUDGET units (a voice of an engine capped above NPOLY takes one, any
 * other two; a measured CoralFlower chord/drum bundle discounts work that overlaps). A part that starts
 * a voice while the budget is full takes one from any part (voice_victim): the oldest
 * released voice, else the oldest extra UNISON voice, else the quietest drum hit, else the
 * oldest held voice of a POLY part that is not its lowest note. A voice taken from another part fades out
 * over one block (stage 4: the envelope goes to 0, the block's amplitude ramp
 * declicks it); one of the part's own is restarted in place, as before. Extra UNISON
 * voices only start when there is room. */
#ifndef TRK_GLIDE
#define TRK_GLIDE(t) ((t)->p[P_GLIDE])               /* a part's portamento (CoralFlower: the LAYER's alone; the chords'
                                                      * glide is its player's, cf_play.c) */
#endif
static uint32_t vage;                                   /* voice ages: one clock for every part */
static int32_t lfo_wave(track_t *t, uint32_t ph)
{
    switch (t->p[P_LWAVE]) {
    case 1:
        return osc_tri(ph);
    case 2:
        return (int32_t)(ph >> 16) - 32768;
    case 3:
        return ph < 0x80000000u ? 32767 : -32767;
    case 4:
        return (int32_t)(t->lfo_rnd >> 16) - 32768;
    default:
        return osc_sine(ph);
    }
}

/* the S&H value of a new LFO cycle. Parts 1..3 draw it from the shared generator (rng); part 4 has its
 * own xorshift, so the shared sequence, which also seeds the engines' noise (PHYS, VOICE, ..), does not
 * depend on part 4's LFO (the golden renders rely on it) */
#define LFO_SHARED_RNG 3u
static uint32_t lfo_rand(track_t *t)
{
    uint32_t s = t->lfo_rnd ? t->lfo_rnd : 0x9E3779B9u;
    if ((uint32_t)(t - trk) < LFO_SHARED_RNG)
        return rng();
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

static void track_lfo_tick(track_t *t)
{
    uint32_t old = t->lfo_ph;
    t->lfo_ph += LFO_INC[t->p[P_LRATE] & 127];
    if (t->lfo_ph < old)
        t->lfo_rnd = lfo_rand(t);
    t->lfo_val = lfo_wave(t, t->lfo_ph);
    if (t->lfo_fade < 32767) {
        int32_t step = (int32_t)(ENV_LIN[t->p[P_LFADE] & 127] >> 9);
        t->lfo_fade = t->p[P_LFADE] ? clamp(t->lfo_fade + (step ? step : 1), 0, 32767) : 32767;
    }
}

#if CF_CORE1
#include "cf_core1.h"
#endif

#ifndef CF_VLOAD
#define CF_VLOAD 0
#endif
#if CF_VLOAD
/* CoralFlower 0.5-rc3: a VA sound sounds as many voices as the core has time for, no fixed cap (the owner, 2026-10-22:
 * "пока хватает производительности — не ограничивать"; rc2 had a cap per patch). audio.c measures each half (2.9 ms):
 * its render time (vl_half), and fx.c each part's time over its voices (vl_part), so a voice's cost is the unit's own
 * (until a sound has been measured: its estimate, eng_va.c va_cost). A part's cap for the next half: the voices of that
 * cost that fit under 82 % beside what the other parts took (the tail and the power-on sound not counted: they give way
 * by themselves, voice_tail_yield, cf_fx.c cf_boot_yield). Fewer parts playing (no pattern, no LAYER): more voices. A
 * new note past the cap takes a voice as before (voice_alloc: the oldest released one, after its fade; then a held one,
 * the chord's fifth first, the note the ear misses least), so a chord change is one voice for one, no block with both.
 * A part over its cap (others started playing) lets its oldest released voice go, one a half. 82: the chord changes'
 * peaks stay under the guard's 85 % (audio.c shed_voice; the emulator's CF_LOADMODEL, rc3: 80 left TAPE STRINGS a voice
 * short of rc2's six, 85 went over the line more often in a pattern) */
#define VL_HALF_US (HALF_FRAMES * 1000000u / FS)
#ifndef VL_TARGET
#if CF_CORE1
#define VL_TARGET (VL_HALF_US * (100u - CF_UI_RESERVE_PERCENT) / 100u)
#else
#define VL_TARGET (VL_HALF_US * 82u / 100u)
#endif
#endif
#define VL_MIN 3u                                       /* (a triad always: the guard sees to the rest) */
#define VL_COST_DEF 200u                                /* us a half: a voice of an engine with no estimate */
static uint32_t vl_ticks[NSND];                         /* this half's render time per part, ticks (fx.c) */
static uint16_t vl_vblk[NSND];                          /* .. and its voices, summed over the half's blocks */
static uint16_t vl_cost[NSND];                          /* a voice's time over a half, us, as measured */
static uint16_t vl_mark[NSND];                          /* .. for this sound (vl_mark_of; another: not measured yet) */
static uint16_t vl_us[NSND];                            /* the last half's time per part, us */
static uint16_t vl_all;                                 /* .. and the whole half's */
#if CF_CORE1
/* Only successful split blocks teach the parallel predictor. The components
 * remain positive: preparation/mix work scales per voice; independent kernels
 * scale in pairs at the slower measured core's rate. */
static struct {
    uint32_t overhead_ticks, main_ticks, worker_ticks, drum_ticks;
    uint16_t main_voices, worker_voices;
    uint8_t invalid, bundle_blocks, plain_blocks;
    uint8_t observed_blocks, min_voices;
} vl_parallel[NSND];
static uint16_t vl_prepare_cost[NSND], vl_kernel_cost[NSND], vl_drum_cost[NSND];

/* The drum render is already inside the chord part's elapsed time. It must
 * remain in the prediction when that part is subtracted from vl_all. Choose
 * the same split as the dispatcher, then price it at the slower measured core
 * rate. Effects and other parts stay in `other`. Never assume a better split
 * than the one the dispatcher will actually choose. */
static uint32_t vl_split_cost(uint32_t voices, uint32_t kernel, uint32_t drums, int bundle)
{
    uint32_t first = cf_c1_va_worker(voices, bundle);
    uint32_t main = (voices - first) * kernel, worker = first * kernel + drums;
    return main > worker ? main : worker;
}
#endif
static uint32_t vl_aside_ticks;                         /* this half's time of a sound that gives way by itself
                                                         * (CoralFlower's power-on sound, cf_fx.c cf_boot_yield) */
static uint16_t vl_aside;                               /* .. the last half's, us: not counted against the parts */

static uint32_t vl_mark_of(const track_t *t)
{
    uint32_t mark = (uint32_t)t->engine << 8 | (t->engine == ENGI_VA ? va_cost(t) & 255u : 0u);
#if CF_CORE1
    if (t->engine == ENGI_VA && cr_dualcore_active()) mark |= 0x8000u;
#endif
    return mark;
}
static uint32_t vl_cost_of(const track_t *t)
{
    uint32_t p = (uint32_t)(t - trk);
    if (vl_cost[p] && vl_mark[p] == vl_mark_of(t))
        return vl_cost[p];
    return t->engine == ENGI_VA ? va_cost(t) * 11u / 4u : VL_COST_DEF;   /* (twentieths of a % of the model's block,
                                                         * the unit ~1.9x the model: 2902 us x 1.9 / 2000) */
}

/* a VA part's voices for now: what fits beside the others' last half */
static uint32_t vl_cap(const track_t *t)
{
    uint32_t p = (uint32_t)(t - trk), other, k;
    if (p >= NPART)
        return VA_POLY;                                 /* (the tail: what it took along) */
#if CF_CORE1
    if (p < 3u && cf_group_valid && cf_group.count[p] && cf_group.cost[p] && cf_c1.last_wall_us) {
        uint32_t local=0, remote=0, mask=cf_group.mask;
        for(uint32_t i=0;i<4;i++) {
            if(mask & (1u<<i)) remote+=cf_group.cost[i]; else local+=cf_group.cost[i];
        }
        uint32_t here=(mask & (1u<<p))?remote:local, there=(mask & (1u<<p))?local:remote;
        uint32_t spare=there>here?there-here:0;
        uint32_t unit=cf_group.cost[p]/cf_group.count[p];
        if(unit && cf_c1.last_wall_us < VL_TARGET) {
            uint32_t slack=(VL_TARGET-cf_c1.last_wall_us)*FM1_TICKS_PER_US/(HALF_FRAMES/CTL);
            uint32_t cap=cf_group.count[p]+(slack+spare)/unit;
            return cap<VL_MIN?VL_MIN:cap>VA_POLY?VA_POLY:cap;
        }
    }
#endif
    other = vl_all - vl_us[p] - vl_aside;
#if CF_NTAIL
    other -= vl_us[NTRK];
#endif
    other = other > vl_all ? 0u : other;                /* (wrapped: the parts' sum past the half's) */
#if CF_CORE1
    /* Both the whole half and each part use actual elapsed core0 CPU time.
     * TIMER5 work consumes the same wall-time target, without overlap credit. */
    other += cf_c1.irq_us;
#endif
#if CF_CORE1
    if (cr_dualcore_active() && vl_kernel_cost[p] && vl_mark[p] == vl_mark_of(t)) {
        /* Three and four voices use two kernel layers, five and six use
         * three. Per-voice averaging alone can get stuck at three forever. */
        /* In the grouped render, bass and layer occupy core 0 while drums run
         * on core 1. Their time is already included in other. Charge only
         * the additional critical-path time when projecting chord voices. */
        if (p == 0u && cf_neighbors.rendered && cf_c1_drum_allowed(CTL)) {
            uint32_t local = cf_neighbors.local_ticks / FM1_TICKS_PER_US * (HALF_FRAMES / CTL);
            if (local > other) local = other;
            uint32_t unit = vl_kernel_cost[p], drums = vl_drum_cost[p];
            for (k = VA_POLY; k > VL_MIN; k--) {
                uint32_t all_main = local + k * unit;
                uint32_t worker = all_main > drums ? (all_main - drums + unit - 1u) / (2u * unit) : 0u;
                if (worker > k) worker = k;
                uint32_t a = all_main - worker * unit, b = drums + worker * unit;
                if (other - local + (a > b ? a : b) + k * vl_prepare_cost[p] <= VL_TARGET) break;
            }
            return k;
        }
        for (k = VA_POLY; k > VL_MIN; k--)
            if (other < VL_TARGET && k * vl_prepare_cost[p] +
                vl_split_cost(k, vl_kernel_cost[p], vl_drum_cost[p], p == 0u && cf_c1_drum_allowed(CTL)) <= VL_TARGET - other) break;
        return k;
    }
#endif
    k = other < VL_TARGET ? (VL_TARGET - other) / vl_cost_of(t) : 0u;
    return k < VL_MIN ? VL_MIN : k > VA_POLY ? VA_POLY : k;
}
#endif

/* voices the engine may use (POLY and UNISON): its cap, else NPOLY */
static uint32_t trk_nvoice(const track_t *t)
{
    const engine_t *e = ENGINES[t->engine];
    uint32_t c;
#if CF_VLOAD
    if (t->engine == ENGI_VA)
        return vl_cap(t);
#endif
    c = e->cap ? e->cap(t) : e->poly;
    return !c ? NPOLY : c < NVOICE ? c : NVOICE;
}

/* the part's voice mode: P_VOICE, POLY for an engine of hits (engine_t.oneshot: DRUM) */
static uint32_t trk_vmode(const track_t *t)
{
    return ENGINES[t->engine]->oneshot ? V_POLY : (uint32_t)t->p[P_VOICE];
}

/* ------------------------------------------------- the shared voice budget --- */
static uint32_t voice_units(const track_t *t)
{
    const engine_t *e = ENGINES[t->engine];
#if CF_VLOAD && VA_POLY <= NPOLY
    /* Every possible dynamic VA cap has the same price in the static pool. */
    if (e == &ENG_VA) return 2u;
#endif
    return e->units ? e->units(t) : trk_nvoice(t) > NPOLY ? 1u : 2u;
}

/* the budget a part shares: all parts' one (Felucca, one core), or with the second core alive (cr_cpu1.h) part 1's own
 * and part 0's (with parts 2..3, which ChoralRoot leaves silent): each VBUDGET units */
#if CR_CPU1
#if CF_CORE1
#define VB_SAME(a, b) 1                         /* one shared pool, including the measured chord/drum split */
#else
#define VB_SAME(a, b) (!cr_dualcore_active() || ((a) == 1u) == ((b) == 1u))
#endif
#else
#define VB_SAME(a, b) 1
#endif
static uint32_t voices_busy_of(const track_t *self)        /* budget units of the sounding voices (not fading) of the
                                                         * parts that share self's budget */
{
    uint32_t p, i, n, u = 0, sp = (uint32_t)(self - trk);
    for (p = 0; p < NPART; p++) {                       /* (not the tail's, CF_NTAIL: the core's load rules it, not the
                                                         * budget: voice_tail_yield) */
        if (!VB_SAME(p, sp))
            continue;
        for (i = n = 0; i < NVOICE; i++)
            n += trk[p].v[i].active && trk[p].v[i].stage != 4u;
        u += n * voice_units(&trk[p]);
    }
    return u;
}
static uint32_t voices_busy(void)                       /* budget units of all parts' sounding voices (not fading) */
{
    uint32_t p, i, n, u = 0;
    for (p = 0; p < NPART; p++) {
        for (i = n = 0; i < NVOICE; i++)
            n += trk[p].v[i].active && trk[p].v[i].stage != 4u;
        u += n * voice_units(&trk[p]);
    }
    return u;
}

static uint32_t lowest_held(const track_t *t)           /* index of the lowest held note (the bass), NVOICE = none */
{
    uint32_t i, low = NVOICE;
    for (i = 0; i < NVOICE; i++)
        if (t->v[i].active && t->v[i].gate && (low == NVOICE || t->v[i].note < t->v[low].note))
            low = i;
    return low;
}

/* the voice to give up for a new one (see the top); soft: only released voices and
 * extra voices of other non-POLY parts (also ones left after a mode change).
 * A hit (DRUM) rings out by itself, its key held or not (the sequencer's never let go): it goes after the released
 * voices and the extra UNISON ones (they only start where there is room), before any held note, the quietest first
 * (a crash still ringing outlives the tails of the kick and the snare struck with it: the owner, 2026-10-20, "краш
 * замолкает от закрытого хета").
 * Returns its index, *pp its part; NVOICE = none */
static uint32_t voice_victim(const track_t *self, int soft, track_t **pp)
{
    uint32_t p, i, best = NVOICE, cat = 5;
    int32_t blv = 0;
    for (p = 0; p < NPART; p++) {
        track_t *t = &trk[p];
        const engine_t *e = ENGINES[t->engine];
        uint32_t mode;
        if (!VB_SAME(p, (uint32_t)(self - trk)))
            continue;                                   /* another budget's (the second core: parts 0 / 1 apart) */
        mode = trk_vmode(t);
        uint32_t low = mode == V_POLY ? lowest_held(t) : NVOICE;
        if (soft && t == self)
            continue;
        for (i = 0; i < NVOICE; i++) {
            const voice_t *v = &t->v[i];
            uint32_t c;
            int32_t lv = 0;
            if (!v->active || v->stage == 4u)
                continue;
            if (e->oneshot) {
                if (soft)
                    continue;                           /* (an extra UNISON voice cuts no drum) */
                c = 3;                                  /* a hit: by its level now */
                lv = e->level ? e->level(t, v) : 0;
            } else if (!v->gate)
                c = 1;                                  /* released */
            else if (mode != V_POLY && i > 0)
                c = 2;                                  /* extra UNISON, or a voice left by a mode / cap change */
            else if (!soft && mode == V_POLY && i != low)
                c = 4;                                  /* held, not the bass */
            else
                continue;
            if (c < cat || (c == cat && (lv < blv || (lv == blv && v->age < (*pp)->v[best].age)))) {
                cat = c;
                best = i;
                blv = lv;
                *pp = t;
            }
        }
    }
    return best;
}

#if CF_KICK_TRACE
static void cfk_release(voice_t *v, uint32_t why, uint32_t detail, uint32_t category, uint32_t phase)
{
    if (cfk.voice == v) {
        uint32_t clock = fm1_ticks();
        uint32_t level = drum_level(&trk[DRUM_PART0], v), units = voices_busy_of(&trk[DRUM_PART0]);
        cfk.half_hook += fm1_ticks() - clock;
        cfk_end(why, detail, level, units, category, phase);
    }
}
#define CK_RELEASE(v, why, detail, cat, ticks) do { if (cfk.voice == (v)) cfk_release(v, why, detail, cat, ticks); } while (0)
#else
#define CK_RELEASE(v, why, detail, cat, ticks) ((void)0)
#endif
static uint32_t voice_kills;                            /* voices given up (budget, overload): console, hostsim */
static uint32_t voice_steals;                           /* a part's own sounding voice restarted for a new note */
static void voice_kill(voice_t *v)                      /* fade out over the next block (env_tick stage 4) */
{
    v->gate = 0;
    v->stage = 4;
    CK_RELEASE(v, CK_UNKNOWN, CFK_DETAIL(CK_OTHER, 255u, 255u), 0, 0);
    voice_kills++;
    /* Date the operation itself: an end-of-half delta can cross the capture
     * cutoff (or a one-second summary boundary) and silently omit this kill. */
    CFD_EVENT(CFD_AUDIO, CFD_VOICES, 0, 1, 0);
}

#if CF_CORE1 && CF_VLOAD
/* The static pool prices a serial chain. In a successful chord/drum job,
 * the two cores execute simultaneously. Other parts and FX remain serial.
 * Probe at most one new allocation above the last measured occupancy, and
 * keep it only while the actual mix meets the existing wall-time budget. */
static struct {
    uint32_t last_bundle, last_half_us, room_us;
    uint8_t bundled, expanded, measured_units, on_time;
} voice_pool __attribute__((section(".pool")));

static uint32_t voice_count_part(const track_t *t)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < NVOICE; i++)
        n += t->v[i].active && t->v[i].stage != 4u;
    return n;
}

static int voice_has_room(track_t *t)
{
    uint32_t busy = voices_busy_of(t), units = voice_units(t);
    if (busy + units <= VBUDGET) return 1;
    if (!voice_pool.bundled || !voice_pool.on_time || !cr_dualcore_active() ||
        !cf_c1_drum_allowed(CTL) || trk[0].engine != ENGI_VA ||
        !cf_c1.unit_ticks || !cf_c1.drum_estimate ||
        (t != &trk[0] && t != &trk[DRUM_PART0]) ||
        busy > (voice_pool.measured_units > VBUDGET ? voice_pool.measured_units : VBUDGET))
        return 0;
    /* Credit current overlap only when the previous complete mix left time
     * for more work. Charge a new drum the previous entire bundled kit;
     * its lane may be more expensive than an average hit. The prefix guard
     * below also covers changing costs and late interrupt entry. */
    if (vl_mark[0] != vl_mark_of(&trk[0]) ||
        cf_c1.estimate_mark != ((uint32_t)ENGI_VA | va_cost(&trk[0]) << 8))
        return 0;
    uint32_t extra_us = t == &trk[0] ? vl_prepare_cost[0] + vl_kernel_cost[0] : vl_drum_cost[0];
    if (!extra_us || extra_us >= voice_pool.room_us || extra_us >= VL_TARGET ||
        !voice_pool.last_half_us || voice_pool.last_half_us >= VL_TARGET - extra_us)
        return 0;
    uint32_t chord = voice_count_part(&trk[0]) + (t == &trk[0]);
    uint32_t drums = voice_count_part(&trk[DRUM_PART0]) + (t == &trk[DRUM_PART0]);
    if (chord < 2u || !drums) return 0;
    uint32_t worker = cf_c1_va_worker(chord, 1);
    uint32_t worker_units = worker * voice_units(&trk[0]) + drums * voice_units(&trk[DRUM_PART0]);
    uint32_t main_units = (chord - worker) * voice_units(&trk[0]);
    /* Only simultaneous work is discounted. Serial parts are charged in full
     * even if the newly requested voice belongs to one of those parts. */
    uint32_t overlap = main_units < worker_units ? main_units : worker_units;
    if (busy + units - overlap > VBUDGET) return 0;
    voice_pool.expanded = 1;
    return 1;
}

static void voice_budget_before_block(uint32_t elapsed, uint32_t done, uint32_t ticks_per_us)
{
    uint32_t remaining = cf_c1.last_wall_us * (HALF_FRAMES - done) / HALF_FRAMES;
    uint32_t finish = elapsed / ticks_per_us + remaining;
    voice_pool.room_us = finish < VL_TARGET ? VL_TARGET - finish : 0u;
}

static void voice_budget_after_block(uint32_t elapsed, uint32_t frames, uint32_t ticks_per_us)
{
    voice_pool.bundled = cf_c1.bundle_total != voice_pool.last_bundle;
    voice_pool.last_bundle = cf_c1.bundle_total;
    voice_pool.on_time = elapsed < VL_TARGET * ticks_per_us * frames / HALF_FRAMES;
    if (!voice_pool.expanded) return;
    uint32_t busy = voices_busy_of(&trk[DRUM_PART0]);
    if (!voice_pool.on_time || !voice_pool.bundled || !cr_dualcore_active()) {
        while (busy > VBUDGET) {
            track_t *owner = 0;
            uint32_t slot = voice_victim(&trk[DRUM_PART0], 0, &owner);
            if (slot == NVOICE) break;
            CK_RELEASE(&owner->v[slot], CK_BUDGET, CFK_DETAIL(CK_REPAY, DRUM_PART0, 255u), 0, elapsed);
            voice_kill(&owner->v[slot]);
            busy -= voice_units(owner);
        }
    }
    voice_pool.expanded = busy > VBUDGET;
    voice_pool.measured_units = voice_pool.expanded ? (uint8_t)busy : 0u;
}
#define VOICE_BUDGET_AFTER_BLOCK 1
#else
#define voice_has_room(t) (voices_busy_of(t) + voice_units(t) <= VBUDGET)
#endif

/* the budget is full: free room for a voice of part t. 0 = nothing to take (soft) */
#if CF_CORE1 && CF_VLOAD
static int fm6_tail_under_pressure(track_t *t)
{
    return !voice_has_room(t) || cf_c1.last_wall_us >= VL_HALF_US;
}
#endif
static int voice_room(track_t *t, int soft)
{
    while (!voice_has_room(t)) {
        track_t *vp = 0;
        uint32_t k = voice_victim(t, soft, &vp);
        if (k == NVOICE)
            return !soft;                               /* hard: over the budget (cannot happen: each of the
                                                         * NPART parts protects one voice at most) */
        CK_RELEASE(&vp->v[k], CK_BUDGET, CFK_DETAIL(CK_ROOM, (uint32_t)(t - trk), 255u), 0, 0);
        voice_kill(&vp->v[k]);
    }
    return 1;
}

static voice_t *voice_reuse(track_t *t, voice_t *v)
{
    if (v->stage == 4u)
        voice_room(t, 0);                               /* its budget was taken before this block */
    return v;
}

/* POLY allocation (within the engine's voice cap). DRUM: reuse its lane; other engines: the same note.
 * Else a free voice: ROTATE takes
 * the next one round-robin (release tails ring out), REUSE (or any GLIDE) takes
 * the free voice whose last pitch is closest, so poly portamento moves each
 * voice the shortest way. Steal: the oldest released voice, else the oldest
 * held one, never the lowest held note (the bass). A free voice needs room in the
 * shared budget: when the voice to give up is one of this part's, it is restarted
 * in place instead. */
/* ChoralRoot (cr_out.c sets it; 0 in Felucca and its golden renders): a part's own sounding voice is never
 * restarted in place for another note (the old note's tail cut at once and the new note starting at its level:
 * "a new note cuts the previous one's envelope", on every change of a 6-note chord). It fades out over the next
 * block (stage 4, as a voice given up for another part) and the note waits in vsq for that block: engine_block
 * starts it on the voice the fade freed, 0.7 to 1.5 ms later. A note-off meanwhile drops it. */
static uint8_t voice_fade_steal;
#define VSQ 8u
static struct {
    uint8_t note[VSQ], vel[VSQ], armed[VSQ], n;   /* armed: its fade block rendered */
#if CF_VLOAD
    /* A replacement inherits the part's existing allocation through its fade.
     * A lower next-half cap must not turn a one-for-one chord change into a
     * smaller chord merely because its old slots became temporarily silent. */
    uint8_t reserved[VSQ], admission;
#endif
} vsq[NPART];
static int vsq_push(track_t *t, uint32_t note, uint32_t vel, uint32_t reserved)
{
    uint32_t p = (uint32_t)(t - trk), i;
#if !CF_VLOAD
    (void)reserved;
#endif
    if (p >= NPART)
        return 0;
    for (i = 0; i < vsq[p].n; i++)
        if (vsq[p].note[i] == note) {
            vsq[p].vel[i] = (uint8_t)vel;
#if CF_VLOAD
            if (reserved > vsq[p].reserved[i]) vsq[p].reserved[i] = (uint8_t)reserved;
#endif
            return 1;
        }
    if (vsq[p].n >= VSQ)
        return 0;
    vsq[p].note[vsq[p].n] = (uint8_t)note;
    vsq[p].armed[vsq[p].n] = 0;
#if CF_VLOAD
    vsq[p].reserved[vsq[p].n] = (uint8_t)reserved;
#endif
    vsq[p].vel[vsq[p].n++] = (uint8_t)vel;
    return 1;
}
static void vsq_drop(track_t *t, uint32_t note)            /* note 128: all */
{
    uint32_t p = (uint32_t)(t - trk), i, k = 0;
    if (p >= NPART)
        return;
    for (i = 0; i < vsq[p].n; i++)
        if (note < 128u && vsq[p].note[i] != note) {
            vsq[p].note[k] = vsq[p].note[i];
            vsq[p].armed[k] = vsq[p].armed[i];
#if CF_VLOAD
            vsq[p].reserved[k] = vsq[p].reserved[i];
#endif
            vsq[p].vel[k++] = vsq[p].vel[i];
        }
    vsq[p].n = (uint8_t)k;
}

/* CoralFlower's tail (core.h CF_NTAIL, cf_sound.c): an outgoing sound ringing out goes first when the core is tight
 * (the owner's "Только программа", 0.5): its oldest voice fades over a block. 1: one went */
static int voice_tail_yield(void)
{
#if CF_NTAIL
    track_t *t = &trk[NTRK];
    uint32_t i, best = NVOICE;
    for (i = 0; i < NVOICE; i++)
        if (t->v[i].active && t->v[i].stage != 4u && (best == NVOICE || t->v[i].age < t->v[best].age))
            best = i;
    if (best < NVOICE) {
        voice_kill(&t->v[best]);
        return 1;
    }
#endif
    return 0;
}

#if CF_VLOAD
#if CF_CORE1
static void vl_parallel_part(const track_t *t, uint32_t ticks, uint32_t main_ticks, uint32_t wait_ticks,
                             uint32_t worker_ticks, uint32_t main_voices, uint32_t worker_voices,
                             uint32_t drum_ticks, uint32_t bundles)
{
    uint32_t p = (uint32_t)(t - trk);
    if (t->engine != ENGI_VA) return;
    if (bundles) vl_parallel[p].bundle_blocks++;
    else vl_parallel[p].plain_blocks++;
    if (!cr_dualcore_active() || (main_voices > 1u && !worker_voices && !bundles) || main_ticks + wait_ticks > ticks) {
        vl_parallel[p].invalid = 1;
        return;
    }
    /* A single voice has no dispatch cost and no measured worker throughput.
     * Keep prior split measurements; never learn a cheaper split from it. */
    if (!main_voices || (!worker_voices && !bundles)) return;
    uint32_t rendered = main_voices + worker_voices;
    if (!vl_parallel[p].observed_blocks || rendered < vl_parallel[p].min_voices)
        vl_parallel[p].min_voices = (uint8_t)rendered;
    vl_parallel[p].observed_blocks++;
    vl_parallel[p].overhead_ticks += ticks - main_ticks - wait_ticks;
    vl_parallel[p].main_ticks += main_ticks;
    vl_parallel[p].worker_ticks += worker_ticks;
    vl_parallel[p].drum_ticks += drum_ticks;
    vl_parallel[p].main_voices += (uint16_t)main_voices;
    vl_parallel[p].worker_voices += (uint16_t)worker_voices;
}
static uint16_t vl_price_update(uint32_t price, uint16_t old, int reset)
{
    if (price > 0xffffu) price = 0xffffu;
    return (uint16_t)(reset || price > old ? price : old - (old - price) / 8u);
}
#endif
/* fx.c, after a part's render: its time and the voices it rendered */
static void vl_part(const track_t *t, uint32_t ticks)
{
    uint32_t p = (uint32_t)(t - trk), i, n = 0;
    for (i = 0; i < NVOICE; i++)
        n += t->v[i].active;
    vl_ticks[p] += ticks;
    vl_vblk[p] = (uint16_t)(vl_vblk[p] + n);
}

/* audio.c, the half done: us its render time. A part's voice cost: fast up, slowly down. A VA part over its cap
 * lets its oldest released voice go */
static void vl_half(uint32_t us, uint32_t ticks_per_us)
{
    uint32_t p, i, n;
    for (p = 0; p < NSND; p++) {
        uint32_t t_us = vl_ticks[p] / ticks_per_us;
        vl_us[p] = (uint16_t)(t_us > 0xFFFFu ? 0xFFFFu : t_us);
#if CF_CORE1
        if (!vl_parallel[p].bundle_blocks) vl_drum_cost[p] = 0;
#endif
        if (vl_vblk[p] && t_us) {
            uint32_t c = t_us * (HALF_FRAMES / CTL) / vl_vblk[p], m = vl_mark_of(&trk[p]);
            c = c > 0xFFFFu ? 0xFFFFu : c ? c : 1u;
            int discard = 0;
#if CF_CORE1
            /* A half containing both bundled and serial drums has no single
             * attribution of their work. Learn from the next coherent half. */
            if (vl_parallel[p].bundle_blocks && vl_parallel[p].plain_blocks)
                vl_parallel[p].invalid = 1;
            /* An end-of-half mode change must not label earlier cheap split
             * samples as serial timing. A refused post after successful split
             * blocks is mixed too. Learn again from the next coherent half. */
            discard = ((vl_parallel[p].worker_voices || vl_parallel[p].bundle_blocks) && !cr_dualcore_active()) ||
                (vl_cost[p] && ((vl_mark[p] ^ m) & 0x8000u)) ||
                (vl_parallel[p].invalid && (vl_parallel[p].worker_voices || vl_parallel[p].bundle_blocks));
#endif
            if (discard)
                vl_cost[p] = 0;
            else if (vl_mark[p] != m || c > vl_cost[p])
                vl_cost[p] = (uint16_t)c;
            else
                vl_cost[p] = (uint16_t)(vl_cost[p] - (vl_cost[p] - c) / 8u);
#if CF_CORE1
            if (discard || vl_mark[p] != m || vl_parallel[p].invalid || !cr_dualcore_active()) {
                vl_prepare_cost[p] = vl_kernel_cost[p] = vl_drum_cost[p] = 0;
            }
            if (!discard && !vl_parallel[p].invalid && vl_parallel[p].main_voices &&
                (vl_parallel[p].worker_voices || vl_parallel[p].bundle_blocks)) {
                uint32_t mv = vl_parallel[p].main_voices, wv = vl_parallel[p].worker_voices;
                uint32_t blocks = HALF_FRAMES / CTL;
                uint32_t denom = (mv + wv) * ticks_per_us;
                uint32_t prep = (vl_parallel[p].overhead_ticks * blocks + denom - 1u) / denom;
                denom = mv * ticks_per_us;
                uint32_t main = (vl_parallel[p].main_ticks * blocks + denom - 1u) / denom;
                denom = wv * ticks_per_us;
                uint32_t worker = wv ? (vl_parallel[p].worker_ticks * blocks + denom - 1u) / denom : 0;
                int reset = !vl_kernel_cost[p];
                vl_prepare_cost[p] = vl_price_update(prep, vl_prepare_cost[p], reset);
                vl_kernel_cost[p] = vl_price_update(main > worker ? main : worker, vl_kernel_cost[p], reset);
                uint32_t drums = (vl_parallel[p].drum_ticks + ticks_per_us - 1u) / ticks_per_us;
                vl_drum_cost[p] = vl_price_update(drums, vl_drum_cost[p], reset);
            }
#endif
            vl_mark[p] = (uint16_t)m;
        }
        vl_ticks[p] = 0;
        vl_vblk[p] = 0;
#if CF_CORE1
        vl_parallel[p].overhead_ticks = vl_parallel[p].main_ticks = vl_parallel[p].worker_ticks = vl_parallel[p].drum_ticks = 0;
        vl_parallel[p].main_voices = vl_parallel[p].worker_voices = vl_parallel[p].invalid = 0;
        vl_parallel[p].bundle_blocks = vl_parallel[p].plain_blocks = 0;
#endif
    }
    vl_all = (uint16_t)(us > 0xFFFFu ? 0xFFFFu : us);
    vl_aside = (uint16_t)(vl_aside_ticks / ticks_per_us > 0xFFFFu ? 0xFFFFu : vl_aside_ticks / ticks_per_us);
    vl_aside_ticks = 0;
    for (p = 0; p < NPART; p++) {
        track_t *t = &trk[p];
        voice_t *old = 0;
        if (t->engine != ENGI_VA)
            continue;
        for (i = n = 0; i < NVOICE; i++) {
            voice_t *v = &t->v[i];
            if (!v->active || v->stage == 4u)
                continue;
            n++;
            if (!v->gate && (!old || v->age < old->age))
                old = v;
        }
#if CF_CORE1
        /* A forecast is needed before adding a voice. This many existing
         * voices have already rendered every block within the wall budget. */
        int measured = vl_parallel[p].observed_blocks == HALF_FRAMES / CTL &&
            n <= vl_parallel[p].min_voices && cf_c1.last_wall_us && cf_c1.last_wall_us < VL_TARGET;
#ifdef VOICE_BUDGET_AFTER_BLOCK
        measured = measured && voice_pool.last_half_us < VL_TARGET;
#endif
        if (measured) continue;
#endif
        if (old && n > vl_cap(t))
            voice_kill(old);
    }
#if CF_CORE1
    for (p = 0; p < NSND; p++) vl_parallel[p].observed_blocks = 0;
#endif
}

/* the held voice a fifth above the chord's lowest note (its fifth), not fading; NVOICE: none. The lowest of the held
 * notes, `note` (one coming, 128: none) and the part's notes waiting for a fade (vsq): a chord change brings its
 * bass a block late at times */
static uint32_t vl_fifth(const track_t *t, uint32_t np, uint32_t note)
{
    uint32_t i, p = (uint32_t)(t - trk), low = note;
    for (i = 0; i < np; i++)
        if (t->v[i].gate && t->v[i].stage != 4u && t->v[i].note < low)
            low = t->v[i].note;
    for (i = 0; p < NPART && i < vsq[p].n; i++)
        if (vsq[p].note[i] < low)
            low = vsq[p].note[i];
    for (i = 0; low < 128u && i < np; i++)
        if (t->v[i].gate && t->v[i].stage != 4u && t->v[i].note > low && (t->v[i].note - low) % 12u == 7u)
            return i;
    return NVOICE;
}

/* Overload follows the shared budget's musical priorities: a release, an
 * extra unison voice, then a one-shot, before a held melodic pitch. The old
 * guard tried a chord's fifth before either extra unison or drums. A drum's
 * logical gate can stay high until its own envelope finishes; it is not a
 * held key, and its generic ADSR is not a measure of its remaining level. */
static voice_t *voice_shed_victim(uint32_t *part, uint32_t *slot, uint32_t *reason)
{
    voice_t *best = 0;
    uint32_t best_cat = 5u;
    int32_t best_level = 0;
    for (uint32_t p = 0; p < NPART; p++) {
        track_t *t = &trk[p];
        const engine_t *e = ENGINES[t->engine];
        uint32_t mode = trk_vmode(t), low = lowest_held(t);
        uint32_t fifth = mode == V_POLY && !e->oneshot ? vl_fifth(t, NVOICE, 128u) : NVOICE;
        for (uint32_t i = 0; i < NVOICE; i++) {
            voice_t *v = &t->v[i];
            uint32_t cat, why;
            int32_t level = 0;
            if (!v->active || v->stage == 4u) continue;
            if (!v->gate && !e->oneshot) {
                cat = 0; why = 1;
                level = e->level ? e->level(t, v) : v->env;
            } else if (!e->oneshot && mode != V_POLY && i > 0u) {
                cat = 1; why = 4;
            } else if (e->oneshot) {
                cat = 2; why = 5;
                level = e->level ? e->level(t, v) : 0;
            } else if (mode == V_POLY && i != low) {
                cat = i == fifth ? 3u : 4u;
                why = i == fifth ? 2u : 3u;
            } else continue;
            if (!best || cat < best_cat || (cat == best_cat &&
                (level < best_level || (level == best_level && v->age < best->age)))) {
                best = v; best_cat = cat; best_level = level;
                *part = p; *slot = i; *reason = why;
            }
        }
    }
    return best;
}
#endif

static voice_t *voice_alloc(track_t *t, uint32_t note, uint32_t vel)
{
    const engine_t *e = ENGINES[t->engine];
    uint32_t i, limit = trk_nvoice(t), np = limit;
#if CF_VLOAD
    /* A measured admission limit is a count, not a prefix of physical slots.
     * The limit can fall after round-robin put held notes in higher slots. Always
     * find/retrigger those notes; otherwise one chord acquires duplicate tails
     * and a new note can exceed the limit without stealing an existing voice. */
    if (t->engine == ENGI_VA) {
        uint32_t part = (uint32_t)(t - trk);
        np = VA_POLY;
        if (part < NPART && vsq[part].admission > limit)
            limit = vsq[part].admission < np ? vsq[part].admission : np;
    }
#endif
    uint32_t best = np, low = np, nfree = 0, used = 0;
    int32_t bd = 0x7FFFFFFF;
    if (voice_tight)
        voice_tail_yield();                             /* (a new note on a tight core: the tail's oldest goes) */
#ifdef VOICE_NEW_NOTE
    VOICE_NEW_NOTE();                                   /* (CoralFlower: the power-on sound gives way, cf_fx.c) */
#endif
    if (voice_fade_steal) {                             /* already waiting for a fade: its velocity, once */
        uint32_t p = (uint32_t)(t - trk);
        for (i = 0; p < NPART && i < vsq[p].n; i++)
            if (vsq[p].note[i] == note) {
                vsq[p].vel[i] = (uint8_t)vel;
                return 0;
            }
    }
    if (e->alloc) {                                     /* the engine's own choice (FM6: Dexed's; Melodee's voice
                                                         * model): a voice it takes while sounding is its own steal,
                                                         * restarted in place as Dexed does (FM6 keeps no KEY SYNC
                                                         * on it: no click), not ChoralRoot's fade-and-defer */
        voice_t *v = &t->v[e->alloc(t, note) % np];
        if (!v->active || v->stage == 4u)
            voice_room(t, 0);
        return v;
    }
    if (t->engine == ENGI_DRUM) {
        voice_t *v = drum_reuse(t, note);
        if (v)
            return voice_reuse(t, v);
    }
    for (i = 0; i < np; i++) {
        if (t->v[i].active && t->v[i].note == note) {
            /* ChoralRoot: a sampled engine restarts its sample on a retrigger (a step at the voice's level): the
             * sounding voice fades over a block, the note starts fresh after it (vsq) */
            if (voice_fade_steal && ENGINES[t->engine]->sampled && t->v[i].env_out && t->v[i].stage != 4u &&
                vsq_push(t, note, vel, 0)) {
                voice_kill(&t->v[i]);
                return 0;
            }
            return voice_reuse(t, &t->v[i]);
        }
        nfree += !t->v[i].active;
        used += t->v[i].active;
    }
    if (used >= limit) nfree = 0;
    while (nfree && !voice_has_room(t)) {
        track_t *vp = 0;
        uint32_t k = voice_victim(t, 0, &vp);
        if (k < np && vp == t && (!voice_fade_steal || !t->v[k].env_out)) {
            CK_RELEASE(&t->v[k], CK_BUDGET, CFK_DETAIL(CK_ALLOC, (uint32_t)(t-trk), note), 0, 0);
            voice_steals++;
            CFD_EVENT(CFD_AUDIO, CFD_VOICES, 0, 0, 1);
            return &t->v[k];                            /* our own: restart it in place (no click) */
        }
        if (k >= NVOICE)
            break;
        CK_RELEASE(&vp->v[k], CK_BUDGET, CFK_DETAIL(CK_ALLOC, (uint32_t)(t - trk), note), 0, 0);
        voice_kill(&vp->v[k]);
    }
    if (voice_tight)                                     /* (tight: a released voice first, the steal below) */
        for (i = 0; i < np && best == np; i++)
            if (t->v[i].active && !t->v[i].gate && t->v[i].stage != 4u)
                goto steal;
    if (nfree && (t->p[P_ALLOC] || TRK_GLIDE(t))) {
        for (i = 0; i < np; i++) {
            int32_t d = t->v[i].pitch_cur - (int32_t)note * 16;
            if (t->v[i].active)
                continue;
            d = d < 0 ? -d : d;
            if (!t->v[i].pitch_cur)
                d = 0x7FFFFFF0;                          /* never played: last choice */
            if (d < bd) {
                bd = d;
                best = i;
            }
        }
    } else if (nfree) {
        for (i = 0; i < np && best == np; i++) {
            uint32_t k = (t->rr + i) % np;
            if (!t->v[k].active)
                best = k;
        }
        t->rr = (uint8_t)((best == np ? t->rr : best) + 1u) % np;
    }
    if (best < np)
        return &t->v[best];
steal:
    for (i = 0; i < np; i++)                             /* the lowest held note is protected */
        if (t->v[i].gate && (low == np || t->v[i].note < t->v[low].note))
            low = i;
    for (i = 0; i < np; i++)                             /* oldest released (not one fading out for another part) */
        if (t->v[i].active && !t->v[i].gate && t->v[i].stage != 4u && (best == np || t->v[i].age < t->v[best].age))
            best = i;
#if CF_VLOAD
    if (best == np && (i = vl_fifth(t, np, note)) < np)   /* (CoralFlower: a chord gives up its fifth first) */
        best = i;
#endif
    if (best == np)
        for (i = 0; i < np; i++)                         /* oldest held, not the bass */
            if (t->v[i].active && t->v[i].gate && i != low && t->v[i].stage != 4u &&
                (best == np || t->v[i].age < t->v[best].age))
                best = i;
    voice_steals++;
    CFD_EVENT(CFD_AUDIO, CFD_VOICES, 0, 0, 1);
    if (voice_fade_steal && !(best < np && !t->v[best].env_out) && vsq_push(t, note, vel, used)) {   /* fade it, the note
                                                         * next block (vsq); one not rendered yet (silent): in place */
        if (best < np) {
            CK_RELEASE(&t->v[best], CK_REPLACED, CFK_DETAIL(CK_STEAL, (uint32_t)(t - trk), note), 0, 0);
            voice_kill(&t->v[best]);
        }
        return 0;
    }
    return voice_reuse(t, &t->v[best == np ? 0 : best]);
}

/* glide: RATE = a fixed speed, TIME = the same time for any interval */
static void glide_set(track_t *t, voice_t *v, int glide)
{
    if (!glide || !v->pitch_cur) {
        v->pitch_cur = v->pitch16;
        v->gstep = 0;
        return;
    }
    if (t->p[P_GLMODE]) {
        int32_t d = v->pitch16 - v->pitch_cur, ticks = 1 + t->p[P_GLIDE] * t->p[P_GLIDE] / 8;
        d = d < 0 ? -d : d;
        v->gstep = d * 256 / ticks > 0 ? d * 256 / ticks : 1;   /* (Q8: core.h) */
        v->gacc = 0;
    } else {
        v->gstep = 0;
    }
}

static void voice_start(track_t *t, voice_t *v, uint32_t note, uint32_t vel, int glide)
{
    const engine_t *e = ENGINES[t->engine];
    int sounding = v->active && v->stage != 0;
    uint32_t ph0 = v->ph[0], ph1 = v->ph[1], ph2 = v->ph[2];
    int32_t s0 = v->s[0], s1 = v->s[1], s4 = v->s[4], s5 = v->s[5], s6 = v->s[6], s7 = v->s[7];
    uint32_t keep = e->keep;
    voice_was = (uint8_t)(!v->active ? 0u : v->gate ? 2u : 1u);
    v->note = (uint8_t)note;
    v->vel = (uint8_t)vel;
    v->gate = 1;
    v->active = 1;
    v->stage = 1;
    v->age = ++vage;
    v->pitch16 = (int32_t)note * 16;
    v->mvel = t->m_vel;                                 /* mod.c: the note's VEL and RAND */
    v->mrnd = t->m_rnd;
    t->m_vi = (uint8_t)(v - t->v);
    glide_set(t, v, glide);
    if (!sounding) {
        v->env = 0;
        v->env_out = 0;
    }                                                   /* sounding: the attack starts from the current level */
    e->note_on(t, v);
    if (sounding && !e->sampled) {                     /* retrigger / steal: keep phases and filter */
        v->ph[0] = ph0;                                 /* states (resetting them clicks) */
        v->ph[1] = ph1;
        v->ph[2] = ph2;
        if (keep & 0x01u)                               /* engine_t.keep: the slots the engines use */
            v->s[0] = s0;
        if (keep & 0x02u)
            v->s[1] = s1;
        if (keep & 0x10u)
            v->s[4] = s4;
        if (keep & 0x20u)
            v->s[5] = s5;
        if (keep & 0x40u)
            v->s[6] = s6;
        if (keep & 0x80u)
            v->s[7] = s7;
    }
}

/* MONO / LEGATO / UNISON: one note on one voice (NPOLY for UNISON, or the
 * engine's voice cap, spread by DETUNE over the same width) */
static void mono_play(track_t *t, uint32_t note, uint32_t vel, int retrig, int glide)
{
    uint32_t mode = (uint32_t)t->p[P_VOICE], nv = mode == V_UNISON ? trk_nvoice(t) : 1u, i;
    for (i = 0; i < nv; i++) {
        voice_t *v = &t->v[i];
        int32_t k = 2 * (int32_t)i - (int32_t)(nv - 1u);   /* -7 .. 7 */
        if (nv > 1u && nv != NPOLY)
            k = k * (NPOLY - 1) / (int32_t)(nv - 1u);       /* other counts: the outer ones as wide */
        v->fine = nv > 1u ? k * t->p[P_DETUNE] * 56 / 889 : 0;   /* up to ~±40 cents */
        if (retrig || !v->active || !v->gate) {
            if ((!v->active || v->stage == 4u) && !voice_room(t, i > 0))
                continue;                                   /* no room for this extra UNISON voice */
            /* level: about the same sum for 8 or 4 voices at random phases */
            voice_start(t, v, note, nv >= NPOLY ? vel * 36u / 100u : nv > 1u ? vel / 2u : vel, glide);
            if (nv > 1u && i && !ENGINES[t->engine]->sampled) {   /* random start phases: */
                static uint32_t seed = 0x1234567u;          /* in phase they stack, evenly spread they cancel */
                seed = seed * 1664525u + 1013904223u;
                v->ph[0] += seed;
            }
        } else {                                            /* legato: new pitch, same envelope */
            v->note = (uint8_t)note;
            v->pitch16 = (int32_t)note * 16;
            v->mvel = t->m_vel;
            v->mrnd = t->m_rnd;
            if (vel > v->vel && nv == 1u)
                v->vel = (uint8_t)vel;
            glide_set(t, v, glide);
            if (ENGINES[t->engine]->legato)
                ENGINES[t->engine]->legato(t, v);
        }
    }
    t->mono_note = (uint8_t)note;
}

/* the note the mono stack asks for (PRIO: LAST / LOW / HIGH), 0 = none */
static uint32_t mono_pick(const track_t *t)
{
    uint32_t i, n;
    if (!t->nmono)
        return 0;
    n = t->mono_stack[t->nmono - 1u];
    for (i = 0; i < t->nmono; i++) {
        if (t->p[P_PRIO] == 1 && t->mono_stack[i] < n)
            n = t->mono_stack[i];
        if (t->p[P_PRIO] == 2 && t->mono_stack[i] > n)
            n = t->mono_stack[i];
    }
    return n;
}

static void mono_remove(track_t *t, uint32_t note)
{
    uint32_t j, k = 0;
    for (j = 0; j < t->nmono; j++)
        if (t->mono_stack[j] != note)
            t->mono_stack[k++] = t->mono_stack[j];
    t->nmono = (uint8_t)k;
}

static void trk_note_on(track_t *t, uint32_t note, uint32_t vel)
{
    uint32_t any = 0, i, mode = trk_vmode(t);
    if (t->p[P_MUTE]) {
#if CF_KICK_TRACE
        if (cfk.state == 1u && t == &trk[DRUM_PART0] && note == cfk.target)
            cfk_new(0, 255, CK_REFUSED, CFK_DETAIL(CK_MUTED, DRUM_PART0, note));
#endif
        return;
    }
    if (t->xf_on || t->eng_req != t->engine) {          /* engine switch under way: after the fade */
        for (i = 0; i < t->xp_n && t->xp_note[i] != note; i++)
            ;
#if CF_KICK_TRACE
        if (i == TRK_XPN && t == &trk[DRUM_PART0] && cfk.state == 1u &&
            t->xp_note[TRK_XPN - 1u] == cfk.target && note != cfk.target)
            cfk_cancel();
#endif
        if (i == t->xp_n && t->xp_n < TRK_XPN)
            t->xp_n++;
        i = i < t->xp_n ? i : t->xp_n - 1u;             /* (full: the last one is replaced) */
        t->xp_note[i] = (uint8_t)note;
        t->xp_vel[i] = (uint8_t)vel;
        return;
    }
    mod_note(t, note, vel);                             /* the matrix's VEL / KEY / RAND */
    for (i = 0; i < NVOICE; i++)
        any |= t->v[i].gate;
    if (!any) {                                        /* fresh phrase: LFO retrigger and fade */
        t->lfo_ph = (uint32_t)t->p[P_LPHASE] << 25;
        t->lfo_fade = 0;
    }
    if (mode == V_POLY) {
        voice_t *v = voice_alloc(t, note, vel);
        t->nmono = 0;                                   /* no stale mono stack after a mode change */
        t->mono_note = 0;
        if (!v)
            return;                                     /* (voice_fade_steal: it starts next block) */
        v->fine = 0;
        voice_start(t, v, note, vel, TRK_GLIDE(t) != 0 && !ENGINES[t->engine]->oneshot);
        return;
    }
    {
        uint32_t sounding = t->mono_note && t->v[0].active && t->v[0].gate, want;
        mono_remove(t, note);
        if (t->nmono >= NVOICE)
            mono_remove(t, t->mono_stack[0]);
        t->mono_stack[t->nmono++] = (uint8_t)note;
        if (ENGINES[t->engine]->mono_key)
            ENGINES[t->engine]->mono_key(t, note);
        want = mono_pick(t);
        if (sounding && want == t->mono_note)
            return;                                     /* LOW / HIGH priority: this key does not win */
        if (mode == V_MONO)                             /* MONO: always retrigger, glide when GLIDE is set */
            mono_play(t, want, vel, 1, TRK_GLIDE(t) != 0 || t->slide_glide);
        else                                            /* LEGATO / UNISON: glide only between held notes */
            mono_play(t, want, vel, !sounding, sounding && (TRK_GLIDE(t) != 0 || t->slide_glide));
    }
}

static void trk_note_off(track_t *t, uint32_t note)
{
    uint32_t i, k = 0, mode = trk_vmode(t);
    for (i = 0; i < t->xp_n; i++)                       /* not sounding yet (engine switch): forget it */
        if (t->xp_note[i] != note) {
            t->xp_note[k] = t->xp_note[i];
            t->xp_vel[k++] = t->xp_vel[i];
        }
    t->xp_n = (uint8_t)k;
#if CF_KICK_TRACE
    if (t == &trk[DRUM_PART0] && cfk.state == 1u && note == cfk.target) cfk_cancel();
#endif
    vsq_drop(t, note);                                 /* waiting for a stolen voice's fade: forget it */
    mono_remove(t, note);                              /* a mode change must not retain a released key */
    if (mode != V_POLY) {
        uint32_t nv = mode == V_UNISON ? trk_nvoice(t) : 1u;
        if (t->mono_note == note) {
            uint32_t next = mono_pick(t);
            if (next) {                                 /* fall back to a held note, legato */
                mono_play(t, next, t->v[0].vel, 0, TRK_GLIDE(t) != 0);
            } else {
                for (i = 0; i < nv; i++)
                    if (t->v[i].gate) {
                        t->v[i].gate = 0;
                        t->v[i].stage = 3;
                    }
                t->mono_note = 0;
            }
        }
    }
    for (i = 0; i < NVOICE; i++)                        /* a fallback above already has its new pitch */
        if (t->v[i].note == note && t->v[i].gate) {
            t->v[i].gate = 0;
            t->v[i].stage = 3;
        }
}

/* CoralFlower's chord glide (cf_play.c): voices move between the notes of two chords instead of restarting.
 * trk_voice_of: the held voice that plays `note` (the newest), 0 when none.
 * trk_retune: that voice becomes note `to` without a new attack, its pitch gliding there over `ticks` control blocks
 * (0: at once). An engine with its own pitch path (FM6) glides it there itself (engine_t.glide), and the voice's
 * pitch goes there at once: both gliding, an FM chord change started twice the interval away and was heard ~250 ms
 * at a Glide of 150 (the owner, 2026-10-18).
 * trk_note_on_from: note `to` starts as usual, its pitch gliding from `from` over `ticks` blocks (a chord that grows:
 * the new voice comes out of a note of the old chord). */
static void glide_ticks(voice_t *v, uint32_t ticks)
{
    int32_t d = v->pitch16 - v->pitch_cur;
    if (!ticks || !d) {
        v->pitch_cur = v->pitch16;
        v->gstep = 0;
        return;
    }
    d = d < 0 ? -d : d;
    v->gstep = d * 256 / (int32_t)ticks > 0 ? d * 256 / (int32_t)ticks : 1;   /* (Q8: core.h) */
    v->gacc = 0;
}
static voice_t *trk_voice_of(track_t *t, uint32_t note)
{
    uint32_t i, best = NVOICE;
    for (i = 0; i < NVOICE; i++)
        if (t->v[i].active && t->v[i].gate && t->v[i].note == note && (best == NVOICE || t->v[i].age > t->v[best].age))
            best = i;
    return best == NVOICE ? 0 : &t->v[best];
}
static void trk_retune(track_t *t, voice_t *v, uint32_t to, uint32_t ticks)
{
    const engine_t *e = ENGINES[t->engine];
    if (!v->pitch_cur)
        v->pitch_cur = v->pitch16;
    v->note = (uint8_t)to;
    v->pitch16 = (int32_t)to * 16;
    glide_ticks(v, e->glide ? 0u : ticks);
    if (e->glide)
        e->glide(t, v, 0xFFu, ticks);
}
static void trk_note_on_from(track_t *t, uint32_t to, uint32_t vel, uint32_t from, uint32_t ticks)
{
    uint32_t before = vage, i;
    const engine_t *e;
    trk_note_on(t, to, vel);
    e = ENGINES[t->engine];
    for (i = 0; i < NVOICE; i++)
        if (t->v[i].active && t->v[i].gate && t->v[i].note == to && t->v[i].age > before) {
            t->v[i].pitch_cur = (int32_t)from * 16;
            glide_ticks(&t->v[i], e->glide ? 0u : ticks);
            if (e->glide)
                e->glide(t, &t->v[i], from, ticks);
        }
}

static void trk_all_off(track_t *t)
{
    const engine_t *e = ENGINES[t->engine];
    uint32_t i;
    for (i = 0; i < NVOICE; i++) {
        t->v[i].gate = 0;
        t->v[i].stage = t->v[i].active ? 3 : 0;
        if (t->v[i].active && e->endless && e->endless(t, &t->v[i]))
            t->v[i].stage = 4;                          /* a release that never ends (QUAD's REL INF): this
                                                         * block fades it (env_tick stage 4, as voice_kill) */
    }
    t->nmono = 0;
    t->mono_note = 0;
    t->xp_n = 0;
#if CF_KICK_TRACE
    if (t == &trk[DRUM_PART0] && cfk.state == 1u) cfk_cancel();
#endif
    vsq_drop(t, 128u);
}

/* engine switch, at each block start (events_block), before any note of the block. The UI writes
 * eng_req and the new engine's P_E0..P_E7 together (IRQ off). The part's sounding voices (released by
 * the preset change) then fade out over XF_BLOCKS blocks on the old engine, rendered with its own
 * parameters (pe_old: an engine never reads another engine's values, which index its tables); only
 * then the engine switches and the notes that came during the fade start on it. A part with nothing
 * sounding switches at once. */
#define XF_BLOCKS 4u                                    /* 4 x 32 samples: 2.9 ms */
static void engine_block(track_t *t)
{
    uint32_t i, any = 0;
    if (t->xf_on || t->eng_req != t->engine) {
        if (!t->xf_on) {
            for (i = 0; i < NVOICE; i++)
                any |= t->v[i].active;
            if (any) {
                t->xf_on = 1;
                t->xf = XF_BLOCKS;
                return;
            }
        } else if (t->xf) {
            return;                                     /* still fading (track_render counts down) */
        }
        for (i = 0; i < NVOICE; i++) {                  /* faded to 0: gone */
            voice_t *v = &t->v[i];
            CK_RELEASE(v, CK_STOP, CFK_DETAIL(CK_PATCH, (uint32_t)(t - trk), 255u), 0, 0);
            v->active = v->gate = 0;
            v->stage = 0;
            v->env = v->env_out = 0;
        }
        if (t->engine != eng_idx(t->eng_req))           /* another engine: its state as at power-on */
            eng_state_clear((uint32_t)(t - trk));
        t->engine = eng_idx(t->eng_req);
        t->xf_on = 0;
        t->nmono = 0;
        t->mono_note = 0;
        {
            uint32_t n = t->xp_n;
            t->xp_n = 0;
            for (i = 0; i < n; i++)
                trk_note_on(t, t->xp_note[i], t->xp_vel[i]);
        }
    }
    for (i = 0; i < 8u; i++)                            /* the engine's own values, for a later fade */
        t->pe_old[i] = t->p[P_E0 + i];
    {   /* notes that waited one rendered block for a stolen voice's fade (voice_alloc, vsq): the armed ones start
         * (a voice still missing: it fades another and waits again), the others are armed for the next block */
        uint32_t p = (uint32_t)(t - trk);
        if (p < NPART && vsq[p].n) {
            uint8_t nn[VSQ], vv[VSQ];
#if CF_VLOAD
            uint8_t reservation[VSQ];
#endif
            uint32_t n = 0, k = 0;
            for (i = 0; i < vsq[p].n; i++) {
                if (vsq[p].armed[i]) {
                    nn[n] = vsq[p].note[i];
#if CF_VLOAD
                    reservation[n] = vsq[p].reserved[i];
#endif
                    vv[n++] = vsq[p].vel[i];
                } else {
                    vsq[p].note[k] = vsq[p].note[i];
                    vsq[p].vel[k] = vsq[p].vel[i];
#if CF_VLOAD
                    vsq[p].reserved[k] = vsq[p].reserved[i];
#endif
                    vsq[p].armed[k++] = 1;
                }
            }
            vsq[p].n = (uint8_t)k;
            for (i = 0; i < n; i++) {
#if CF_VLOAD
                vsq[p].admission = reservation[i];
#endif
                trk_note_on(t, nn[i], vv[i]);
#if CF_VLOAD
                vsq[p].admission = 0;
#endif
            }
        }
    }
}

/* one control tick (CTL samples) of the amplitude envelope; returns Q15 */
static int32_t env_tick(track_t *t, voice_t *v)
{
    const int16_t *p = t->p;
    int32_t sus = (int32_t)p[P_SUS] << 17;              /* Q24 */
    switch (v->stage) {
    case 1:
        v->env += (int32_t)ENV_LIN[p[P_ATK] & 127];
        if (v->env >= (1 << 24)) {
            v->env = 1 << 24;
            v->stage = 2;
        }
        break;
    case 2:
        v->env += mulq16(sus - v->env, ENV_EXP[p[P_DEC] & 127]);
        break;
    case 3:
        v->env -= mulq16(v->env, ENV_EXP[p[P_REL] & 127]);
        if (v->env < (1 << 12)) {
            v->env = 0;
            v->stage = 0;
            v->active = 0;
        }
        break;
    case 4:                                             /* given up for another part: this block fades it */
        v->env = 0;
        v->stage = 0;
        v->active = 0;
        break;
    default:
        v->env = 0;
        break;
    }
    return v->env >> 9;
}

/* render one block of a part into out (cleared here); returns the voices rendered. An engine with render2 (VA)
 * also renders a stereo side into part_side: part_side_on = 1 when a voice added to it (fx.c mix_part plays the
 * part as mid - side / mid + side), else the part is mono as before */
/* Channel bend is live performance state, outside projects/presets. Q8 semitones. */
static int32_t midi_bend_q8[NSND], midi_bend_target[NSND];
static int32_t part_side[CTL];
static uint8_t part_side_on;
/* side / side_on: the part's stereo side (part_side, or core 1's own: fx.c); lfo_pre: 0 = tick the LFO here, else the
 * caller ticked it (before the hand-off to core 1, so the shared generator's draws keep one core's order: cr_cpu1.h)
 * and this is the value it had before, the one the block renders with */
static uint32_t track_render_block(track_t *t, int32_t *out, int32_t *side, uint8_t *side_on, uint32_t n,
                                   const int32_t *lfo_pre, int engine_prepared)
{
    const engine_t *e = ENGINES[t->engine];
    const int16_t *p = t->p;
    uint32_t i;
    int32_t lfo = lfo_pre ? *lfo_pre : mulq15(t->lfo_val, t->lfo_fade);
    /* TUNE and the bend are worked out for the first voice that sounds (pitch_set: a silent part has no use for
     * them), and only when they are not 0, where their divides give 0 */
    int32_t tune = 0, tune_fine = 0, bend, bend16 = 0, bend_fine = 0, pitch_set = 0;
    uint32_t ti = (uint32_t)(t - trk);
    if (ENGINES[eng_idx(t->eng_req)] == &ENG_DRUM) {
        midi_bend_q8[ti] = midi_bend_target[ti] = 0;
    } else {
        int32_t d = midi_bend_target[ti] - midi_bend_q8[ti];
        /* ~6 ms smoothing, with an exact landing (no permanent small offset). */
        midi_bend_q8[ti] += d > 0 ? (d < 4 ? d : (d + 3) / 4) : (d > -4 ? d : (d - 3) / 4);
    }
    bend = midi_bend_q8[ti];
    uint32_t nr = 0, fade = t->xf_on && t->xf;
#if CF_CORE1
    int parallel = !cf_c1.inflight && !cr_c1_split && cr_dualcore_active() && (e == &ENG_FM6 || e == &ENG_VA);
    if (parallel) { cf_c1.t = t; cf_c1.count = 0; cf_c1.frames = n; }
#endif
    int16_t pe_new[8];
    for (i = 0; i < n; i++)
        out[i] = 0;
    *side_on = 0;
    if (e->render2)
        for (i = 0; i < n; i++)
            side[i] = 0;
    if (fade)                                           /* engine switch: the old engine, its own values */
        for (i = 0; i < 8u; i++) {
            pe_new[i] = t->p[P_E0 + i];
            t->p[P_E0 + i] = t->pe_old[i];
        }
    if (!lfo_pre)
        track_lfo_tick(t);
    if (!engine_prepared && e->block)                   /* the engine's per-part work (WHEEL: bars, rotor) */
        e->block(t);
    for (i = 0; i < NVOICE; i++) {
        voice_t *v = &t->v[i];
        vmod_t m;
        int32_t env, pitch;
        if (!v->active)
            continue;
        if (!pitch_set) {
            int32_t g = song.g[G_TUNE];
            pitch_set = 1;
            if (g) {    /* TUNE in cents: whole 1/16 semitones in the pitch, the rest as a fine factor (no dead zone) */
                tune = g >= 0 ? g * 16 / 100 : -((-g * 16 + 99) / 100);
                tune_fine = (g * 16 - tune * 100) * 2367 / 16000;   /* rest, in 1/4096 (1 ct = 2.367) */
            }
            if (bend) {
                bend16 = bend >= 0 ? bend / 16 : -((-bend + 15) / 16);
                bend_fine = (bend - bend16 * 16) * 2367 / 2560;
            }
        }
        {
            env = env_tick(t, v);
            if (e->ownenv && v->active) {               /* the engine's envelopes (FM6): they end the voice */
                int dn = e->done(t, v);
                if (dn && !e->alloc) {                  /* (Felucca's, bit for bit: the other engines) */
                    v->active = v->gate = 0;
                    v->stage = 0;
                    v->env = v->env_out = 0;
                    continue;
                } else if (dn) {                        /* FM6 (Melodee's): its last block, faded out (the engine's
                                                         * state goes on one more block, as Dexed's) */
                    v->active = v->gate = 0;
                    v->stage = 0;
                    v->env = 0;
                    env = 0;
                } else {
                    v->env = 1 << 24;                   /* (the ADSR's release never ends it) */
                    env = 32767;
                }
            }
            if (e->amp)                                 /* the engine's own amplitude curve */
                env = e->amp(t, v, env);
            m.envq15 = e->ownenv ? 0 : env;
            m.amp1 = e->ownenv ? env : mulq15(env, v->vel * 258);
            if (p[P_LD_AMP])
                m.amp1 = mulq15(m.amp1, 32767 - mulq15((lfo + 32768) >> 1, p[P_LD_AMP] * 258));
            if (fade)                                   /* linear to 0 over the fade */
                m.amp1 = m.amp1 * (int32_t)(t->xf - 1u) / (int32_t)XF_BLOCKS;
            m.amp0 = v->env_out;
            v->env_out = m.amp1;
        }
        if (v->pitch_cur != v->pitch16) {               /* glide */
            int32_t d = v->pitch16 - v->pitch_cur;
            int32_t st = (int32_t)(ENV_LIN[(p[P_GLIDE] ? p[P_GLIDE] : 40) & 127] >> 14);   /* slide: ~45 ms */
            st = v->gstep ? v->gstep : (st < 1 ? 1 : st) * 256;
            v->gacc += st;                              /* Q8: whole 1/16 st steps move, the fraction waits */
            st = v->gacc >> 8;
            v->gacc &= 255;
            v->pitch_cur += d > 0 ? (d < st ? d : st) : (-d < st ? d : -st);
            if (v->pitch_cur == v->pitch16)
                v->gacc = 0;
        }
        if (!env && !m.amp0 && v->stage == 2 && !e->sampled)
            continue;                                   /* held at a silent sustain (SUS 0): nothing to render */
        pitch = v->pitch_cur + tune + bend16 + ((lfo * p[P_LD_PIT] * 3) >> 15) + ((m.envq15 * p[P_ED_PIT] * 3) >> 15);
        m.pitch16 = clamp(pitch, 0, 2047);
        m.inc = pitch_inc(m.pitch16);
        m.fine = v->fine + tune_fine + bend_fine;
        if (v->fine + tune_fine + bend_fine)             /* residual below 1/16 semitone */
            m.inc += (uint32_t)((int32_t)(m.inc >> 12) * (v->fine + tune_fine + bend_fine));
        m.cutoff = ((lfo * p[P_LD_FLT]) >> 7) + ((m.envq15 * p[P_ED_FLT]) >> 7);
        if (v->vel > 110)                               /* accent opens the filter with the env */
            m.cutoff += (m.envq15 * 24) >> 7;
        m.shape = (64 << 8) + ((lfo * p[P_LD_SHP]) >> 7) + ((m.envq15 * p[P_ED_SHP]) >> 7);
        if (MODP(t).on)                                     /* the modulation matrix (mod.c) */
            mod_voice(t, v, &m, v->fine + tune_fine + bend_fine);
        /* 1/16 st and 1/4096 -> Q24 octaves: the voice's own offset (the matrix's pitch too), without TUNE and bend */
        m.plog = (m.pitch16 - tune - bend16 - v->pitch16) * 87381 + (m.fine - tune_fine - bend_fine) * 5909;
#if CF_CORE1
        if (parallel) {
            if (e == &ENG_FM6) fm6_prepare_render(t, v, &m);
            cf_c1.item[cf_c1.count].v = v;
            cf_c1.item[cf_c1.count++].m = m;
        } else
#endif
        if (e->render2)                                 /* (VA: SPREAD / USPREAD, a stereo side) */
            *side_on |= (uint8_t)e->render2(t, v, out, side, n, &m);
        else
            e->render(t, v, out, n, &m);
        nr++;
    }
#if CF_CORE1
    if (parallel) cf_c1_render(out, side, side_on);
#endif
    if (e->post)
        e->post(t, out, n, nr);
    if (fade) {
        for (i = 0; i < 8u; i++)
            t->p[P_E0 + i] = pe_new[i];
        t->xf--;
    }
    return nr;
}
static uint32_t track_render_x(track_t *t, int32_t *out, int32_t *side, uint8_t *side_on, uint32_t n,
                               const int32_t *lfo_pre)
{
    return track_render_block(t, out, side, side_on, n, lfo_pre, 0);
}
static uint32_t track_render(track_t *t, int32_t *out, uint32_t n)
{
    return track_render_x(t, out, part_side, &part_side_on, n, 0);
}

#if CF_CORE1
static void cf_c1_drum_render(void)
{
    uint8_t side_on;
    cf_c1.drum_nr = track_render_x(&trk[DRUM_PART0], cf_c1.drum_mid, 0, &side_on, cf_c1.frames, 0);
}
#endif
