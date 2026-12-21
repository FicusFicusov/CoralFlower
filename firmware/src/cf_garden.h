/* SPDX-License-Identifier: GPL-3.0-only
 * Biotron rhythms. Tables are read from XIP, with no heap or pattern generation
 * in the audio loop. The view and the three ARP players read the same score.
 * L/F/M/H select voices low -> high, C strikes the chord, P keeps its low bed.
 * No pitch is authored here: note collection and register come from the player. */
#ifndef CF_GARDEN_H
#define CF_GARDEN_H
#include "cf_bio_link.h"
enum { BIO_ROOTS, BIO_KEYS, BIO_MODES };
typedef struct {
    uint8_t unlocked, taught, mode, response, mute;
    uint8_t style, change, seed;
} cf_bio_prefs_t;
#define CF_BIO_DEFAULT {0,0,0,2,0,4,60,1}
static cf_bio_prefs_t bio_pref = CF_BIO_DEFAULT;

/* Temporarily offer only the two R banks. Bit 2 picks variations within
 * each family. Keep the original slot on disk until another is selected. */
static inline unsigned bio_style(void) { return bio_pref.style | 4u; }

typedef struct {
    const char *name;
    uint8_t length, cells;
    const char *score, *answers;
} cf_garden_line_t;
/* One string per visible cell. Small letters are pickups, '-' ties an
 * attack into the next step, '.' is silence. Odd cells are the replies.
 * A variable piece has two alternate replies per pair, written for its
 * neighbours so changing one never moves the downbeat of the next cell. */
enum { GARDEN_SWAY=1, GARDEN_WALTZ=9, GARDEN_TIDE=14 };
static const cf_garden_line_t garden_lines[] = {
    {"Tres", 8, 4,
     "L-.H..F." "L..M.fH." "F..H..Mh" "H-.F.L-.", 0},
    [GARDEN_SWAY] = {"Sway", 6, 2,
     "L.fH.f" "L.FM-.", 0},
    {"Seven", 7, 4,
     "L.F.H-." "L.h.M.F" "H.F.L-." "M..F.L-", 0},
    {"Clave", 16, 2,
     "L..H..F...M.L..f" "L..M..H-.fL.H-..", 0},
    {"Drift", 8, 4,
     "L-..F.H." "M..h.F-." "F-..H.M." "H-.F.L-.",
     "M-.f..H." "H..M-.f." "F-.h.L-." "M...F.L-"},
    {"Spurt", 12, 2,
     "LfhM..L..H-." "F..LfhM..L-.",
     "F..H..LfhM-." "HmfL..F..H-."},
    {"Turn", 7, 2,
     "L.Hf.L." "M..L.Hf",
     "M.L.Hf." "Hf.M.L."},
    {"Tail", 16, 4,
     "L.f.H.M.L.f.H-.m" "L.f.H.M.L..HmfL." "F.h.L.M.F.h.M-.f" "L.f.H.M.H-.F.L-.",
     "L.f.H.M.Hmf.L-.." "L.f.H.M.F..L.hM-" "L.f.H.M.Fh.L-.F." "L.f.H.M.H..MfL-."},
    {"Bloom", 8, 2,
     "C-..F.H." "M-.H.C-.", 0},
    [GARDEN_WALTZ] = {"Waltz", 6, 4,
     "L.C.C." "F.C.H-" "L.C.Cm" "H-C.F.", 0},
    {"Rise", 8, 8,
     "L.f.H.C." "F.hM-.C." "L.Fh..C." "H-.M.fL." "F.h.M.C." "M.H-.fC." "L.fH.M.h" "C-..L-..", 0},
    {"Halo", 12, 2,
     "P--.H..M-.H." "P-.M.H-.C-..", 0},
    {"Reply", 8, 2,
     "C..f.H-." "H.m.F-.L",
     "M-.H..fL" "H..M.fL."},
    {"Push", 16, 2,
     "L..C..F.L..C..H." "M..C.F..L.HC-.f.",
     "L..C.F..H.C..L-." "M.C..H..F..C.L-."},
    [GARDEN_TIDE] = {"Tide", 12, 4,
     "P-.M.H-.M..h" "P..H-.M.H-.." "P-.H.M.hM-.H" "P..M.H-.C-..",
     "P.M..H-.M.h." "P--.M.H..mH." "P-.H..M.h.C-" "P.M.H-.M.C-."},
    {"Twin", 16, 4,
     "C..L.Fh.C..H.Mf." "L.h.C..M.Hf.C-.L" "C-.H.Mf.C-.L.Fh." "H.m.C..F.L.hC-..",
     "L..C.fH.M..C.hL." "Hf.C..L.Mh.C..F." "M.hC..F.H.f.C-L." "F..C.Hm.L..C-.L."},
};
static const char *const garden_group[] = {"Notes R", "Duo R"};
static inline char garden_kind(char ch)
{
    return ch >= 'a' && ch <= 'z' ? (char)(ch - 'a' + 'A') : ch;
}

/* Fold the contour onto the available notes. A triad has only one inner
 * voice: a climb F -> M can reach the top, a descent M -> F the bottom. */
static inline unsigned garden_voice(const char *line, unsigned pos, unsigned n, unsigned lo)
{
    if (n < 2) return 0;
    char kind = garden_kind(line[pos]);
    unsigned k = kind=='L' ? 0 : kind=='F' ? (n>2) : kind=='M' ? (n>2 ? n-2 : 1) : n-1;
    if (n==3 && pos && !lo && k==1) {
        char prev = garden_kind(line[pos-1]);
        if (prev=='F' && kind=='M') k=2;
        if (prev=='M' && kind=='F') k=0;
    }
    return k < lo ? lo : k;
}

/* Address pairs, never individual notes. Each pair of full phrases shares
 * a random draw: the second pass favours replies the first left untouched
 * and, if they both change, uses the other ending. Stateless for seeks,
 * the display and two independently clocked sequencer parts. */
static unsigned garden_variant(unsigned style, unsigned seed, unsigned change, uint32_t cycle)
{
    if (!(style & 4u) || !(cycle & 1u) || !change) return 0;
    unsigned cells = garden_lines[style].cells;
    uint32_t pair = (cycle & ~(uint32_t)cells) >> 1;
    uint32_t x = pair * 0x9e3779b9u + (seed+1u) * 0x85ebca6bu + style * 0xc2b2ae35u;
    x = (x ^ (x >> 16)) * 0x7feb352du;
    x ^= x >> 15;
    if (cycle & cells) x = ~x;
    return (x & 65535u)*100u < change*65536u ? 1u+(x>>31) : 0;
}

static const char *garden_phrase(unsigned style, unsigned seed, unsigned change, uint32_t cycle)
{
    const cf_garden_line_t *line = &garden_lines[style];
    unsigned cell = cycle & (line->cells-1u);
    unsigned v = garden_variant(style,seed,change,cycle);
    if (v) return line->answers+(cell-1u+(v-1u))*line->length;
    return line->score+cell*line->length;
}
#endif
