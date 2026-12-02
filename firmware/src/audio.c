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
static volatile uint32_t t5_nested_ticks;       /* TIMER5 ticks nested inside the core0 audio ISR */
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

#if CF_KICK_TRACE
static uint32_t cfk_release_stamp(uint32_t *queued)
{
#if FELUCCA_UAC
    /* TIMER5 may consume or reset the FIFO. Read a coherent producer and
     * consumer pair without changing the caller's interrupt state. */
    const volatile uint32_t *consumer = &ua.cr, *producer = &ua.cw;
    uint32_t read, written, stamp;
    do {
        read = *consumer;
        written = *producer;
        stamp = fm1_ticks();
    } while (read != *consumer || written != *producer);
    *queued = written - read;
    return stamp;
#else
    *queued = 0;
    return fm1_ticks();
#endif
}

static void cfk_published(uint32_t stamp, uint32_t nested)
{
    cfk_publication_t *p = &cfk_publications[cfk.pub_next];
    p->frame = cfk.frames;
    p->block = (uint8_t)cfk.block;
    p->elapsed = stamp - cfk.half_start + cfk.entry_lag;
    p->deadline = (HALF_FRAMES + cfk.block * CTL) * DAC_TICKS * FM1_TICKS_PER_US / 24u;
    p->lag = cfk.entry_lag;
    p->nested = nested;
    p->worker = cf_c1.busy_total - cfk.worker_at;
    p->wait = cf_c1.wait_total - cfk.wait_at;
    p->layout = (uint8_t)(cfk.block_layout ? cfk.block_layout : 8u);
    cfk.worker_at = cf_c1.busy_total;
    cfk.wait_at = cf_c1.wait_total;
    cfk.pub_stamp = stamp;
    cfk.pub_next = (cfk.pub_next + 1u) & (CFK_PUBLICATIONS - 1u);
    if (cfk.pub_count < CFK_PUBLICATIONS) cfk.pub_count++;
    cfk.block++;
    cfk.half_hook += fm1_ticks() - stamp;
}
#endif

static uint32_t audio_block(int32_t *dma, uint32_t n)       /* one control block, up to CTL frames */
{
#ifdef CF_UNIT
    /* ALNK can already be reading this half after an interrupt delay. Its RAM
     * must hold only final-format words, even while USB or FX are running. */
    static int32_t out[2u * CTL] __attribute__((section(".pool")));
#else
    int32_t *out = dma;
#endif
    uint32_t i;
    mix_block(out, n);
#if CF_KICK_TRACE
    /* The worker has joined. Attribute an unmarked disappearance only when the
     * exact lane/slot and the drum engine itself establish natural expiry. */
    if (cfk.voice && !cfk.voice->active) {
        const drum_lane_t *lane = drum_lane_of(&trk[DRUM_PART0], cfk.voice);
        cfk_end(lane && !drum_live(lane) ? CK_NATURAL : CK_UNKNOWN,
                CFK_DETAIL(CK_OWNER, DRUM_PART0, cfk.target), 0, 0, 0, 0);
    }
#endif
    if (fx_usb_fixed)                                   /* Options > USB Level = Fixed: USB took the full level, the */
        usb_fixed_dac(out, n);                          /* DAC (speaker, headphones) gets MASTER's (fx.c) */
    /* ALNK can start reading this block while the USB FIR or trace runs. */
    uint32_t ordinary_frames = n;
#if CF_KICK_TRACE
    int snare_trace = n && cfk.state == 1u && cfk.target == 38u;
    if (snare_trace) ordinary_frames--;
#endif
    for (i = 0; i < ordinary_frames; i++) {
        if (i & 1u)
            scope_buf[scope_w++ & (SCOPE_N - 1u)] = (int16_t)out[2u * i];
        uint32_t j = 2u * i;
        dma[j] = out[j] * (1 << OUT_SHIFT) + (fx_out_blk ? out_frac[j] : 0);
        dma[j + 1u] = out[j + 1u] * (1 << OUT_SHIFT) + (fx_out_blk ? out_frac[j + 1u] : 0);
    }
    uint32_t published = 0;
#if CF_EVENT_DIAG || defined(CF_PROFILE_DMA_BLOCKS) || CF_KICK_TRACE
#ifndef CF_PROFILE_DMA_BLOCKS
    if (CFD_ACTIVE
#if CF_KICK_TRACE
        || snare_trace
#endif
       )
#endif
    {
        __asm__ volatile("" ::: "memory"); /* DMA stores precede the timer sample. */
#if CF_KICK_TRACE
        if (snare_trace) {
            /* Compute outside the mask. Only the last stereo store, its
             * timestamp and nested counter must stay on the same IRQ edge. */
            uint32_t j = 2u * i;
            if (i & 1u) scope_buf[scope_w++ & (SCOPE_N - 1u)] = (int16_t)out[j];
            int32_t left = out[j] * (1 << OUT_SHIFT) + (fx_out_blk ? out_frac[j] : 0);
            int32_t right = out[j + 1u] * (1 << OUT_SHIFT) + (fx_out_blk ? out_frac[j + 1u] : 0);
            fm1_irq_off();
            dma[j] = left;
            dma[j + 1u] = right;
            __asm__ volatile("" ::: "memory");
            published = fm1_ticks();
            uint32_t nested = t5_nested_ticks;
            fm1_irq_on();
            cfk_published(published, nested);
        } else
#endif
            published = fm1_ticks();
    }
#endif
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
#endif
#if CF_KICK_TRACE
    if (cfk.state == 1u) {
        cfk.wrong_pattern += !sqp.on || sqp.pat != 0;
        cfk.layout |= cfk.block_layout ? cfk.block_layout : 8u;
        cfk.block_layout = 0;
        cfk_advance(n);
    }
#endif
    return published;
}

/* Keep the current victim ordering. The DMA guard measures time on the audio critical path. */
static volatile uint8_t shed_req;
#ifndef CF_PROFILE_DMA_BLOCKS
static uint8_t shed_over;                              /* legacy two-half guard without per-block timestamps */
#endif
#ifdef CF_PROFILE_DMA_BLOCKS
#define HALF_TICKS (HALF_FRAMES * DAC_TICKS * FM1_TICKS_PER_US / 24u)
#else
#define HALF_TICKS (HALF_FRAMES * 1000000u / FS * FM1_TICKS_PER_US)
#endif
/* FM1_AUDIO_ACK_LATE 1: the half's pending bit cleared after its render, as every build to 0.18's second did (a
 * build switch, should a unit want the old order: CR_ACK_LATE=1 ./build.sh). 0: before it, see fm1_alnk0_irq */
#ifndef FM1_AUDIO_ACK_LATE
#define FM1_AUDIO_ACK_LATE 0
#endif
#define SHED_TICKS ((HALF_FRAMES * 1000000u / FS) * 85u / 100u * FM1_TICKS_PER_US)   /* 85 % of a half */
static uint32_t shed_count;
#ifdef CF_PROFILE_DMA_BLOCKS
/* Carry at most four halves' 15% reserve (~1.74 ms). Charge actual occupancy,
 * including nested IRQs, against the admission target. Entry lag is a real
 * deadline risk but is not time occupied by this ISR for a second time. */
#define SHED_MARGIN (HALF_TICKS - SHED_TICKS)
#define SHED_CREDIT_MAX (4u * SHED_MARGIN)
#ifdef VL_TARGET
#define SHED_WORK_TARGET (VL_TARGET * FM1_TICKS_PER_US)
#else
#define SHED_WORK_TARGET SHED_TICKS
#endif
/* These site numbers also identify the evidence in diagnostic command 87.
 * For a reserve request it is the credit before charging the trigger half.
 * For a DMA block it is the elapsed time at publication, including entry lag. */
enum { SHED_RESERVE = 12, SHED_ENTRY, SHED_MISSED, SHED_DMA0, SHED_CONFIRMED0 = SHED_DMA0 + HALF_FRAMES / CTL };
static uint8_t shed_deferred;
static int32_t shed_credit = SHED_CREDIT_MAX;
static uint32_t shed_evidence, shed_first_ticks = HALF_TICKS * CTL / HALF_FRAMES;

static void shed_occupancy(uint32_t all, uint32_t lag)
{
    int32_t before = shed_credit;
    /* Saturation bounds both a quiet run's credit and a stalled IRQ's debt.
     * Time below budget repays old debt before building fresh credit. */
    int64_t balance = (int64_t)before + SHED_WORK_TARGET - all;
    if (balance >= SHED_CREDIT_MAX) {
        shed_credit = SHED_CREDIT_MAX;
        shed_deferred = 0;
    } else if (balance < -(int64_t)SHED_CREDIT_MAX) {
        shed_credit = -(int32_t)SHED_CREDIT_MAX;
    } else {
        shed_credit = (int32_t)balance;
    }
    if (!shed_req && all > SHED_WORK_TARGET && shed_credit <= 0 &&
        (lag > SHED_TICKS || all > SHED_TICKS - lag)) {
        shed_req = SHED_RESERVE;
        shed_evidence = before > 0 ? (uint32_t)before : 0u;
    }
}
#endif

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
 * starts 600 us late and renders 2400 finishes as late as one of 3000). */
static __attribute__((noinline)) uint32_t shed_check(uint32_t all, uint32_t lag, uint32_t nested)
{
#ifdef CF_PROFILE_DMA_BLOCKS
    shed_occupancy(all, lag);
    if (shed_req) {
#else
    shed_over = (uint8_t)(shed_over << 1 | (all + lag > SHED_TICKS));
    if ((shed_over & 3u) == 3u) {
        shed_req = 1;
#endif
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
#ifdef CF_PROFILE_DMA_BLOCKS
    /* Reserve debt can request work reduction before a DAC block is late.
     * A release or extra unison is eligible; leave the musical attacks to
     * the entry, missed-boundary and actual DMA deadline guards. */
    if (best && reason != 4u &&
        (shed_req == SHED_RESERVE || shed_req >= SHED_CONFIRMED0)) return;
#endif
    if (best) {
        const engine_t *e = ENGINES[trk[part].engine];
        uint32_t detail = reason | part << 4 | slot << 7 | (uint32_t)e->oneshot << 11 |
            (uint32_t)e->ownenv << 12 | trk_vmode(&trk[part]) << 13 | (e->level ? 1u << 15 : 0u);
        CFD_EVENT(CFD_AUDIO, CFD_SHED, detail,
            best->note | (uint32_t)best->gate << 8 | (uint32_t)best->stage << 16 | (uint32_t)trk[part].engine << 24,
            e->level ? e->level(&trk[part], best) : best->env);
#if CF_KICK_TRACE
#ifdef CF_PROFILE_DMA_BLOCKS
        CK_RELEASE(best, CK_DEADLINE, CFK_DETAIL(shed_req, part, best->note), reason, shed_evidence);
#else
        CK_RELEASE(best, CK_DEADLINE, CFK_DETAIL(0u, part, best->note), reason, 0);
#endif
#endif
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
#if CF_KICK_TRACE
    int snare_timing = cfk.state == 1u && cfk.target == 38u;
    if (snare_timing) {
        fm1_irq_off();
        t5_nested_ticks = 0;
        t0 = fm1_ticks();
        fm1_irq_on();
    } else
#endif
        t0 = fm1_ticks();
#if CF_EVENT_DIAG
    cf_diag_poll();
#endif
#if CF_KICK_TRACE
    if (!snare_timing)
#endif
        t5_nested_ticks = 0;
#if CF_CORE1
    cf_c1.saved_ticks = 0;
#endif
    fm1_audio_ack_aux(p);
    if (p & FM1_AUDIO_HALF) {
        uint32_t half, b, us, lag, wall, wall_t5;
#if CF_EVENT_DIAG || defined(CF_PROFILE_DMA_BLOCKS)
        uint32_t diag_late = 0;
#endif
#if CF_EVENT_DIAG
        uint32_t diag_behind = 0;
#endif
        int32_t *o;
        /* THE PENDING BIT IS CLEARED BEFORE THE RENDER (0.18's third build). Cleared after it, as before, a half
         * that ended after its boundary took the next boundary's interrupt with it: one bit, set again during the
         * render, then cleared. Nobody rendered the next half, and the DAC played the one from two halves before
         * again: 2.9 ms of old sound spliced in, a pop in anything sustained (a reverb tail, a delay's repeats),
         * once for every half counted late. Cleared here, the boundary that passes during a late render keeps its
         * interrupt: the ISR runs again as it returns. The DAC starts block k about 726 us x k after the boundary;
         * a late half can still publish every block in time. */
#if !FM1_AUDIO_ACK_LATE
        fm1_audio_ack_half();
#endif
        half = fm1_audio_free_half();
        o = &abuf[half * HALF_WORDS];
#ifdef CF_PROFILE_DMA_BLOCKS
        uint32_t stale_at_entry = cr_dbg.stale;
        int acted = 0, confirm = 0;
#endif
        lag = cr_prof_entry(t0, HALF_TICKS);
#ifdef CF_PROFILE_DMA_BLOCKS
        if (cr_dbg.stale != stale_at_entry) {
            shed_req = SHED_MISSED;
            shed_evidence = cr_dbg.stale - stale_at_entry;
        } else if (lag && (lag >= SHED_TICKS || shed_first_ticks >= SHED_TICKS - lag)) {
            shed_req = SHED_ENTRY;
            shed_evidence = lag + shed_first_ticks;
        }
#endif
#if CF_KICK_TRACE
        if (cfk.state == 1u) {
            cfk.busy = cf_c1.busy_total; cfk.wait = cf_c1.wait_total;
            if (cfk.target == 38u) {
                cfk.worker_at = cfk.busy;
                cfk.wait_at = cfk.wait;
                cfk.half_start = t0;
                cfk.entry_lag = lag;
                cfk.block = 0;
            }
            cfk.jobs = cf_c1.jobs; cfk.v0 = cf_c1.voices0; cfk.v1 = cf_c1.voices1;
            cfk.layout = 0; cfk.half_hook = cfk.dry_hook = 0;
        }
#endif
#ifdef CF_PROFILE_DMA_BLOCKS
        /* Only the first soft request after repaying the full reserve may
         * wait for fresh block costs. A cheap first block cannot perpetually
         * defer a loss on a pattern whose later blocks exceed the budget. */
        confirm = shed_req == SHED_RESERVE && !shed_deferred;
        if (confirm) shed_deferred = 1;
        if (shed_req && !confirm) {
#else
        if (shed_req) {
#endif
            shed_voice();
#ifdef CF_PROFILE_DMA_BLOCKS
            acted = 1;
#endif
            shed_req = 0;
        }
        for (b = 0; b < HALF_FRAMES; b += CTL) {
#if FELUCCA_UAC
            ua_isr_service();                   /* before each block (at most every 250 us): main.c */
#endif
#ifdef FM1_INPUT_LAT
            kb_out_tick = t0 + (HALF_FRAMES + b) * DAC_TICKS;   /* when this block plays (seq.c kb_lat) */
#endif
#ifdef VOICE_BUDGET_AFTER_BLOCK
            if (voice_pool.bundled)
                voice_budget_before_block(fm1_ticks() - t0 + lag, b, FM1_TICKS_PER_US);
#endif
#if defined(CF_UNIT) && CF_CORE1 && CF_VLOAD
            cv_job.can_defer = 1;
#endif
            uint32_t published = audio_block(o + 2u * b, CTL);
            (void)published;
#if CF_EVENT_DIAG || defined(CF_PROFILE_DMA_BLOCKS)
#ifndef CF_PROFILE_DMA_BLOCKS
            if (CFD_ACTIVE)
#endif
            {
                /* Last sample published versus the start of the block at the
                 * DAC. A miss is deadline risk, not proof of audible silence. */
                uint32_t elapsed = published - t0 + lag;
#ifdef CF_PROFILE_DMA_BLOCKS
                /* USB capture is outside this block's DAC deadline, but it
                 * consumes CPU time before the next block can start. */
                uint32_t work_elapsed = elapsed;
#if FELUCCA_UAC
                if (ua.cap_alt)
                    work_elapsed = fm1_ticks() - t0 + lag;
#endif
#endif
                uint32_t deadline = (HALF_FRAMES + b) * DAC_TICKS * FM1_TICKS_PER_US / 24u;
#ifdef CF_PROFILE_DMA_BLOCKS
                if (!b) shed_first_ticks = elapsed - lag;
                if (elapsed >= deadline - SHED_MARGIN) {
                    /* The current block is published. React before computing
                     * the next block, at most once per half. A near miss on
                     * the final block transfers the request to the next entry. */
                    if (b + CTL == HALF_FRAMES || !acted) {
                        confirm = 0;
                        shed_req = SHED_DMA0 + b / CTL;
                        shed_evidence = elapsed;
                        if (b + CTL < HALF_FRAMES) {
                            shed_voice();
                            shed_req = 0;
                            acted = 1;
                        }
                    }
                } else if (confirm && b + CTL < HALF_FRAMES &&
                           work_elapsed - lag > SHED_WORK_TARGET / (HALF_FRAMES / CTL) * (b / CTL + 1u)) {
                    shed_req = SHED_CONFIRMED0 + b / CTL;
#if CF_KICK_TRACE
                    /* Both fields fit in microseconds. Only form them for a
                     * live probe; neither participates in the timing decision. */
                    if (cfk.voice) {
                        uint32_t current = (work_elapsed - lag) / FM1_TICKS_PER_US;
                        if (current > 65535u) current = 65535u;
                        shed_evidence = (current << 16) | (shed_evidence / FM1_TICKS_PER_US);
                    }
#endif
                    shed_voice();
                    shed_req = 0;
                    acted = 1;
                    confirm = 0;
                }
#endif
                if (elapsed > deadline) {
                    diag_late |= 1u << (b / CTL);
#if CF_EVENT_DIAG
                    if (elapsed - deadline > diag_behind) diag_behind = elapsed - deadline;
#endif
                }
#ifdef VOICE_BUDGET_AFTER_BLOCK
                voice_budget_after_block(work_elapsed, b + CTL, FM1_TICKS_PER_US);
#endif
            }
#endif
#if defined(CF_UNIT) && CF_CORE1 && CF_VLOAD
            /* Timestamp the published DAC samples first. Charge the join to this half. */
            cv_job.can_defer = 0;
            cf_reverb_join();
#endif
        }
#if FM1_AUDIO_ACK_LATE
        fm1_audio_ack_half();
#endif
#ifdef CF_PROFILE_DMA_BLOCKS
        if (diag_late) cr_dbg.stale++;
#endif
#ifdef CF_PROFILE_DMA_BLOCKS
        if (confirm) shed_req = 0;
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
#if CF_VLOAD
#if CF_CORE1
        cf_c1.irq_us = wall_t5 / FM1_TICKS_PER_US;
        cf_c1.last_wall_us = wall / FM1_TICKS_PER_US;
#ifdef VOICE_BUDGET_AFTER_BLOCK
        voice_pool.last_half_us = cf_c1.last_wall_us + lag / FM1_TICKS_PER_US;
#endif
        cf_c1.last_serial_us = us + cf_c1.saved_ticks / FM1_TICKS_PER_US;
        cf_c1.wall_total += cf_c1.last_wall_us;
        cf_c1.serial_total += cf_c1.last_serial_us;
        vl_half(us, FM1_TICKS_PER_US);
#if CF_KICK_TRACE
        if (cfk.state == 1u) {
            uint32_t t = fm1_ticks();
            cfk.history[0] = cfk.history[1];
            if (cfk.layout & 64u) memcpy(cfk.last_prices, cfk.prices, sizeof cfk.prices);
            cfk_half_t *h = &cfk.history[1];
            h->wall = wall; h->lag = lag; h->nested = wall_t5;
            h->worker = cf_c1.busy_total - cfk.busy; h->wait = cf_c1.wait_total - cfk.wait;
            h->layout = cfk.layout | (cf_c1.jobs - cfk.jobs) << 8 |
                (cf_c1.voices0 - cfk.v0) << 16 | (cf_c1.voices1 - cfk.v1) << 24;
            for (uint32_t i = 0; i < 4; i++) h->part_us[i] = vl_us[i];
            uint32_t used = cfk.half_hook + cfk.dry_hook + (fm1_ticks() - t);
            h->hook = used;
            if (used > cfk.max_ticks) cfk.max_ticks = used;
        }
#endif
#else
        vl_half(us, FM1_TICKS_PER_US);
#endif                  /* (voice.c: the next half's voices count from it) */
#endif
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
#ifdef CF_PROFILE_DMA_BLOCKS
    shed_req = shed_deferred = 0;
    shed_credit = SHED_CREDIT_MAX;
    shed_first_ticks = HALF_TICKS * CTL / HALF_FRAMES;
#endif
    for (i = 0; i < 2u * HALF_WORDS; i++)
        abuf[i] = 0;
    fm1_audio_init(abuf, HALF_WORDS, isr_alnk0, 3);
}
