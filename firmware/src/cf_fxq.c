/* SPDX-License-Identifier: GPL-3.0-only */
/* CoralFlower: the audio ISR's block (coralflower.c, the emulator's emu_firmware.h): the player first, then the mix.
 * CF_FX_PIPE: the effects chain one block behind the mix. A block's mix waits in fxq while the next block's events
 * and parts run; core 1 runs its chain at the start of the next block's job (fx.c c1_parts_job), beside core 0's
 * own parts; then core 0 runs its MASTER, the click and the tail (audio.c audio_tail). Each block gets the same work
 * in the same order, so the samples are one core's; the half's last block is finished at its end (audio.c), its
 * chain on core 0. Without a job (one core, a block that does not split) core 0 runs the chain itself, in fxq_done.
 * 0.7.2-rc42: core 0 finishes the waiting block (MASTER, the click, the tail: DAC words, the USB recording) while it
 * waits for core 1 (fx.c mix_parts_split, fxq_early), as soon as core 1's chain is done: that work no longer follows
 * the join. Same work, same order of MASTER's own state, so the samples stay bit for bit */
#ifdef CF_FX_PIPE
#ifdef FM1_C1_SYNC
#define FXQ_SYNC() FM1_C1_SYNC()                        /* (the cores share the caches: the chain's samples before its
                                                         * flag, the flag before core 0 reads them) */
#else
#define FXQ_SYNC() __asm__ volatile("" ::: "memory")
#endif
static void audio_tail(int32_t *dma, int32_t *out, uint32_t n);   /* (audio.c) */
static int32_t fxq_l[CTL], fxq_r[CTL];
static int32_t fxq_fin[2u * CTL];                      /* MASTER's Q15 apart from the DAC's half (audio_tail) */
static int32_t *fxq_out;
static uint32_t fxq_n;
static volatile uint8_t fxq_on, fxq_fx;                /* a block waits; its chain has run */
static void fxq_chain(void)
{
#if CF_VLOAD
    uint32_t t0 = VL_NOW();
#endif
    cf_fx_chain(fxq_l, fxq_r, fxq_n);
    FXQ_SYNC();
    fxq_fx = 1;
#if CF_VLOAD
    vl_fx_ticks += VL_NOW() - t0;                       /* (voice.c vl_room: core 1's own work besides its parts) */
#endif
}
static void fxq_c1(void)
{
    if (fxq_on && !fxq_fx)
        fxq_chain();
}
static void fxq_finish(void)                            /* the waiting block, its chain run: MASTER, click, tail */
{
    out_master(fxq_fin, fxq_l, fxq_r, (const int32_t *)0, fxq_n);
    cf_click_mix(fxq_fin, fxq_n);
    audio_tail(fxq_out, fxq_fin, fxq_n);
    fxq_on = 0;
}
static void fxq_early(void)                             /* core 0 beside core 1's job: if its chain is done, finish */
{
    if (fxq_on && fxq_fx) {
        FXQ_SYNC();
        fxq_finish();
    }
}
static void fxq_done(void)                              /* the waiting block: its chain if not run yet, MASTER, tail */
{
    if (!fxq_on)
        return;
    if (!fxq_fx)
        fxq_chain();
    CR_PROF(CRP_FXC);
    fxq_finish();
}
#endif

static void mix_block(int32_t *out, uint32_t n)
{
    CR_PROF_START();
    cf_audio_block(n);
    CR_PROF(CRP_EVQ);                                   /* (cr_cpu1.h: CoralFlower's events, apart from the parts') */
    fx_mix_block(out, n);
#ifdef CF_FX_PIPE
    fxq_done();                                         /* (the last block's: its chain ran on core 1 meanwhile) */
    {
        uint32_t i;
        for (i = 0; i < n; i++) {
            fxq_l[i] = mix_l[i];
            fxq_r[i] = mix_r[i];
        }
        fxq_out = out;
        fxq_n = n;
        fxq_fx = 0;
        fxq_on = 1;
    }
#else
    cf_click_mix(out, n);
#endif
    CR_PROF(CRP_MASTER);
}
