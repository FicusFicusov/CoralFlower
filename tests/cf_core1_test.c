/* SPDX-License-Identifier: GPL-3.0-only */
/* Real FM/VA kernels on a pthread worker. Compare PCM and voice coverage with
 * the serial run AND the pre-change build. Host cadence is not hardware FPS.
 * Args: serial|parallel|gated|refuse|nostart|partial preset output.pcm */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int host_run(void (*fn)(uint32_t), uint32_t arg);
static int host_wait(void);
static void host_hold(void);
#ifndef CF_CORE1_LEGACY_BASELINE
static void check_fm_workspace(const int32_t *sum, uint32_t core);
#define FM6_TAP(sum, n) check_fm_workspace(sum, core)
#endif
#define CR_C1_HOST_RUN host_run
#define CR_C1_HOST_WAIT host_wait
#define CR_C1_HOST_HOLD host_hold
#include "../tools/emu/web/emu_web.c"

#ifndef CF_CORE1_LEGACY_BASELINE
/* A scheduler may serialize two healthy pthreads. Check the buffer actually
 * used by each render even when the kernels never overlap in this run. */
static void check_fm_workspace(const int32_t *sum, uint32_t core)
{
    if (core >= sizeof fm6_scr / sizeof fm6_scr[0] || sum != fm6_scr[core].sum) {
        fprintf(stderr, "FM render used the wrong scratch buffer for core %u\n", core);
        exit(3);
    }
}
#endif

static unsigned checks, failed, frames, signal_frames, peak_voices, part_mask;
static uint64_t coverage = 1469598103934665603ull;
#define CHECK(c,m) do { checks++; if (!(c)) { if (failed++ < 16) fprintf(stderr,"FAIL %d %s\n",__LINE__,m); } } while (0)
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t worker_cv = PTHREAD_COND_INITIALIZER;
static pthread_t worker;
static void (*pending_fn)(uint32_t);
static uint32_t pending_arg;
static int pending, permit, finished, quitting, gated, refuse, partial, fault_result;
static unsigned posts, joins, holds, drum_jobs;
#if CF_CORE1 && !defined(CF_CORE1_LEGACY_BASELINE)
static unsigned chord_posts, kit_posts, expected_algorithm, group_kit_jobs;
static unsigned prefer_drums;
static fm6_voice_t chord_after_worker;
#endif
#if CF_CORE1
static fm6_voice_t partial_state;
static va_voice_t partial_va;
static int32_t partial_filter[8];
static int partial_fm;
static voice_t *partial_voice;
static track_t *partial_track;
static uint8_t partial_drums[sizeof drum_kit];
static void partial_job(void)
{
    CHECK(cf_c1.first > 0,"partial failure exercises an actual voice");
    partial_fm = ENGINES[cf_c1.t->engine] == &ENG_FM6;
    memset(cf_c1.mid, 0, sizeof cf_c1.mid); memset(cf_c1.side, 0, sizeof cf_c1.side);
    cf_c1_voice(0, 1, cf_c1.mid, cf_c1.side);
    partial_voice = cf_c1.item[0].v; partial_track = cf_c1.t;
    if (partial_fm) partial_state = *fm6_state(partial_track, partial_voice);
    else { partial_va = *va_voice(partial_track, partial_voice); memcpy(partial_filter,partial_voice->s,sizeof partial_filter); }
    cf_c1.progress = 1;
}
#endif
static void *thread_main(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&mu);
    for (;;) {
        while (!quitting && (!pending || !permit)) pthread_cond_wait(&worker_cv, &mu);
        if (quitting) break;
        void (*fn)(uint32_t) = pending_fn; uint32_t arg = pending_arg;
        int inject = partial;
        pthread_mutex_unlock(&mu);
#if CF_CORE1
        if (inject == 1 && fn == cf_c1_voice_job) partial_job(); else
#endif
        fn(arg);
#if CF_CORE1 && !defined(CF_CORE1_LEGACY_BASELINE)
        if (inject == 2 && fn == cf_c1_voice_job) {
            CHECK(cf_c1.drum_job,"fault is injected after actual bundled drum work");
            memcpy(partial_drums,drum_kit,sizeof partial_drums);
        }
        if (fn == cf_render_part_job && prefer_drums)
            cf_part_mix.worker_ticks = cf_part_mix.worker == DRUM_PART0 ? 1000000 : 1;
        if (inject == 4 && fn == cf_render_part_job)
            memcpy(partial_drums,drum_kit,sizeof partial_drums);
        if (inject == 3 && fn == cf_render_part_job)
            chord_after_worker = FM6P(&trk[0])->v[0];
#endif
        pthread_mutex_lock(&mu);
        fault_result = inject ? -2 : 0;
        pending = 0; finished = 1;
        pthread_cond_broadcast(&worker_cv);
    }
    pthread_mutex_unlock(&mu); return NULL;
}
static int host_run(void (*fn)(uint32_t), uint32_t arg)
{
#if CF_CORE1 && !defined(CF_CORE1_LEGACY_BASELINE)
    if (fn == cf_render_part_job) {
        if (cf_part_mix.worker == DRUM_PART0) kit_posts++;
        else chord_posts++;
        if (expected_algorithm)
            CHECK(fm6_ed(&trk[0])[FP_ALG] + 1u == expected_algorithm, "FM patch committed before worker dispatch");
    }
#endif
    if (refuse) return 0;
    pthread_mutex_lock(&mu);
    CHECK(!pending && !finished,"a completed job was joined before the next post");
#if CF_CORE1 && !defined(CF_CORE1_LEGACY_BASELINE)
    if (fn == cf_c1_voice_job && cf_c1.drum_job) drum_jobs++;
#if CF_WHOLE_PARTS
    if (fn == cf_group_job && (cf_group.mask & (1u << DRUM_PART0)) && voice_count_part(&trk[DRUM_PART0]))
        group_kit_jobs++;
#endif
#endif
    pending_fn = fn; pending_arg = arg; pending = 1; permit = !gated; posts++;
    pthread_cond_broadcast(&worker_cv); pthread_mutex_unlock(&mu); return 1;
}
static int host_wait(void)
{
    pthread_mutex_lock(&mu);
    permit = 1; pthread_cond_broadcast(&worker_cv);
    while (!finished) pthread_cond_wait(&worker_cv, &mu);
#if CF_CORE1 && !defined(CF_CORE1_LEGACY_BASELINE)
    if (pending_fn == cf_render_part_job && prefer_drums)
        cf_part_mix.cost[DRUM_PART0] = 1000000;  /* explicit virtual durations for the untimed host */
#endif
    int rc = fault_result; finished = 0; joins++;
    pthread_mutex_unlock(&mu); return rc;
}
static void host_hold(void)
{
    pthread_mutex_lock(&mu);
    permit = 1; pthread_cond_broadcast(&worker_cv);
    while (pending) pthread_cond_wait(&worker_cv, &mu);
    finished = 0; holds++; pthread_mutex_unlock(&mu);
}
static FILE *pcm;
static void pump(unsigned ms)
{
    while (ms--) {
        web_step(1);
        pthread_mutex_lock(&mu);
        int live = pending || finished;
        pthread_mutex_unlock(&mu);
        CHECK(!live,"audio/UI callback never returns with an unjoined job");
        if (live) { host_hold(); exit(4); } /* deterministic missing-join mutant */
        unsigned voices = 0;
        for (unsigned t = 0; t < NSND; t++) for (unsigned v = 0; v < NVOICE; v++) {
            voice_t *s = &trk[t].v[v];
            unsigned state = s->active | s->gate << 1 | s->note << 2;
            coverage = (coverage ^ state) * 1099511628211ull;
            if (s->active) { voices++; part_mask |= 1u << t; }
        }
        if (voices > peak_voices) peak_voices = voices;
        while (web_avail() >= 128) {
            web_render(128);
            for (unsigned i = 0; i < 128; i++) {
                int16_t pair[2] = {(int16_t)(web_out_l()[i] * 32768), (int16_t)(web_out_r()[i] * 32768)};
                if (pcm) { fwrite(pair, sizeof pair, 1, pcm); signal_frames += pair[0] != 0 || pair[1] != 0; }
            }
            if (pcm) frames += 128;
        }
        while (web_midi_out_take()) {}
    }
}
#if CF_CORE1 && !defined(CF_CORE1_LEGACY_BASELINE)
static void check_drum_partition(void)
{
    __typeof__(cf_c1) saved=cf_c1;
    cf_c1.t=&trk[0];cf_c1.drum_job=1;cf_c1.unit_ticks=24;
    for (unsigned n=2;n<=8;n++) for (unsigned drums=0;drums<=12;drums++) {
        cf_c1.count=n;cf_c1.drum_estimate=drums*24;
        unsigned first=cf_c1_partition(),expected=0,best=~0u;
        for (unsigned k=0;k<n;k++) {
            unsigned main=n-k,worker=k+drums,cost=main>worker?main:worker;
            if(cost<best){best=cost;expected=k;}
        }
        CHECK(first==expected,"actual partition minimizes critical-path work including drums");
        for (unsigned averaged=100;averaged<=900;averaged+=200) {
            unsigned main=(n-first)*300,worker=first*300+averaged;
            CHECK(vl_split_cost(n,300,averaged,1)==(main>worker?main:worker),"admission prices the chosen split even when the averaged drum price differs");
        }
    }
    cf_c1=saved;
}

static void check_layer_worker(const char *mode, const char *path)
{
    int32_t audio[2 * CTL];
    sq_fresh(&sq_st.pat[0],4); sq_st.pat[0].hit[0][0] = 1;
    cu.scr = SCR_SQED; squ.pat = 0;
    cf_snd_t sound;
    const unsigned engines[] = {ENGI_FM6, ENGI_FM6, ENGI_VA}, presets[] = {8,0,21};
    for (unsigned p = 0; p < 3; p++) {
        cf_snd_meta(engines[p],pool_pos_factory(engines[p],presets[p]),&sound);
        cfps_set(0,p,&sound);
    }
    pump(140);
    CHECK(trk[0].engine == ENGI_FM6 && trk[1].engine == ENGI_FM6 && trk[2].engine == ENGI_VA,
          "real FM chord and bass exercise distinct scratch buffers beside the VA layer");
    refuse = !strcmp(mode,"refuse");
    gated = !strcmp(mode,"gated");
    pcm = fopen(path,"wb");
    if (!pcm) exit(3);
    /* One chord voice selects the whole-chord/drum fallback. With two or
     * more voices this scheduler splits the chord's voices instead. */
    trk_note_on(&trk[0],60,100);
    trk_note_on(&trk[1],44,94); trk_note_on(&trk[2],72,87);
    trk_note_on(&trk[DRUM_PART0],36,100);
    prefer_drums = !strcmp(mode,"drums") || !strcmp(mode,"drum-fault");
    pump(180);
    trk[0].p[P_E0] = 7;
    if (strcmp(mode,"serial")) expected_algorithm = 7;
    pump(80);
    CHECK(fm6_ed(&trk[0])[FP_ALG] == 6, "edited algorithm used by the rendered chord");
    CHECK(chord_posts || !strcmp(mode,"serial"), "whole-chord job was requested");
    if (prefer_drums) CHECK(kit_posts > 20,"measured drum kernel selected for overlap");
    if (!strcmp(mode,"drum-fault")) {
        trk_note_on(&trk[DRUM_PART0],36,100);
        partial=4; mix_block(audio,CTL); partial=0;
        CHECK(holds && !cf_c1.inflight && cr_dbg.c1==C1_GAVE_UP && cf_part_mix.worker==DRUM_PART0,"failed drum worker held");
        CHECK(!memcmp(partial_drums,drum_kit,sizeof partial_drums) && !cf_part_mix.voices[DRUM_PART0],"failed drum job discarded without replay");
        pump(60);
    }
    if (!strcmp(mode,"fault")) {
        unsigned faults = cf_c1.faults;
        cf_c1.drum_armed = 1;
        trk[0].xf_on = 1; trk[0].xf = 1;
        CHECK(!cf_mix_chord_and_layer(CTL) && trk[0].xf == 1, "a changing engine keeps its parameters on core0");
        trk[0].xf = trk[0].xf_on = 0;
        trk[0].p[P_E0] = expected_algorithm = 11;
        partial = 3; mix_block(audio,CTL); partial = 0;
        CHECK(cf_c1.faults == faults + 1 && holds && cr_dbg.c1 == C1_GAVE_UP, "failed chord worker held");
        CHECK(!cf_c1.inflight && !cr_c1_split && !cf_part_mix.voices[0], "discarded chord and released its buffers");
        CHECK(!memcmp(&chord_after_worker,&FM6P(&trk[0])->v[0],sizeof chord_after_worker), "failed chord never rendered twice");
        CHECK(!FM6P(&trk[0])->pt.pok && !FM6P(&trk[0])->dc_y1, "untrusted part filter and modulation cache cleared");
        for (unsigned i=0; i<NVOICE; i++) CHECK(!trk[0].v[i].env_out,"fallback ramp starts at zero");
        pump(50);
        unsigned held = 0;
        for (unsigned i = 0; i < NVOICE; i++)
            held += trk[0].v[i].active && trk[0].v[i].gate && trk[0].v[i].note == 60 && trk[0].v[i].env_out;
        CHECK(held == 1 && fm6_ed(&trk[0])[FP_ALG] == 10,
              "serial fallback continues the sounding chord with the edited algorithm");
    }
    cf_snd_meta(ENGI_VA,pool_pos_factory(ENGI_VA,21),&sound); cfps_set(0,1,&sound); pump(90);
    trk_note_on(&trk[1],44,94);
    if (!strcmp(mode,"parallel")) {
        mix_block(audio,CTL);
        CHECK(vl_parallel[1].invalid && vl_parallel[2].invalid, "serial VA bass and layer retire their previous split prices");
    } else mix_block(audio,CTL);
    pump(50);
    CHECK(posts == joins && !pending && !finished && !cf_c1.inflight, "all worker jobs joined");
    CHECK(signal_frames > 9000 && (part_mask & 15u) == 15u, "four sounding parts reached output");
    fclose(pcm); pcm = NULL;
}
#endif
int main(int argc, char **argv)
{
    if (argc != 4) return 2;
    int serial = !strcmp(argv[1],"serial"), startup_fail = !strcmp(argv[1],"nostart");
    gated = !strcmp(argv[1],"gated");
    cr_c1_off = serial || !strcmp(argv[1],"layer-serial");
    cr_c1_test_nostart = startup_fail;
    CHECK(!pthread_create(&worker, NULL, thread_main, NULL),"worker created");
    web_boot(); pump(2200);
#if CF_CORE1 && !defined(CF_CORE1_LEGACY_BASELINE)
    if (!strncmp(argv[1],"layer-",6)) {
        check_layer_worker(argv[1]+6,argv[3]);
        goto finished_case;
    }
#endif
#if CF_CORE1
    CHECK(cr_dbg.c1 == (serial ? C1_OFF : startup_fail ? C1_FAILED : C1_OK),"startup/fallback status");
    CHECK(cr_dbg.rail_now[0] == 11 && cr_dbg.rail_now[1] == 3,"boot supply settings preserved");
#endif
    web_enc(EMU_E_PRESETS, atoi(argv[2]) - (int)cf_snd_pos(0)); pump(300);
    CHECK(cf_snd_pos(0) == (unsigned)atoi(argv[2]),"actual requested preset selected");
#if CF_CORE1 && !defined(CF_CORE1_LEGACY_BASELINE)
    if (atoi(argv[2])==25) check_drum_partition();
#endif
    dm_play(0); pump(600);
    CHECK(dmp.on && cf_sn.dm_on,"real drums run beside the chord and layer");
    refuse = !strcmp(argv[1],"refuse");
    pcm = fopen(argv[3],"wb"); CHECK(pcm != NULL,"PCM artifact opened"); if (!pcm) return 3;
    CHECK(cf_key_role(cs.chord.algo,5,NULL)==CF_ROLE_BUTTON && cf_key_role(cs.chord.algo,16,NULL)==CF_ROLE_ROOT,"scenario uses a chord button and root key");
    web_keys((1u<<5)|(1u<<16)); pump(1200);
    CHECK(peak_voices >= 3,"real polyphonic chord was rendered");
#if CF_CORE1
    if (!strcmp(argv[1],"partial")) {
        partial = 1;
#ifndef CF_CORE1_LEGACY_BASELINE
        cf_c1.drum_armed = 0; /* This case faults a synth voice; drum-fault covers the bundled part. */
#endif
        int32_t mid[CTL], side[CTL]; uint8_t side_on;
        unsigned before = cf_c1.faults;
        track_render_x(&trk[0],mid,side,&side_on,CTL,NULL);
        CHECK(cf_c1.faults == before + 1 && holds && cr_dbg.c1 == C1_GAVE_UP,"failure holds worker and disables it");
        if (partial_fm)
            CHECK(!memcmp(&partial_state,fm6_state(partial_track,partial_voice),sizeof partial_state),"partly advanced FM voice was not rendered twice");
        else {
            CHECK(!memcmp(&partial_va,va_voice(partial_track,partial_voice),sizeof partial_va) &&
                  !memcmp(partial_filter,partial_voice->s,7*sizeof(int32_t)),"VA oscillators, filters and envelopes were not rendered twice");
            CHECK(partial_filter[7] > 0,"VA was sounding before its output was omitted");
            CHECK(partial_voice->s[7] == 0,"VA next block ramps from the omitted output's zero gain");
        }
        CHECK(partial_voice->gate && partial_voice->active && !cf_c1.inflight,"held note survives the fallback");
        partial = 0; pump(300);
    }
#ifndef CF_CORE1_LEGACY_BASELINE
    if (!strcmp(argv[1],"drum-fault")) {
        partial = 2;
        int32_t audio[2*CTL];
        unsigned before=cf_c1.faults;
        mix_block(audio,CTL);
        CHECK(cf_c1.faults==before+1 && holds && cr_dbg.c1==C1_GAVE_UP,"bundled failure holds worker before consuming state");
        CHECK(!memcmp(partial_drums,drum_kit,sizeof partial_drums),"advanced drums are never rendered twice after a failed job");
        CHECK(!cf_c1.inflight&&!cf_c1.drum_ready&&!MODP(&trk[DRUM_PART0]).on,"drum output consumed and modulation restored after failure");
        for (unsigned i=0;i<CTL;i++) CHECK(!cf_c1.drum_mid[i],"untrusted drum output is discarded");
        partial=0;pump(300);
    }
#endif
#endif
    web_keys((1u<<9)|(1u<<16)); pump(800);
    /* Default Pop uses the second drum synth. Also exercise the original
     * drum_voice engine under shared-part modulation and a wrapped S&H LFO. */
    cf_post(CFE_DRUM,2,0,DMK_STD);
    trk[DRUM_PART0].p[P_LWAVE]=4;trk[DRUM_PART0].p[P_LRATE]=127;
    trk[DRUM_PART0].lfo_ph=0xfffffff0u;
    trk[DRUM_PART0].p[P_M1SRC]=MS_LFO;trk[DRUM_PART0].p[P_M1DST]=MD_CUT;trk[DRUM_PART0].p[P_M1AMT]=17;
    web_keys((1u<<13)|(1u<<21)); pump(800);
    /* Preserve the actual sequential six-effect chain, including reordered FX. */
    cs.fx.on = (1u<<CFX_N)-1; cf_fx_apply(&cs.fx); pump(800);
    uint8_t first = cs.fx.order[0]; cs.fx.order[0] = cs.fx.order[CFX_N-1]; cs.fx.order[CFX_N-1] = first;
    cf_fx_apply(&cs.fx); pump(800);
    /* Direct input maps only CHORD/BASS. Exercise the sequencer layer's actual
     * voice entry points with its own polyphonic sound, without inventing a
     * nonexistent MIDI route to that part. */
    cf_snd_load_index(CF_PART_LAYER, (unsigned)atoi(argv[2])); pump(80);
    for (unsigned note = 60; note <= 67; note += note == 60 ? 4 : 3)
        trk_note_on(&trk[CF_PART_LAYER], note, 96);
    pump(800);
    CHECK((part_mask & 7u) == 7u,"chord, bass and layer all rendered");
    for (unsigned note = 60; note <= 67; note += note == 60 ? 4 : 3)
        trk_note_off(&trk[CF_PART_LAYER], note);
    pump(200);
    web_enc(EMU_E_PRESETS,1); pump(300); /* outgoing voice tail during preset/engine change */
    web_keys(0); dm_stop_all(); pump(5000);
    for (unsigned t = 0; t < NSND; t++) for (unsigned v = 0; v < NVOICE; v++)
        CHECK(!trk[t].v[v].gate,"no held notes after release");
    fclose(pcm); pcm = NULL;
    CHECK(signal_frames > 44100 && frames > 400000,"full sample coverage with sustained sound");
#if CF_CORE1
    if (!serial && !startup_fail && !refuse) {
        CHECK(cf_c1.jobs > 100 && cf_c1.voices0 && cf_c1.voices1,"both cores render actual voices");
        CHECK(posts == joins,"all submitted jobs joined including startup");
#ifndef CF_CORE1_LEGACY_BASELINE
#if CF_WHOLE_PARTS
        CHECK(group_kit_jobs > 100, "worker renders sounding drum tracks");
#else
        CHECK(drum_jobs > 100 && cf_c1.bundle_total > 100,"drums share actual chord jobs on the worker");
#endif
#endif
    }
    CHECK(cf_c1.saved_ticks == 0,"host never invents hardware time savings");
#if CF_EVENT_DIAG
    const uint8_t query[] = {0x7d,0x46,0x4c,85}, bad[] = {0x7d,0x46,0x4c,85,0};
    uint8_t state[sizeof cf_c1], settings[sizeof cs];
    memcpy(state,&cf_c1,sizeof cf_c1); memcpy(settings,&cs,sizeof cs);
    unsigned writes=emu_flash_writes;
    CHECK(crb_handle(query,sizeof query),"passive worker diagnostics available");
    CHECK(CRB_OUT[4]==85 && CRB_OUT[5]==1 && CRB_OUT[6]==37 && crb_n==193,"exact bounded schema");
    CHECK(crb_r32(CRB_OUT+7+2*5)==0 && crb_r32(CRB_OUT+7+6*5)==cf_c1.jobs,"host marked nonphysical; actual completed jobs exposed");
    CHECK(!memcmp(state,&cf_c1,sizeof cf_c1) && !memcmp(settings,&cs,sizeof cs) && writes==emu_flash_writes,"passive read changes no state or flash");
    CHECK(!crb_handle(bad,sizeof bad),"no reset or write arguments accepted");
#endif
#endif
finished_case:
    pthread_mutex_lock(&mu); quitting = 1; pthread_cond_broadcast(&worker_cv); pthread_mutex_unlock(&mu);
    pthread_join(worker,NULL);
    printf("CORE1 mode=%s preset=%s frames=%u signal_frames=%u coverage=%016llx peak=%u parts=%x posts=%u joins=%u checks=%u failures=%u\n",
           argv[1],argv[2],frames,signal_frames,(unsigned long long)coverage,peak_voices,part_mask,posts,joins,checks,failed);
    return failed ? 1 : 0;
}
