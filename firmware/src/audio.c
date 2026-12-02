/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* I2S output (ALNK0 -> external codec) and the
 * audio ISR: per half buffer, blocks of CTL samples: mix_block (fx.c: events ->
 * each synth part -> dist -> level / pan -> sends -> buses -> master) -> 24-bit stereo. */
/* registers: hal/fm1_audio.h */
#define HALF_WORDS (HALF_FRAMES * 2u)
#define DAC_TICKS 544u            /* TIMER4 ticks per I2S frame (24 MHz / 44,117.6 Hz) */
#define CPU_AVG (4096u / HALF_FRAMES)   /* halves the load meter averages: ~93 ms whatever the half */
#define OUT_SHIFT 7               /* Q15 -> 24-bit, -6 dBFS ceiling (M0f ran clean at -18 dBFS) */

static int32_t abuf[2u * HALF_WORDS] __attribute__((aligned(4)));
static uint32_t audio_tight_halves, audio_tight_c1, audio_win_max;      /* halves over 70 % (voice_tight); the longest half since the
                                                         * last 85 AUDIO STATS (cf_backup.c) */

/* diagnostics, kept across resets and UBOOT entry: read with `fm1t memr` */
#define DBG_MAGIC 0x44424731u                       /* "DBG1" */
struct felucca_dbg {
    uint32_t magic, halves, max_us, nested, in_audio, late, timer_irqs, ui_frames;
    uint32_t last_us, cpu_q8, boots;
    uint32_t stage, page, home;           /* where the main loop is (breadcrumbs) */
    uint32_t prev_stage, prev_page, prev_home, prev_rst, prev_frames;   /* as found at boot */
} felucca_dbg __attribute__((section(".noinit")));
#define CR_STAGE(n) (felucca_dbg.stage = (n))     /* the boot breadcrumb (cr_bootguard.h BS_*) */
static volatile uint32_t audio_halves, audio_max_us;
static volatile uint32_t t5_nested_ticks;              /* TIMER4 ticks TIMER5 spent nested in this ISR (main.c) */
static uint32_t audio_cpu_rem;                         /* keep the fractional IIR step: no low-load bias */
/* the last second's audio ISR (ChoralRoot's console `cpu`, the GEEK OUT view): the ISR adds each half's render time
 * (us, TIMER5 nested in it left out) and its whole time (ticks, nested included: what the DMA deadline sees);
 * cpu_window() in the main loop closes a window every second (cpu_last) */
static volatile uint32_t aw_max_us, aw_sum_us, aw_n, aw_max_all;
static volatile uint8_t aw_reset;                /* the UI took the window: the ISR starts a new one (lock-free) */
static struct {
    uint32_t avg_us, max_us, max_all_us, halves, late, ui_max_ms, ui_frames;   /* the last full second */
    uint32_t late0, t0, ui_last, ui_max, ui_n;                                 /* the window being filled */
} cpu_last;
static void cpu_window(uint32_t now_ms)          /* once per UI frame: a frame's period, and the second's close */
{
    uint32_t d = now_ms - cpu_last.ui_last;
    if (cpu_last.ui_last && d > cpu_last.ui_max)
        cpu_last.ui_max = d;
    cpu_last.ui_last = now_ms;
    cpu_last.ui_n++;
    if (now_ms - cpu_last.t0 < 1000u)
        return;
    if (aw_reset)
        return;                                  /* (the ISR has not taken the last one yet: no half since) */
    cr_prof_window();                            /* the ISR's stages (cr_cpu1.h cr_dbg) */
    cpu_last.avg_us = aw_n ? aw_sum_us / aw_n : 0u;
    cpu_last.max_us = aw_max_us;
    cpu_last.max_all_us = aw_max_all / FM1_TICKS_PER_US;
    cpu_last.halves = aw_n;
    aw_reset = 1;
    cpu_last.late = felucca_dbg.late - cpu_last.late0;
    cpu_last.late0 = felucca_dbg.late;
    cpu_last.ui_max_ms = cpu_last.ui_max;
    cpu_last.ui_frames = cpu_last.ui_n;
    cpu_last.ui_max = cpu_last.ui_n = 0;
    cpu_last.t0 = now_ms;
}
#define SCOPE_N 512u
static int16_t scope_buf[SCOPE_N];
static uint32_t scope_w;
/* the output is above -60 dBFS somewhere in the scope's last 23 ms: a flash erase now (storage_hw.c st_erase: 45 ms
 * of silence) is a HOLE in something audible (st_holes: ChoralRoot's 73 DEBUG; its rule is that there are none) */
static uint32_t st_holes;
static int audio_loud(void)
{
    uint32_t i;
    for (i = 0; i < SCOPE_N; i++)
        if (scope_buf[i] > 32 || scope_buf[i] < -32)
            return 1;
    return 0;
}

#if FELUCCA_UAC
static void ua_service_paced(uint32_t t0, int from_isr);              /* main.c */
static inline void ua_isr_service(void)                 /* the recording's endpoint from the render, between blocks */
{
    if (!ua.cap_alt)
        return;                                         /* (not recording: no IRQ-off section) */
    fm1_irq_off();
    if (usb_sie_owner) {
        ua_dbg.isr_busy++;                              /* (we preempted an SIE sequence: not here) */
    } else {
        usb_sie_owner = 1;
        ua_service_paced(fm1_ticks(), 1);
        usb_sie_owner = 0;
    }
    fm1_irq_on();
}
#endif

#if FELUCCA_UAC && defined(CF_UNIT)
#include "cf_usb_audio.c"
#endif

static void audio_usb(int32_t *out, uint32_t n)         /* the block's Q15 to the USB recording */
{
#if FELUCCA_UAC
#if defined(CF_UNIT)
    cf_usb_audio_capture(out, n);
#else
    /* the USB recording's ring (usb_audio_stream.c): the capture frames in (fx.c ua_stage). TIMER5 serves the
     * endpoint nested in this render (main.c): only this short copy goes without IRQs, stream resets and alternate
     * changes included, not the synth and FX work (Melodee's). 0.19: when the host runs ChoralRoot In at 48 kHz the
     * block is resampled first, with the IRQs on (ua_block48: 34 or 35 frames for the 32); at 44.1 kHz that is one
     * test of the rate and the frames go in as they are */
    if (ua_stage_on) {                                  /* (the computer records: else no IRQ-off section at all) */
        const int16_t *st = ua_stage;
        uint32_t fn = n, r48 = ua.r48;
        if (r48) {
            fn = ua_block48(ua_stage, n);
            st = ua.rs_out;
        }
        fm1_irq_off();
        if (usb.up && usb.config && !usb.suspended && !USB_CDC_ON)
            ua_feed(st, fn, r48);
        fm1_irq_on();
    }
#endif
#else
    (void)out;
    (void)n;
#endif
}
static void audio_dac(int32_t *dma, const int32_t *out, uint32_t n)   /* Q15 -> the DAC's 24-bit words, one pass */
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        uint32_t j = 2u * i;
        int32_t l = out[j], r = out[j + 1u];
        if (i & 1u)
            scope_buf[scope_w++ & (SCOPE_N - 1u)] = (int16_t)l;
        if (fx_out_blk) {                               /* Output Clean (fx.c): the 7 bits under the Q15 sample */
            dma[j] = l * (1 << OUT_SHIFT) + out_frac[j];
            dma[j + 1u] = r * (1 << OUT_SHIFT) + out_frac[j + 1u];
        } else {
            dma[j] = l * (1 << OUT_SHIFT);
            dma[j + 1u] = r * (1 << OUT_SHIFT);
        }
    }
}
/* A mixed block: the DAC's copy, USB, Q15 -> 24 bit. dma != out (CoralFlower, cf_fxq.c): the block was mixed apart,
 * so the DAC's half only ever holds final words (after a late interrupt the DMA may already be reading it); they go
 * first, then the USB recording, which the DAC does not wait for (GPT's 0.7.2-rc25). dma == out: in place, the
 * recording first, as before */
static void audio_tail(int32_t *dma, int32_t *out, uint32_t n)
{
    if (fx_usb_fixed)                                   /* Options > USB Level = Fixed: USB took the full level, the */
        usb_fixed_dac(out, n);                          /* DAC (speaker, headphones) gets MASTER's (fx.c) */
    if (dma != out) {
        audio_dac(dma, out, n);
        audio_usb(out, n);
    } else {
        audio_usb(out, n);
        audio_dac(dma, out, n);
    }
}
static void audio_block(int32_t *out, uint32_t n)       /* mix (fx.c), then the tail */
{
    mix_block(out, n);
#ifndef CF_FX_PIPE
    audio_tail(out, out, n);                            /* (CoralFlower: with the next block, fxq_done) */
#endif
}

/* Overload: two halves in a row above 85 % (the render plus TIMER5 nested in it), fade one voice over the
 * next block, and one more each half while it lasts. Keep each part's
 * lowest POLY note and MONO / LEGATO / UNISON lead, as the shared budget does. */
static volatile uint8_t shed_req;
static uint8_t shed_over;                              /* bit k: the half k halves ago was over 85 % */
#define HALF_TICKS (HALF_FRAMES * 1000000u / FS * FM1_TICKS_PER_US)   /* a half (2902 us) */
/* FM1_AUDIO_ACK_LATE 1: the half's pending bit cleared after its render, as every build to 0.18's second did (a
 * build switch, should a unit want the old order: CR_ACK_LATE=1 ./build.sh). 0: before it, see fm1_alnk0_irq */
#ifndef FM1_AUDIO_ACK_LATE
#define FM1_AUDIO_ACK_LATE 0
#endif
#define SHED_TICKS ((HALF_FRAMES * 1000000u / FS) * 85u / 100u * FM1_TICKS_PER_US)   /* 85 % of a half */
static uint32_t shed_count;

/* Match the endpoint timestamp with its nested-IRQ total without masking IRQs.
 * A TIMER5 between the reads invalidates the pair; retry after it returns. */
static inline uint32_t audio_wall_snapshot(uint32_t t0, uint32_t *nested)
{
    uint32_t all, before;
    do {
        before = t5_nested_ticks;
        all = fm1_ticks() - t0;
    } while (before != t5_nested_ticks);
    *nested = before;
    return all;
}

/* end of a half: all = its ticks, TIMER5 nested in it included -> the render alone in us. The deadline sees
 * both, and how far behind its boundary the half started (lag, ChoralRoot: cr_cpu1.h cr_prof_entry; a half that
 * starts 600 us late and renders 2400 is as late as one of 3000); shed after 2 overloaded halves in a row (out of
 * line: keeps the ISR's render loops as they were) */
static __attribute__((noinline)) uint32_t shed_check(uint32_t all, uint32_t lag, uint32_t nested)
{
    shed_over = (uint8_t)(shed_over << 1 | (all + lag > SHED_TICKS));
    if ((shed_over & 3u) == 3u) {
        shed_req = 1;
        CFD_EVENT(CFD_AUDIO, CFD_SHED_REQUEST, nested / FM1_TICKS_PER_US, all, lag);
        CFD_FLASH_CONTEXT(CFD_AUDIO);
    }
    return (all - nested) / FM1_TICKS_PER_US;
}

static void shed_voice(void)
{
    uint32_t p, i;
    voice_t *best = 0;
#ifdef SHED_FIRST
    if (SHED_FIRST()) {                                /* (a sound of the firmware's own that can go first: cf_fx.c) */
        CFD_EVENT(CFD_AUDIO, CFD_SHED, 0, voice_kills, shed_count); /* boot sound or outgoing-patch tail */
        return;
    }
#endif
#if CF_VLOAD
    uint32_t part = 0, slot = 0, reason = 0;
    best = voice_shed_victim(&part, &slot, &reason);
    if (best) {
        const engine_t *e = ENGINES[trk[part].engine];
        uint32_t detail = reason | part << 4 | slot << 7 | (uint32_t)e->oneshot << 11 |
            (uint32_t)e->ownenv << 12 | trk_vmode(&trk[part]) << 13 | (e->level ? 1u << 15 : 0u);
        CFD_EVENT(CFD_AUDIO, CFD_SHED, detail,
            best->note | (uint32_t)best->gate << 8 | (uint32_t)best->stage << 16 | (uint32_t)trk[part].engine << 24,
            e->level ? e->level(&trk[part], best) : best->env);
        voice_kill(best);
        shed_count++;
    }
#else
    for (p = 0; p < NPART; p++)
        for (i = 0; i < NVOICE; i++) {
            voice_t *v = &trk[p].v[i];
            if (v->active && !v->gate && v->stage != 4u && (!best || v->env < best->env))
                best = v;
        }
    if (best) {
        CFD_EVENT(CFD_AUDIO, CFD_SHED, 1, best->note | (uint32_t)best->gate << 8 | (uint32_t)best->stage << 16, best->env);
        voice_kill(best);
        shed_count++;
        return;
    }
    for (p = 0; p < NPART; p++) {
        const track_t *t = &trk[p];
        uint32_t mode = trk_vmode(t), low = mode == V_POLY ? lowest_held(t) : 0u;
        for (i = 0; i < NVOICE; i++) {
            voice_t *v = &trk[p].v[i];
            if (v->active && v->gate && v->stage != 4u &&
                ((mode == V_POLY && i != low) || (mode != V_POLY && i > 0u))) {
                if (!best || v->age < best->age)
                    best = v;
            }
        }
    }
    if (best) {
        CFD_EVENT(CFD_AUDIO, CFD_SHED, 3, best->note | (uint32_t)best->gate << 8 | (uint32_t)best->stage << 16, best->env);
        voice_kill(best);
        shed_count++;
    }
#endif
}

#if CF_EVENT_DIAG && CF_VLOAD
/* Peak wall+entry-lag in each second, paired with the measured part costs and
 * actual voice types. The generic gate/envelope alone cannot classify drums.
 * The complete hook cost (including its rare voice scan) is measured separately. */
static void audio_diag_peak(uint32_t wall, uint32_t lag, uint32_t nested)
{
    uint32_t start = fm1_ticks(), age = start - cf_diag.t0;
    if (!CFD_ACTIVE || age >= CFD_SECONDS * 1000000u * FM1_TICKS_PER_US) return;
    volatile cf_diag_second_t *s = &cf_diag.second[age / (1000000u * FM1_TICKS_PER_US)];
    uint32_t first = cf_diag.parts_generation != cf_diag.generation;
    if (first) cf_diag.parts_generation = cf_diag.generation;
    if (first || wall + lag > s->wall + s->lag) {
        s->peak_at = age; s->wall = wall; s->lag = lag; s->nested = nested;
        for (uint32_t p = 0; p < NPART; p++) {
            track_t *t = &trk[p];
            const engine_t *e = ENGINES[t->engine];
            uint32_t active = 0, gated = 0;
            for (uint32_t i = 0; i < NVOICE; i++) {
                active += t->v[i].active && t->v[i].stage != 4u;
                gated += t->v[i].active && t->v[i].gate && t->v[i].stage != 4u;
            }
            s->part_us[p] = vl_us[p];
            s->part_voices[p] = active | gated << 5 | trk_vmode(t) << 10 | (uint32_t)e->oneshot << 12 |
                (uint32_t)e->ownenv << 13 | (uint32_t)t->engine << 14;
            if (first) CFD_EVENT(CFD_AUDIO, CFD_PART, p | (uint32_t)t->engine << 4 |
                trk_vmode(t) << 9 | (uint32_t)e->oneshot << 11 | (uint32_t)e->ownenv << 12,
                t->preset | (uint32_t)t->user << 8, trk_nvoice(t));
        }
    }
    uint32_t cost = fm1_ticks() - start;
    if (cost > cf_diag.max_audio_hook) cf_diag.max_audio_hook = cost;
}
#endif

void fm1_alnk0_irq(void)                       /* via isr_alnk0 (hal/fm1_isr.S) */
{
#ifdef CFR_AUDIO_BEGIN
    CFR_AUDIO_BEGIN();
#endif
    uint8_t p;
    uint32_t t0;
    felucca_dbg.in_audio = 1;                   /* first: TIMER5 nests from here on (main.c) */
    p = fm1_audio_pending();
    t0 = fm1_ticks();
#if CF_EVENT_DIAG
    cf_diag_poll();
#endif
    t5_nested_ticks = 0;
    fm1_audio_ack_aux(p);
    if (p & FM1_AUDIO_HALF) {
        uint32_t half, b, us, lag, wall, wall_t5;
#if CF_EVENT_DIAG
        uint32_t diag_late = 0, diag_behind = 0;
#endif
        int32_t *o;
        /* THE PENDING BIT IS CLEARED BEFORE THE RENDER (0.18's third build). Cleared after it, as before, a half
         * that ended after its boundary took the next boundary's interrupt with it: one bit, set again during the
         * render, then cleared. Nobody rendered the next half, and the DAC played the one from two halves before
         * again: 2.9 ms of old sound spliced in, a pop in anything sustained (a reverb tail, a delay's repeats),
         * once for every half counted late. Cleared here, the boundary that passes during a late render keeps its
         * interrupt: the ISR runs again as it returns, the late half's last block was written long before the DAC
         * got to it (the DAC needs block k 726 us x k after the boundary), and nothing is heard until the ISR is
         * 2.1 ms behind (cr_dbg.stale counts that) */
#if !FM1_AUDIO_ACK_LATE
        fm1_audio_ack_half();
#endif
        half = fm1_audio_free_half();
        o = &abuf[half * HALF_WORDS];
        lag = cr_prof_entry(t0, HALF_TICKS);
        if (shed_req) {
            shed_req = 0;
            shed_voice();
        }
        for (b = 0; b < HALF_FRAMES; b += CTL) {
#if FELUCCA_UAC
            ua_isr_service();                   /* before each block (at most every 250 us): main.c */
#endif
#ifdef FM1_INPUT_LAT
            kb_out_tick = t0 + (HALF_FRAMES + b) * DAC_TICKS;   /* when this block plays (seq.c kb_lat) */
#endif
            audio_block(o + 2u * b, CTL);
#ifdef CF_FX_PIPE
            if (b + CTL >= HALF_FRAMES)
                fxq_done();                             /* (the half's last block: its chain here, on core 0) */
#endif
#if CF_EVENT_DIAG
            if (CFD_ACTIVE) {
                /* Completion of each actual block, not all/4. The boundary lag
                 * is still cr_prof_entry's estimate: this is deadline risk,
                 * not a direct observation of a stale DMA sample. */
                uint32_t elapsed = fm1_ticks() - t0 + lag;
                uint32_t deadline = (HALF_FRAMES + b) * DAC_TICKS * FM1_TICKS_PER_US / 24u;
                if (elapsed > deadline) {
                    diag_late |= 1u << (b / CTL);
                    if (elapsed - deadline > diag_behind) diag_behind = elapsed - deadline;
                }
            }
#endif
        }
#if FM1_AUDIO_ACK_LATE
        fm1_audio_ack_half();
#endif
        cr_prof_half();                                 /* the half's stages (cr_cpu1.h): core 1's wait is in the
                                                         * half's time, so the meter and the shed see it */
        audio_halves++;
        {
            uint32_t all = audio_wall_snapshot(t0, &wall_t5);
            us = shed_check(all, lag, wall_t5);
            wall = all;
            if (aw_reset) {                             /* cpu_window took the last second */
                aw_max_us = aw_sum_us = aw_n = aw_max_all = 0;
                aw_reset = 0;
            }
            if (all > aw_max_all)
                aw_max_all = all;
        }
        if (us > audio_max_us)
            audio_max_us = us;
        if (us > aw_max_us)
            aw_max_us = us;
        aw_sum_us += us;
        aw_n++;
        {
            uint32_t load = song.cpu_q8 * (CPU_AVG - 1u) + (us * 256u) / (HALF_FRAMES * 1000000u / FS) + audio_cpu_rem;
            song.cpu_q8 = load / CPU_AVG;
            audio_cpu_rem = load % CPU_AVG;
        }
        if (fm1_audio_free_half() != half) {
            CFD_EVENT(CFD_AUDIO, CFD_AUDIO_LATE, 0, wall, lag);
            CFD_FLASH_CONTEXT(CFD_AUDIO);
            felucca_dbg.late++;                         /* the DMA moved on while we rendered */
            cr_prof_whole(us, 1, wall, wall_t5, HALF_TICKS);   /* (ChoralRoot's worst cases, cr_cpu1.h) */
        } else {
            cr_prof_whole(us, 0, wall, wall_t5, HALF_TICKS);
        }
        felucca_dbg.halves++;
        felucca_dbg.last_us = us;
        voice_tight = (uint8_t)(us * 10u > (HALF_FRAMES * 1000000u / FS) * 7u);   /* (over 70 %: voice.c) */
        audio_win_max = us > audio_win_max ? us : audio_win_max;
#if CF_VLOAD
        vl_half(us, FM1_TICKS_PER_US);                  /* (voice.c: the next half's voices count from it) */
#if CR_CPU1
        if (cr_dualcore_active()) {                     /* each core its own: core 0's time without its wait for core
                                                         * 1, core 1's its parts and the effects chain it ran */
            uint32_t q, c1 = vl_fx;
            for (q = 0; q < NPART; q++)
                c1 += (CR_C1_PARTS >> q & 1u) ? vl_us[q] : 0u;
            voice_tight = (uint8_t)((us > vl_wait ? us - vl_wait : 0u) * 10u > (HALF_FRAMES * 1000000u / FS) * 7u);
            voice_tight_c1 = (uint8_t)(c1 * 10u > (HALF_FRAMES * 1000000u / FS) * 7u);
        }
#endif
#endif
        audio_tight_halves += voice_tight;              /* (cf_backup.c 85 AUDIO STATS) */
        audio_tight_c1 += voice_tight_c1;
        if (us > felucca_dbg.max_us)
            felucca_dbg.max_us = us;
        felucca_dbg.cpu_q8 = song.cpu_q8;
#if CF_EVENT_DIAG
#if CF_VLOAD
        audio_diag_peak(wall, lag, wall_t5);
#endif
        if (diag_late) {
            CFD_EVENT(CFD_AUDIO, CFD_BLOCK_LATE, diag_late, diag_behind, wall_t5);
            CFD_FLASH_CONTEXT(CFD_AUDIO);
        }
        if (CFD_ACTIVE) {
            uint32_t age = fm1_ticks() - cf_diag.t0;
            if (age >= cf_diag.health_at) {
                cf_diag.health_at = age + 500000u * FM1_TICKS_PER_US;
                CFD_EVENT(CFD_AUDIO, CFD_AUDIO_STATE, song.cpu_q8, felucca_dbg.halves, cr_dbg.stale);
            }
        }
#endif
    }
    felucca_dbg.in_audio = 0;
#ifdef CFR_AUDIO_END
    CFR_AUDIO_END();
#endif
}
extern void isr_alnk0(void);

static void audio_init(void)                   /* codec and ALNK0 bring-up (fm1_audio.h) */
{
    uint32_t i;
    for (i = 0; i < 2u * HALF_WORDS; i++)
        abuf[i] = 0;
    fm1_audio_init(abuf, HALF_WORDS, isr_alnk0, 3);
}
