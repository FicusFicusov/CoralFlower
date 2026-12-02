/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* DRUM: a drum kit of 8 lanes (drum_voice.c, Felucca's own): KICK, SNARE, CLAP, HAT CL, HAT OP, TOM, RIM,
 * BELL. Before 1.0 it was PHYS's MODEL DRUM; projects and user presets saved then load as this engine
 * (drum_from_phys in core.h).
 *
 * Keys and notes: the keys play the General MIDI drum map with the kick on the first C (C KICK, C# RIM,
 * D SNARE, D# CLAP, F# HAT CL, A# HAT OP, F G A B C D TOMS, C# CYM, G# BELL; OCT -/+ move it), and a note
 * plays its GM drum (35..81: kicks, snares, toms, hats, cymbals, bells, congas, claves; other notes as
 * their octave of 36..47), so GM patterns and MIDI parts play as on SAMPLE PERC.
 *
 * Parameters: KIT what the lanes 6..8 play (STD: TOM RIM BELL, HAND: CONGA CLAVE BELL, CYM: TOM RIM CYM,
 * H+CYM: CONGA CLAVE CYM), KICK the kick (PUNCH, ROUND). TUNE (64: as designed, +-12 semitones), TONE,
 * DECY and SNAP (each lane's extra: the kick's drive, the snare's snappiness, the clap's spread, the hats'
 * noise, the toms' bend, the rim's drive, the bell's strike) move every lane from its designed value. ACC
 * is the accent at full velocity (velocity scales it), DRV a soft clip on every hit (x1..x4, level kept).
 * A hit keeps the drum and the variant it was struck with; the knobs move it while it rings.
 *
 * Polyphony: a lane per drum and part, mono: a hit reuses its lane's voice even at another pitch, the 8 lanes ring
 * together. A sounding voice plays one lane (s[0]); the lane remembers its voice (owner), and a voice
 * whose lane was struck again by another voice, or has rung out (-84 dB), ends itself (drum_amp). The
 * voices come from the shared budget (voice.c), up to 8 per part. A closed hat chokes the open one.
 *
 * What applies (engine_t.oneshot): the hit is the envelope. VOICE (always POLY), GLIDE, the ADSR, ENV DEST,
 * LFO DEST PIT / FLT / SHP, the global TUNE and the matrix's PITCH CUT SHP do nothing; LEVEL, PAN, the
 * sends, DIST, the SLICER, LFO DEST AMP, velocity, the matrix's AMP and its E1..E8 (the knobs, per
 * block) do. A released key does not end a hit.
 *
 * State: 8 lanes per part in the pool section (drum_kit: the parameters, coefficients, voice and metal
 * source of each lane). */
#include "drum_voice.c"
#ifdef DRUM_LANE_KNOBS
#include "drum_synth.c"                  /* CoralFlower's second engine: its kits' lanes play it */
#endif

enum { DK_STD, DK_HAND, DK_CYM, DK_HCYM };
static const uint8_t DV_TYPE_LANE[DVT_COUNT] = {
    DV_KICK, DV_KICK, DV_SNARE, DV_CLAP, DV_HATC, DV_HATO, DV_TOM, DV_TOM, DV_RIM, DV_RIM, DV_BELL, DV_BELL,
};

typedef struct {
    dv_param_t key;              /* the parameters the coefficients were set up with */
#ifdef DRUM_LANE_KNOBS
    union {
        struct {
            dv_coef_t c;
            dv_voice_t v;
            dv_metal_t mb;
        };
        ds_voice_t n;            /* .. or the second engine's voice (drum_synth.c), while eng */
    };
#else
    dv_coef_t c;
    dv_voice_t v;
    dv_metal_t mb;
#endif
    uint8_t owner;               /* the voice playing the lane: index + 1, 0 = none */
    uint8_t role;                /* the drum struck (DVT_*) */
    int8_t st;                   /* its semitones from the designed pitch (the GM map) */
    uint8_t eng;                 /* 0: drum_voice.c's drum; k + 1: the second engine's kit k (drum_synth.c) */
} drum_lane_t;
#ifdef DRUM_LANE_KNOBS
_Static_assert(sizeof(ds_voice_t) <= sizeof(dv_coef_t) + sizeof(dv_voice_t) + sizeof(dv_metal_t),
               "the second engine's voice fits in the first one's: the pool stays as it was");
#endif

/* DRUM_PART0, DRUM_NPART: the parts that can play the kit (Felucca's: all four; CoralFlower: its sequencer's part 2
 * alone, 1.8 KB instead of 7.3) */
#ifndef DRUM_PART0
#define DRUM_PART0 0u
#define DRUM_NPART NPART
#endif
static drum_lane_t drum_kit[DRUM_NPART][DV_NLANE] __attribute__((section(".pool")));

/* DRUM_LANE_KNOBS: each lane takes its own eight knobs (KIT .. DRV) from drum_lane_knobs, set by the caller before a
 * hit (CoralFlower's sequencer: a kit a drum, kits mixed), instead of the part's E1..E8 */
#ifdef DRUM_LANE_KNOBS
static int16_t drum_lane_knobs[DRUM_NPART][DV_NLANE][9];   /* (8: the second engine's kit + 1, 0 none: the lane plays
                                                            * drum_voice.c's drum) */
static uint8_t drum_lane_att[DRUM_NPART][DV_NLANE];   /* .. and its level taken down from the design's: 100 - LEVEL %
                                                       * (0: as designed; CoralFlower: a drum's level, K2) */
#endif
/* knob i (0 KIT .. 7 DRV) of lane `lane` of the part t plays */
static int32_t drum_knob(const track_t *t, uint32_t lane, uint32_t i)
{
#ifdef DRUM_LANE_KNOBS
    if (t >= &trk[DRUM_PART0] && t < &trk[DRUM_PART0 + DRUM_NPART])
        return drum_lane_knobs[t - trk - DRUM_PART0][lane % DV_NLANE][i & 7u];
#else
    (void)lane;
#endif
    return t->p[P_E0 + (i & 7u)];
}

static const char *const N_DRUM_KIT[] = {"STD", "HAND", "CYM", "H+CYM"};
static const char *const N_DRUM_KICK[] = {"PUNCH", "ROUND"};

/* General MIDI notes 35..81 -> the drum (DVT_*; DVT_PUNCH: the kick KICK picks) and semitones from its
 * designed pitch */
static const int8_t DRUM_GM[47][2] = {
    {DVT_PUNCH, -2}, {DVT_PUNCH, 0}, {DVT_RIM, 0}, {DVT_SNARE, 0}, {DVT_CLAP, 0}, {DVT_SNARE, 2},     /* 35 */
    {DVT_TOM, -7}, {DVT_HATC, 0}, {DVT_TOM, -4}, {DVT_HATC, -2}, {DVT_TOM, 0}, {DVT_HATO, 0},         /* 41 */
    {DVT_TOM, 3}, {DVT_TOM, 5}, {DVT_CYM, 0}, {DVT_TOM, 8}, {DVT_CYM, -3}, {DVT_CYM, 2},              /* 47 */
    {DVT_BELL, 5}, {DVT_HATC, 5}, {DVT_CYM, 4}, {DVT_BELL, 0}, {DVT_CYM, 1}, {DVT_CLAVE, -12},        /* 53 */
    {DVT_CYM, -2}, {DVT_CONGA, 5}, {DVT_CONGA, 2}, {DVT_CONGA, 0}, {DVT_CONGA, 0}, {DVT_CONGA, -5},   /* 59 */
    {DVT_TOM, 10}, {DVT_TOM, 7}, {DVT_BELL, 7}, {DVT_BELL, 3}, {DVT_HATC, 3}, {DVT_HATC, 7},          /* 65 */
    {DVT_CLAVE, 7}, {DVT_CLAVE, 5}, {DVT_HATC, -4}, {DVT_HATC, -6}, {DVT_CLAVE, 0}, {DVT_CLAVE, -4},  /* 71 */
    {DVT_CLAVE, -7}, {DVT_CONGA, 7}, {DVT_CONGA, 3}, {DVT_BELL, 12}, {DVT_BELL, 12},                  /* 77 */
};
/* the drum of a note (DVT_*) and its semitones; KICK picks the kick, KIT swaps TOM RIM for CONGA CLAVE
 * (HAND) and BELL for CYM (CYM) */
static uint32_t drum_gm_k(int32_t kit_knob, int32_t kick_knob, uint32_t note, int32_t *st)
{
    uint32_t n = note >= 35u && note <= 81u ? note : 36u + (note + 120u - 36u) % 12u, t = (uint32_t)DRUM_GM[n - 35u][0];
    uint32_t kit = (uint32_t)clamp(kit_knob, 0, 3);      /* STD HAND CYM H+CYM */
    *st = DRUM_GM[n - 35u][1];
    if (t == DVT_PUNCH && kick_knob > 0)
        t = DVT_ROUND;
    if (kit & 1u)
        t = t == DVT_TOM ? DVT_CONGA : t == DVT_RIM ? DVT_CLAVE : t;
    if ((kit & 2u) && t == DVT_BELL)
        t = DVT_CYM;
    return t;
}

/* ----------------------------------------------------- the grid's lanes --- */
/* A step's lane hits (step_t.hit / acc, the DRUM grid: SEQ > STEP on a DRUM track) play these GM notes, on any
 * engine: DRUM strikes its lanes, SAMPLE PERC its GM kit, a synth the pitches. Each is the designed pitch of
 * its lane (st 0 in DRUM_GM) */
static const uint8_t DRUM_LANE_NOTE[NLANE] = {36, 38, 39, 42, 46, 45, 37, 56};

/* the lane a note strikes (KIT-proof: HAND and CYM swap drums inside their lanes) */
static uint32_t drum_lane(uint32_t note)
{
    uint32_t n = note >= 35u && note <= 81u ? note : 36u + (note + 120u - 36u) % 12u;
    return DV_TYPE_LANE[DRUM_GM[n - 35u][0]];
}

/* the lane's name as the track's KIT plays it (5 characters at most) */
static const char *drum_lane_name(const track_t *t, uint32_t l)
{
    static const char *const N[NLANE] = {"KICK", "SNARE", "CLAP", "HATCL", "HATOP", "TOM", "RIM", "BELL"};
    uint32_t kit = (uint32_t)clamp(t->p[P_E0], 0, 3);
    l &= NLANE - 1u;
    if ((kit & 1u) && (l == DV_TOM || l == DV_RIM))
        return l == DV_TOM ? "CONGA" : "CLAVE";
    return (kit & 2u) && l == DV_BELL ? "CYM" : N[l];
}
/* .. in two letters, the drum machine way (the grid's lane column) */
static const char *drum_lane_abbr(const track_t *t, uint32_t l)
{
    static const char *const N[NLANE] = {"BD", "SD", "CP", "CH", "OH", "TM", "RS", "CB"};
    uint32_t kit = (uint32_t)clamp(t->p[P_E0], 0, 3);
    l &= NLANE - 1u;
    if ((kit & 1u) && (l == DV_TOM || l == DV_RIM))
        return l == DV_TOM ? "CG" : "CL";
    return (kit & 2u) && l == DV_BELL ? "CY" : N[l];
}

/* the lanes step s strikes: its hits, and its notes on their lanes (a NOTE step only) */
static uint32_t step_lanes(const step_t *s)
{
    uint32_t m = 0, i;
    if (s->time != ST_NOTE)
        return 0;
    for (i = 0; i < s->n && i < 4u; i++)
        m |= 1u << drum_lane(s->note[i]);
    return m | s->hit;
}

/* .. and which of them are accented */
static uint32_t step_accents(const step_t *s) { return s->flags & SF_ACCENT ? step_lanes(s) : s->acc & step_lanes(s); }

/* a step's notes that are a lane's note become that lane's hits (the same note, the same velocity: nothing
 * sounds different). Other notes (a low tom 41, a crash 49) stay notes, shown on their lane. A step accent
 * of a step left with hits only becomes the hits' accents. Pattern loads into a DRUM track, projects of
 * before the grid, the grid's edits */
static void step_to_grid(step_t *s)
{
    uint32_t i, k = 0;
    if (s->time != ST_NOTE)
        return;
    for (i = 0; i < s->n && i < 4u; i++) {
        uint32_t l = drum_lane(s->note[i]);
        if (s->note[i] == DRUM_LANE_NOTE[l])
            s->hit |= (uint8_t)(1u << l);
        else
            s->note[k++] = s->note[i];
    }
    for (i = k; i < 4u; i++)
        s->note[i] = 0;
    s->n = (uint8_t)k;
    if (!k && (s->flags & SF_ACCENT)) {
        s->acc |= s->hit;
        s->flags &= (uint8_t)~SF_ACCENT;
    }
}

static drum_lane_t *drum_kit_of(const track_t *t)
{
    return t >= &trk[DRUM_PART0] && t < &trk[DRUM_PART0 + DRUM_NPART] ? drum_kit[t - trk - DRUM_PART0] : 0;
}

/* the lane voice v plays, 0 when it plays none (any more) */
static drum_lane_t *drum_lane_of(track_t *t, const voice_t *v)
{
    drum_lane_t *K = drum_kit_of(t), *L;
    uint32_t i = (uint32_t)(v - t->v);
    if (!K || i >= NVOICE)
        return 0;
    L = &K[(uint32_t)v->s[0] & (DV_NLANE - 1u)];
    return L->owner == i + 1u ? L : 0;
}

/* Different GM pitches on a lane still share its one sounding voice. */
static voice_t *drum_reuse(track_t *t, uint32_t note)
{
    drum_lane_t *K = drum_kit_of(t);
    uint32_t lane = drum_lane(note), owner = K ? K[lane].owner : 0;
    voice_t *v;
    if (!owner || owner > NVOICE)
        return 0;
    v = &t->v[owner - 1u];
    return v->active && (uint32_t)v->s[0] == lane ? v : 0;
}

/* the lane's drum rings (or is about to) */
static int drum_live(const drum_lane_t *L)
{
#ifdef DRUM_LANE_KNOBS
    if (L->eng)
        return L->n.live;
#endif
    return L->v.live || L->v.trig;
}

static void drum_note_on(track_t *t, voice_t *v)
{
    drum_lane_t *K = drum_kit_of(t), *L;
    uint32_t i = (uint32_t)(v - t->v), role, lane;
    int32_t st;
    if (!K || i >= NVOICE)
        return;
    lane = drum_lane(v->note);                           /* (KIT-proof: the lane's own knobs pick the variant) */
    role = drum_gm_k(drum_knob(t, lane, 0), drum_knob(t, lane, 6), v->note, &st);
    lane = DV_TYPE_LANE[role];
#if CF_KICK_TRACE
    if (cfk.state == 1u) {
        if (cfk.hit && (v == cfk.voice || lane == (uint32_t)cfk.voice->s[0]))
            cfk_end(lane == (uint32_t)cfk.voice->s[0] ? CK_RETRIGGER : CK_REPLACED,
                    CFK_DETAIL(CK_OWNER, DRUM_PART0, v->note), 0, 0, 0, 0);
        if (v->note == cfk.target) cfk_new(v, i, CK_OPEN, 0);
    }
#endif
    L = &K[(uint32_t)v->s[0] & (DV_NLANE - 1u)];
    if (L->owner == i + 1u)                              /* this voice played another lane: it stops there */
        L->owner = 0;
    L = &K[lane];
#ifdef DRUM_LANE_KNOBS
    if (drum_lane_knobs[t - trk - DRUM_PART0][lane][8] > 0) {   /* the second engine's kit: its sound, from rest */
        uint32_t k = ((uint32_t)drum_lane_knobs[t - trk - DRUM_PART0][lane][8] - 1u) % DS_NKIT, s = DS_ROLE_SND[role];
        L->eng = (uint8_t)(k + 1u);
        L->role = (uint8_t)role;
        L->key.type = 0xFF;                              /* (drum_voice.c's state is gone: from rest when back) */
        ds_strike(&L->n, &DS_KITS[k], s, st, 100u - drum_lane_att[t - trk - DRUM_PART0][lane]);
    } else
#endif
    {
        if (L->eng || L->role != role || L->v.type != role) {   /* another drum on this lane: from rest */
#ifdef DRUM_LANE_KNOBS
            if (L->eng)                                  /* (back from the second engine: its squares from 0 too, as
                                                          * after a power-on) */
                memset(&L->mb, 0, sizeof L->mb);
#endif
            dv_init(&L->v, role);
            L->key.type = 0xFF;
            L->role = (uint8_t)role;
            L->eng = 0;
        }
        dv_trigger(&L->v);
    }
    L->st = (int8_t)st;
    L->owner = (uint8_t)(i + 1u);                        /* (its last voice, if another, ends: drum_amp) */
    v->s[0] = (int32_t)lane;
    v->env_out = v->vel * 258;                           /* the hit starts at its level (no ramp from 0) */
    if (lane == DV_HATC && drum_live(&K[DV_HATO])) {     /* a closed hat chokes the open one */
#ifdef DRUM_LANE_KNOBS
        if (K[DV_HATO].eng)
            ds_choke(&K[DV_HATO].n);
        else
#endif
            dv_choke(&K[DV_HATO].v);
    }
}

/* the voice's amplitude: the hit, not the ADSR (which still runs, held at full so a release never ends
 * it). A voice that plays no lane any more, or whose drum has rung out, ends here */
static int32_t drum_amp(track_t *t, voice_t *v, int32_t adsr)
{
    const drum_lane_t *L = drum_lane_of(t, v);
    (void)adsr;
    if (!v->active)                                      /* (taken for another part: env_tick ended it) */
        return 0;
    if (!L || !drum_live(L)) {
        v->active = v->gate = 0;
        v->stage = 0;
        v->env = 0;
        return 0;
    }
    v->env = 1 << 24;
    return 32767;
}

/* The hit's level (Q15) at its velocity. A pending strike has not initialized
 * its envelopes yet. The clap's slow body starts only AFTER its attack teeth;
 * those sounding/scheduled impulses must not be mistaken for a silent tail. */
static int32_t drum_level(track_t *t, const voice_t *v)
{
    const drum_lane_t *L = drum_lane_of(t, v);
    int32_t e;
    if (!L || !drum_live(L))
        return 0;
#ifdef DRUM_LANE_KNOBS
    if (L->eng)
        return mulq15(ds_level(&L->n), v->vel * 258);
#endif
    if (L->v.trig)
        e = 32767;
    else if (L->role == DVT_RIM || L->role == DVT_CLAVE)
        e = (int32_t)(L->v.e[0] >> 1);
    else {
        e = L->v.q[0] >> 15;
        if (L->role == DVT_CLAP) {
            int32_t attack = L->v.cnt ? 32767 : (int32_t)(L->v.e[0] >> 1);
            if (attack > e) e = attack;
        }
    }
    return mulq15(e > 32767 ? 32767 : e, v->vel * 258);
}

#if CF_KICK_TRACE
#define DRUM_KERNEL drum_render_kernel
#else
#define DRUM_KERNEL drum_render
#endif
static void DRUM_KERNEL(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    drum_lane_t *L = drum_lane_of(t, v);
    dv_param_t k;
    int32_t y[CTL], mb[CTL], acc, drv, g = 0, mk = 0, e[8];
    uint32_t i, r;
    if (!L)
        return;
#ifdef DRUM_LANE_KNOBS
    if (L->eng) {                                        /* the second engine: its sound is the kit's (drum_synth.c) */
        if (n > CTL)
            n = CTL;
        ds_run(&L->n, y, n);
        for (i = 0; i < n; i++) {
            int32_t s = y[i];
            out[i] += voice_amp(soft_knee(s + (s >> 2), 24000), m, i) * 2;
        }
        return;
    }
#endif
    for (i = 0; i < 8u; i++)                             /* (the lane's knobs: the part's, or its own) */
        e[i] = drum_knob(t, (uint32_t)(L - drum_kit_of(t)), i);
    acc = clamp(e[5] * v->vel * 4, 0, 65536);            /* (Q16) */
    drv = e[7];
    if (n > CTL)
        n = CTL;
    r = L->role;
    dv_default(&k, r);                                   /* the knobs move every lane from its design (64) */
#ifdef DRUM_LANE_KNOBS
    if (t >= &trk[DRUM_PART0] && t < &trk[DRUM_PART0 + DRUM_NPART])   /* (the lane's own level) */
        k.level = (uint8_t)(100u - drum_lane_att[t - trk - DRUM_PART0][(uint32_t)(L - drum_kit_of(t)) % DV_NLANE]);
#endif
    k.decay = (uint8_t)clamp(k.decay + e[3] - 64, 0, 127);
    k.tone = (uint8_t)clamp(k.tone + e[2] - 64, 0, 127);
    k.extra = (uint8_t)clamp(k.extra + e[4] - 64, 0, 127);
    k.accent = (uint8_t)clamp(acc >> 9, 0, 127);         /* (Q16 -> 0..127) */
    k.tune = (int16_t)(L->st * 16 + (e[1] - 64) * 3);    /* +-12 semitones */
    if (((const uint32_t *)&k)[0] != ((const uint32_t *)&L->key)[0] ||
        ((const uint32_t *)&k)[1] != ((const uint32_t *)&L->key)[1]) {
        dv_setup(&L->c, &k);                             /* (a parameter moved) */
        L->key = k;
        if (dv_uses_metal(r))
            dv_metal_tune(&L->mb, &L->c);
    }
    if (r == DVT_CYM && L->v.live)
        dv_metal_drift(&L->mb, &L->c, L->v.cnt);
    if (dv_uses_metal(r) && (L->v.live || L->v.trig))
        dv_metal_run(&L->mb, mb, n);
    dv_run(&L->c, &L->v, mb, y, n);
    if (drv > 0) {                                       /* DRV: x1..x4 into the soft clip, the level kept (Q12) */
        g = 4096 + drv * 3 * 4096 / 127;
        mk = (int32_t)((19661u << 15) / (uint32_t)softclip((19661 * g) >> 12));
    }
    for (i = 0; i < n; i++) {                            /* x1.25 and the knee below, in 32 bits */
        int32_t s = y[i];
        if (g)
            s = (softclip((s * g) >> 12) * mk) >> 15;
        out[i] += voice_amp(soft_knee(s + (s >> 2), 24000), m, i) * 2;   /* (x 2, not << 1: a negative sample) */
    }
}

#if CF_KICK_TRACE
static void drum_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    uint32_t sample = 4u;
    if (cfk.voice == v) {
        uint32_t age = cfk.frames - cfk.hit->start;
        if (age == 0) sample = 0;
        else if (age == 33u * CTL) sample = 1;
        else if (age == 66u * CTL) sample = 2;
        else if (age == 126u * CTL) sample = 3;
    }
    if (sample == 4u) { drum_render_kernel(t, v, out, n, m); return; }
    if (n > CTL) n = CTL;
    uint32_t clock = fm1_ticks();
    memcpy(cfk.before, out, n * sizeof(*out));
    uint32_t pre = fm1_ticks() - clock;
    drum_render_kernel(t, v, out, n, m);
    clock = fm1_ticks();
    uint32_t peak = 0;
    for (uint32_t i = 0; i < n; i++) {
        int32_t d = out[i] - cfk.before[i];
        uint32_t mag = d < 0 ? 0u - (uint32_t)d : (uint32_t)d;
        if (mag > peak) peak = mag;
    }
    cfk.hit->dry[sample] = peak;
    cfk.hit->dry_mask |= 1u << sample;
    cfk.dry_hook += pre + (fm1_ticks() - clock);
}
#endif
#undef DRUM_KERNEL

/* the GM drum map, the first C (key 7) is the kick (C2, 36) */
static int32_t drum_keys(const track_t *t, uint32_t k)
{
    (void)t;
    return clamp(29 + 12 * song.octave + (int32_t)k, 0, 127);
}

/* {KIT, TUNE, TONE, DECY, SNAP, ACC, KICK, DRV}; every kit suggests the BEAT pattern (GM notes) */
static const preset_t DRUM_PRESETS[] = {
    {"DRUM KIT", {DK_STD, 64, 70, 64, 64, 100, 0, 0}, {0, 100, 127, 100}, 0, 0, FX(0, 0, 0, 20), PAT(12)},
};

static const engine_t ENG_DRUM = {
    .name = "DRUM",
    .page_title = {"KIT", "HIT"},
    .edit = {
        {"KIT", F_ENUM, 0, 3, DK_STD, N_DRUM_KIT, 0},
        {"TUNE", F_PCT, 0, 127, 64, 0, 0},
        {"TONE", F_PCT, 0, 127, 64, 0, 0},
        {"DECY", F_PCT, 0, 127, 64, 0, 0},
        {"SNAP", F_PCT, 0, 127, 64, 0, 0},
        {"ACC", F_PCT, 0, 127, 100, 0, 0},
        {"KICK", F_ENUM, 0, 1, 0, N_DRUM_KICK, 0},
        {"DRV", F_PCT, 0, 127, 0, 0, 0},
    },
    .presets = DRUM_PRESETS,
    .npresets = NELEM(DRUM_PRESETS),
    .note_on = drum_note_on,
    .render = drum_render,
    .amp = drum_amp,
    .level = drum_level,
    .knob = {P_E1, P_E2, P_E3, P_E4},
    .poly = DV_NLANE,
    .oneshot = 1,
    .keys = drum_keys,
};
