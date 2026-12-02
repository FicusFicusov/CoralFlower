/* SPDX-License-Identifier: GPL-3.0-only */
/* Volatile diagnostic, one row per selected drum note. CPU0 owns the lifecycle and USB
 * signatures. The drum renderer alone writes the four isolated peak samples,
 * published by its normal core1 join before CPU0 can change or freeze a row. */
#pragma once
#if CF_KICK_TRACE
#define CFK_DETAIL(site,part,note) (((site) << 16) | ((note) << 8) | (part))
#define CFK_CAP 48u
#define CFK_DROPPED (CFK_CAP + 1u)
#define CFK_DURATION (16u * 44100u)
#define CFK_OPEN 0xffffffffu
enum { CK_OPEN, CK_DEADLINE, CK_BUDGET, CK_REPLACED, CK_RETRIGGER, CK_STOP, CK_NATURAL, CK_UNKNOWN, CK_REFUSED };
enum { CK_ROOM = 1, CK_REPAY, CK_ALLOC, CK_STEAL, CK_CC120, CK_PATCH, CK_OWNER, CK_MUTED, CK_QUEUE, CK_OTHER, CK_CANCEL };
typedef struct {
    uint32_t wall, lag, nested, worker, wait, layout, hook;
    uint16_t part_us[4];
} cfk_half_t;
typedef struct {
    uint32_t start, end, detail, phase;
    uint32_t sig[2][2][4]; /* start/end x frame offsets 0/16 x four stereo frames */
    cfk_half_t history[2];
    uint32_t dry[4];
    uint16_t level;
    uint8_t slot, reason, valid, dry_mask, units, category;
} cfk_hit_t;
#ifdef __APPLE__
#define CFK_STORE
#define CFK_POOL
#define CFK_SNARE
#else
#define CFK_STORE __attribute__((section(".kick_trace")))
#define CFK_POOL __attribute__((section(".pool")))
#define CFK_SNARE __attribute__((section(".snare_trace")))
#endif
/* Keep executable SRAM available for real-time synthesis. Each diagnostic
 * row is initialized before publication, just like the snare trace. */
#ifdef __APPLE__
static cfk_hit_t cfk_hits[CFK_CAP];
#else
static cfk_hit_t cfk_hits[CFK_CAP] __attribute__((section(".kick_hits")));
#endif
static uint32_t cfk_request_frame[CFK_CAP] CFK_STORE;
/* Prices in microseconds for the last actual whole-part decision of the
 * preceding half. The packet identifies mixed paths through the layout mask. */
static uint16_t cfk_prices[CFK_CAP][4] CFK_POOL;
/* CMD87's optional snare page. Keep the rolling history across strikes and
 * half boundaries, so an entry-time eviction names the previous half's last
 * real publication. A row owns its snapshot until the next arm. */
#define CFK_PUBLICATIONS 4u
typedef struct {
    uint32_t frame, elapsed, deadline, lag, nested, worker, wait;
    uint8_t block, layout;
} cfk_publication_t;
typedef struct {
    cfk_publication_t recent[CFK_PUBLICATIONS];
    uint32_t count, after, queued;
} cfk_release_t;
/* NOLOAD scratch is published only through counts initialized at arm/new.
 * It follows the retained crash records and has no persisted semantics. */
static cfk_release_t cfk_releases[CFK_CAP] CFK_SNARE;
static cfk_publication_t cfk_publications[CFK_PUBLICATIONS] CFK_SNARE;
static uint32_t cfk_release_stamp(uint32_t *queued);
static struct {
    uint32_t generation, frames, count, overflow, pending, max_ticks, layout, block_layout;
    uint32_t busy, wait, jobs, v0, v1, half_hook, dry_hook, wrong_pattern;
    uint16_t predicted[2], prices[4], last_prices[4];
    uint32_t awaiting;
    uint32_t target, half_start, entry_lag, block, worker_at, wait_at;
    uint32_t pub_count, pub_next, pub_stamp;
    cfk_half_t history[2];
    cfk_hit_t *hit;
    voice_t *voice;
    int32_t before[CTL]; /* drum worker only, only on the four selected blocks */
    volatile uint32_t state; /* 0 idle, 1 capturing, 2 immutable */
} cfk CFK_POOL;

static void cfk_dirty(uint32_t i)
{
    if (i < cfk.pending) cfk.pending = i;
}
static void cfk_end(uint32_t reason, uint32_t detail, uint32_t level,
                    uint32_t units, uint32_t category, uint32_t phase)
{
    cfk_hit_t *h = cfk.hit;
    if (!h) return;
    uint32_t clock = fm1_ticks();
    if (cfk.target == 38u) {
        cfk_release_t *r = &cfk_releases[h - cfk_hits];
        uint32_t stamp = cfk_release_stamp(&r->queued);
        r->count = cfk.pub_count;
        r->after = r->count ? stamp - cfk.pub_stamp : 0u;
        for (uint32_t i = 0; i < r->count; i++)
            r->recent[i] = cfk_publications[(cfk.pub_next - 1u - i) & (CFK_PUBLICATIONS - 1u)];
    }
    h->end = cfk.frames;
    h->reason = reason; h->detail = detail; h->level = level;
    h->units = units; h->category = category; h->phase = phase;
    if (reason == CK_DEADLINE || reason == CK_BUDGET) {
        h->history[0] = cfk.history[0];
        h->history[1] = cfk.history[1];
        if (h->history[1].layout & 64u)
            memcpy(cfk_prices[h-cfk_hits], cfk.last_prices, sizeof cfk.last_prices);
    }
    cfk_dirty((uint32_t)(h - cfk_hits));
    cfk.hit = 0; cfk.voice = 0;
    cfk.half_hook += fm1_ticks() - clock;
}
static void cfk_new(voice_t *v, uint32_t slot, uint32_t reason, uint32_t detail)
{
    uint32_t clock = fm1_ticks(), i;
    if (cfk.awaiting == CFK_DROPPED) { cfk.awaiting = CFK_CAP; return; }
    if (cfk.awaiting < cfk.count) {
        i = cfk.awaiting;
        cfk.awaiting = CFK_CAP;
    } else {
        if (cfk.count == CFK_CAP) { cfk.overflow++; return; }
        i = cfk.count++;
        cfk_request_frame[i] = cfk.frames;
    }
    cfk_hit_t *h = &cfk_hits[i];
    if (cfk.target == 38u) {
        cfk_releases[i].count = 0;
        cfk_releases[i].after = cfk_releases[i].queued = 0;
    }
    memset(cfk_prices[i], 0, sizeof cfk_prices[i]);
    memset(h, 0, sizeof *h); /* NOLOAD rows may contain previous boot data */
    h->start = cfk.frames; h->end = v ? CFK_OPEN : cfk.frames;
    h->slot = slot; h->reason = reason; h->detail = detail;
    if (v) { cfk.voice = v; cfk.hit = h; }
    cfk_dirty(i);
    cfk.half_hook += fm1_ticks() - clock;
}
/* The sequencer can offer a hit that waits in the normal allocator or patch
 * queue. Reserve its row at the MIDI event. The actual strike reuses it. */
static void cfk_cancel(void)
{
    if (cfk.awaiting < cfk.count) {
        cfk_hit_t *h = &cfk_hits[cfk.awaiting];
        h->end = cfk.frames;
        h->detail = CFK_DETAIL(CK_CANCEL, DRUM_PART0, cfk.target);
        h->valid &= 1u;
        cfk_dirty(cfk.awaiting);
    }
    cfk.awaiting = CFK_CAP;
}
static void cfk_request(void)
{
    cfk_cancel();
    uint32_t i = cfk.count;
    /* Count the lost request once even if its strike is admitted later. */
    if (i == CFK_CAP) { cfk.awaiting = CFK_DROPPED; cfk.overflow++; return; }
    cfk_new(0, 255, CK_REFUSED, CFK_DETAIL(CK_QUEUE, DRUM_PART0, cfk.target));
    cfk.awaiting = i;
}
static void cfk_arm(uint32_t note)
{
    /* Main context, no audio writer while state != 1. Repeated arm during
     * capture is idempotent; no clearing of live data with IRQs off. */
    if (cfk.state == 1u) return;
    uint32_t gen = cfk.generation + 1u;
    cfk.state = 0;
    cfk.target = note;
    cfk.pub_count = cfk.pub_next = 0;
    cfk.generation = gen ? gen : 1;
    cfk.frames = cfk.count = cfk.overflow = cfk.max_ticks = cfk.half_hook = 0;
    cfk.awaiting = CFK_CAP;
    cfk.wrong_pattern = 0;
    cfk.pending = CFK_CAP;
    cfk.hit = 0; cfk.voice = 0; cfk.layout = cfk.block_layout = 0;
    cfk.history[0] = cfk.history[1] = (cfk_half_t){0};
    RING_PUBLISH();
    cfk.state = 1;
}
static void cfk_pcm(const int16_t *lr)
{
    /* Called on the exact data offered to USB. Search two short, independent
     * patterns in the received WAV; do not infer delivery from ua_feed. */
    uint32_t clock = fm1_ticks();
    for (uint32_t i = cfk.pending; i < cfk.count; i++) {
        cfk_hit_t *h = &cfk_hits[i];
        for (uint32_t e = 0; e < 2; e++) {
            if ((e ? h->end : h->start) != cfk.frames) continue;
            for (uint32_t a = 0; a < 2; a++) {
                const int16_t *s = lr + 32u * a;
                for (uint32_t j = 0; j < 4; j++)
                    h->sig[e][a][j] = (uint16_t)s[2*j] | (uint32_t)(uint16_t)s[2*j+1] << 16;
            }
            h->valid |= 1u << e;
        }
    }
    cfk.half_hook += fm1_ticks() - clock;
}
static void cfk_drop_drum_probe(void)
{
    if (!cfk.hit) return;
    uint32_t age = cfk.frames - cfk.hit->start;
    uint32_t sample = age == 0 ? 0 : age == 33u*CTL ? 1 : age == 66u*CTL ? 2 : age == 126u*CTL ? 3 : 4;
    if (sample < 4) {
        cfk.hit->dry_mask &= ~(1u << sample);
        cfk.hit->dry[sample] = 0;
    }
}
static void cfk_advance(uint32_t frames)
{
    cfk.pending = CFK_CAP;
    cfk.frames += frames;
    if (cfk.frames >= CFK_DURATION) {
        cfk.hit = 0; cfk.voice = 0;
        RING_PUBLISH();
        cfk.state = 2;
    }
}
#endif
