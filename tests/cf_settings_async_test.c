/* SPDX-License-Identifier: GPL-3.0-only */
/* A button/encoder arriving after NOR writing starts must reach their actual
 * UI handlers BEFORE the autosave commits. Model time is not device latency.
 * CF_ASYNC_BLOCKING_MUTANT drains the queued transaction synchronously, the
 * original defect, and must fail the before-commit assertions. */
static void controls_during_flash(void);
static void model_lcd_transfer(unsigned w, unsigned h);
#define EMU_LCD_TRANSFER(w,h) model_lcd_transfer(w,h)
#ifdef CF_DRAW_PUMP_MUTANT
#define CF_PUMP() cf_ui_pump()
#endif
#define CF_FLASH_INPUT_HOOK() controls_during_flash()
#define CF_FLASH_AUDIO_HELPERS_ONLY
#include "cf_flash_audio_test.c"
static unsigned watch, injected, served, begin_programs, begin_erases;
static uint32_t injected_ms, served_ms;
static void controls_during_flash(void)
{
    if (!watch || !st_async_busy()) return;
    if (!injected && (fnor.programs > begin_programs || fnor.erases > begin_erases)) {
        web_buttons_tap(1u << EMU_B_ENV); web_enc(EMU_E_ALGO, 1);
        injected = 1; injected_ms = fm1_ms;
    }
    if (injected && !served && cu.scr == SCR_ENV && cs.chord.algo == CF_ALG_TOP) {
        served = 1; served_ms = fm1_ms;
    }
}
static unsigned draw_rows, drawing, drawn_rows, draw_slices, service_max_ms, draw_max_ms, draw_idle_ms;
static void record_service(uint32_t start)
{
    uint32_t elapsed = fm1_ms - start;
    if (elapsed > service_max_ms) service_max_ms = elapsed;
    cf_main_loop_elapsed(start);
    if (elapsed>20u) fprintf(stderr,"SLOW service_ms=%u obj=%u phase=%u sq_dirty=%u\n",elapsed,st_async.obj,st_async.phase,sq_dirty);
    CHECK(elapsed <= 20u, "modeled main-loop input/save iteration stays within 20ms");
}
static void model_lcd_transfer(unsigned w, unsigned h)
{
    if (!sim_on || !drawing) return;
    drawn_rows++;
    /* Actual cf_present/lcd_blit path, RAM display and 12MHz SPI1 transfer
     * duration in the model; no physical LCD timing is claimed. */
    uint64_t until=fnor.ticks+(uint64_t)w*h*16u*2u;
    while(fnor.ticks<until)advance_us(100);
}
static void drive_job(void)
{
    uint32_t start = fm1_ms;
#ifdef CF_ASYNC_BLOCKING_MUTANT
    st_async_drain();
#endif
    while (st_async_busy() && fm1_ms - start < 10000u) {
        uint32_t iteration = fm1_ms;
        advance_us(100); cu.now = fm1_ms; cf_ui_input();
        record_service(iteration);
        if (draw_rows) {
            unsigned slices=st_flash.slices, draw_start=fm1_ms;
            cf_ui_frame();fb_full=1;drawing=1;cf_ui_draw();drawing=0;
            draw_slices+=st_flash.slices-slices;
            if (fm1_ms-draw_start > draw_max_ms) draw_max_ms=fm1_ms-draw_start;
        }
    }
    CHECK(!st_async_busy(), "background save completes under continued main-loop service");
}
static void autosave_controls(int full)
{
    st_async_drain(); sim_on = 0;
    cs.chord.algo = CF_ALG_TOP_LOCK; cs.bpm = full ? 120 : 121;
    CHECK(cf_settings_write(ST_WHOLE) == 1, "baseline settings persisted");
    if (full) {
        st_hdr_t h;
        for (unsigned i = 0; i < 2 * st_ln(CF_SET_OBJ); i++)
            CHECK(cf_settings_write(ST_WHOLE) == 1, "fill valid settings logs");
        st_current(CF_SET_OBJ, &h);
        while (st_cur_e + 1u < st_ln(CF_SET_OBJ)) {
            CHECK(cf_settings_write(ST_WHOLE) == 1, "fill last whole entries"); st_current(CF_SET_OBJ, &h);
        }
    }
    sim_on = 1; cu.scr = SCR_HOME; cs.bpm++;
    cfs_seen = cfs_fnv(&cs, sizeof cs); cfs_changed_ms = fm1_ms - CF_SET_QUICK_MS;
    uint32_t snapshot = cfs_seen, start = fm1_ms;
    begin_programs = fnor.programs; begin_erases = fnor.erases;
    watch = 1; injected = served = 0; cu.now = fm1_ms;
    settings_poll(); record_service(start);
    CHECK(st_async_busy() && st_async.obj == CF_SET_OBJ, "normal settings poll queues the eligible record");
    drive_job(); watch = 0;
    if (draw_rows) {
        CHECK(drawn_rows && draw_slices, "real cf_ui_draw/cf_present advances NOR between LCD rows");
        uint32_t idle_start=fm1_ms;
        fb_full=1; drawing=1; cf_ui_draw(); drawing=0;
        draw_idle_ms=fm1_ms-idle_start;
        CHECK(!st_async_busy(),"idle draw baseline has no pending flash job");
        printf("DRAW rows=%u flash_slices=%u idle_full_frame_ms=%u physical_timing=false\n",drawn_rows,draw_slices,draw_idle_ms);
    }
    CHECK(injected, "real button and encoder injected after NOR operation starts");
    CHECK(served, "ENV button and ALGORITHM encoder reach UI before autosave commit");
    CHECK(cfs_saved == snapshot, "only the queued snapshot is marked saved");
    printf("CONTROLS full=%d injected=%u served_before_commit=%u response_ms=%u save_ms=%u physical_timing=false\n",
           full, injected, served, served ? served_ms - injected_ms : 0, fm1_ms - start);
    /* In the mutant process the controls remain queued; service them now so
     * later assertions still check their intended state independently. */
    advance_us(1000); cf_ui_input();
    CHECK(cs.chord.algo == CF_ALG_TOP && cfs_saved != cfs_fnv(&cs, sizeof cs), "edit during save remains dirty");
    settings_save();
    cf_rec_t disk;
    CHECK(st_load(CF_SET_OBJ, &disk, sizeof disk) == sizeof disk && disk.s.chord.algo == CF_ALG_TOP,
          "following foreground save retains the new edit");
}
/* Drive the production savers while the existing note and USB capture run.
 * Each modeled service includes the normal UI input poll; rendering transfer
 * is measured separately because the framebuffer itself can take >20 ms. */
static void background_records(void)
{
    st_async_drain(); sim_on=0;
    sq_fresh(&sq_st.pat[0],4); sq_save_write();
    dmr.kit[0]=0; dm_flush();
    sim_on=1; cu.scr=SCR_HOME; dm_play(0); flash_run_ms(20,0);
    CHECK(dmp.on,"rhythm transport is playing during background save tests");
    sq_st.pat[0].hit[0][0]=2; sq_dirty=1;
    sq_changed_ms=fm1_ms-CF_SET_QUIET_MS; sq_retry_ms=0; cu.now=fm1_ms;
    uint32_t start=fm1_ms, before=fnor.programs;
    sq_save_poll(); record_service(start);
    CHECK(st_async_busy() && st_async.obj==sq_chunk_obj(0), "pattern edit queues one background chunk while sounding");
    drive_job();
    cu.now=fm1_ms; sq_save_poll();
    CHECK(fnor.programs>before && !sq_dirty, "background pattern commits and clears only saved hashes");
    unsigned pattern_ms=fm1_ms-start;

    dmr.kit[0]=1; dm_seen=dm_check();
    dm_changed_ms=fm1_ms-CF_SET_QUICK_MS; dm_retry_ms=0;
    start=fm1_ms; dm_poll_store(fm1_ms); record_service(start);
    CHECK(st_async_busy() && st_async.obj==OBJ_CFLOOP, "rhythm change queues a background job while sounding");
    uint32_t rhythm_hash=dm_seen;
    drive_job();
    CHECK(dm_saved==rhythm_hash, "rhythm completion marks its immutable snapshot saved");
    unsigned rhythm_ms=fm1_ms-start;

    /* Reconstruct the persisted state with the same loaders as boot; no
     * cached async record or old in-RAM value may satisfy these assertions. */
    sim_on=0; memset(&st_async,0,sizeof st_async); memset(st_blank,0,sizeof st_blank);
    sq_dirty=0; memset(&sq_st,0,sizeof sq_st); sq_load();
    memset(&dmr,0,sizeof dmr); dm_load();
    CHECK(sq_st.pat[0].hit[0][0]==2 && !sq_dirty, "pattern loader after reboot returns the saved edit");
    CHECK(dmr.kit[0]==1 && dm_saved==rhythm_hash, "rhythm loader after reboot returns the saved change");
    sim_on=1;
    printf("BACKGROUND pattern_ms=%u rhythm_ms=%u service_max_ms=%u physical_timing=false\n",
           pattern_ms,rhythm_ms,service_max_ms);
}

static void background_snapshot_edits(void)
{
    static uint8_t expected[SQ_CHUNK], disk[SQ_CHUNK];
    st_async_drain();
    sq_st.pat[0].hit[0][0]=3; sq_dirty=1; sq_retry_ms=0;
    sq_changed_ms=fm1_ms-CF_SET_QUIET_MS; cu.now=fm1_ms;
    uint32_t start=fm1_ms; sq_save_poll(); record_service(start);
    CHECK(st_async_busy(),"pattern snapshot job queued");
    memcpy(expected,st_async.source,sq_chunk_len(0));
    uint32_t hash=cfs_fnv(expected,sq_chunk_len(0));
    sq_st.pat[0].hit[0][0]=4; /* a second live edit after enqueue */
    start=fm1_ms;
    while(st_async_busy() && fm1_ms-start<20000u) {
        uint32_t iteration=fm1_ms;
        advance_us(100); cf_flash_input(); st_async_poll(); record_service(iteration);
    }
    CHECK(!st_async_busy() && sq_saved[0]==hash && sq_dirty,"pattern completion marks the snapshot only; second edit stays dirty");
    CHECK(st_load(sq_chunk_obj(0),disk,sizeof disk)==sq_chunk_len(0) &&
          !memcmp(disk,expected,sq_chunk_len(0)),"pattern background job keeps every snapshot byte immutable");
    cu.now=fm1_ms; sq_save_poll(); drive_job(); cu.now=fm1_ms; sq_save_poll();
    CHECK(!sq_dirty,"following background job saves the edit received during writing");

    dmr.kit[0]=2; dm_seen=dm_check(); dm_changed_ms=fm1_ms-CF_SET_QUICK_MS; dm_retry_ms=0;
    start=fm1_ms; dm_poll_store(fm1_ms); record_service(start);
    dm_rec_t rhythm=*(const dm_rec_t *)st_async.source;
    dmr.kit[0]=3;
    start=fm1_ms;
    while(st_async_busy() && fm1_ms-start<20000u) {
        uint32_t iteration=fm1_ms;
        advance_us(100); cf_flash_input(); st_async_poll(); record_service(iteration);
    }
    dm_rec_t got;
    CHECK(!st_async_busy() && dm_saved==rhythm.check && dm_saved!=dm_check(),"rhythm edit during save remains dirty");
    CHECK(st_load(OBJ_CFLOOP,&got,sizeof got)==sizeof got && !memcmp(&got,&rhythm,sizeof got),
          "rhythm background job persists the immutable snapshot");
    dm_seen=dm_check(); dm_changed_ms=fm1_ms-CF_SET_QUICK_MS; dm_retry_ms=0;
    dm_poll_store(fm1_ms); drive_job();
    sim_on=0; sq_dirty=0; memset(st_blank,0,sizeof st_blank); sq_load(); dm_load();
    CHECK(sq_st.pat[0].hit[0][0]==4 && dmr.kit[0]==3,"reboot loads both edits received during background saves");
    sim_on=1;
}

/* Cut an actual in-flight NOR command, then discard every pending job before
 * boot loaders read flash. This is deliberately separate from the audio clock
 * run: a powered-off unit has neither a continuing stream nor a live callback. */
static void background_power_cuts(unsigned chip)
{
    static uint8_t old_flash[sizeof emu_flash];
    st_async_drain(); sim_on=0;
    sq_st.pat[0].hit[0][0]=2; sq_save_write();
    dmr.kit[0]=1; dm_flush(); cs.bpm=123; cf_settings_write(ST_WHOLE);
    cfps.r[0][0].own=0; cfps_saved=~cfps_check(); cfps_flush();
    trk[0].p[P_ATK]=31; cf_edited(0); cfk_build(0,&cfk_rec);
    CHECK(cfk_write(0,&cfk_rec,ST_ROLL)==0,"sound baseline committed before cuts");
    cfps_rec_t old_sounds; cfk_rec_t old_tweak;
    CHECK(st_load(OBJ_CFPSND,&old_sounds,sizeof old_sounds)==sizeof old_sounds,"pattern sound baseline readable");
    CHECK(st_load(cfk_obj(0),&old_tweak,sizeof old_tweak)==sizeof old_tweak,"sound edit baseline readable");
    memcpy(old_flash,emu_flash,sizeof old_flash);
    for (unsigned kind=0;kind<5;kind++) {
        memcpy(emu_flash,old_flash,sizeof old_flash);
        memset(&st_async,0,sizeof st_async); memset(st_blank,0,sizeof st_blank);
        st_io_active=0; sim_irq_off=0; sim_nor_only=0;
        sq_load(); dm_load(); cf_settings_load();
        fnor_reset(emu_flash,chip,1); st_flash_identify(chip?0xB36014u:0x856014u); st_runtime=0;
        cu.now=fm1_ms; sq_retry_ms=dm_retry_ms=cfs_retry_ms=0;
        if (kind==0) {
            sq_st.pat[0].hit[0][0]=3; sq_dirty=1; sq_changed_ms=cu.now-CF_SET_QUIET_MS;
            sq_save_poll();
        } else if (kind==1) {
            dmr.kit[0]=2; dm_seen=dm_check(); dm_changed_ms=cu.now-CF_SET_QUICK_MS;
            dm_poll_store(cu.now);
        } else if(kind==2) {
            cs.bpm=124; cf_settings_record();
            CHECK(cfs_background_put(CF_SET_OBJ,&cf_rec,sizeof cf_rec,ST_ROLL)==0,"settings power-cut job queued");
        } else if(kind==3) {
            cfps=old_sounds; cfps.r[0][0].own=1; cfps.check=cfps_check();
            CHECK(cfs_background_put(OBJ_CFPSND,&cfps,sizeof cfps,ST_ROLL)==0,"pattern sounds power-cut job queued");
        } else {
            cfk_rec=old_tweak; cfk_rec.edited=0;
            cfk_rec.check=cfs_fnv(&cfk_rec,__builtin_offsetof(cfk_rec_t,check));
            CHECK(cfk_background_write(0,&cfk_rec,ST_ROLL)==0,"sound edit power-cut job queued");
        }
        CHECK(st_async_busy(),"power-cut fixture queued a real saver job");
        sim_nor_only=1; fnor.cut_at=0;
        int cut=setjmp(fnor_jump);
        if (!cut) {
            for(unsigned i=0;st_async_busy()&&i<100000;i++) {
                st_async_poll();
                if(fnor.op && !fnor.cut_at) fnor.cut_at=fnor.events+20u;
            }
            CHECK(0,"power cut must interrupt a background NOR command");
        } else CHECK(cut==2 && fnor.op,"power cut interrupts a partial command before commit");
        sim_nor_only=0; sim_irq_off=0; st_io_active=0;
        memset(&st_async,0,sizeof st_async); memset(st_blank,0,sizeof st_blank);
        fnor_reset(emu_flash,chip,1); st_flash_identify(chip?0xB36014u:0x856014u);
        memset(&sq_st,0,sizeof sq_st); sq_load(); memset(&dmr,0,sizeof dmr); dm_load();
        CHECK(cf_settings_load() && cs.bpm==123,"power cut preserves previous settings copy");
        CHECK(sq_st.pat[0].hit[0][0]==2,"power cut preserves previous pattern copy");
        CHECK(dmr.kit[0]==1,"power cut preserves previous rhythm copy");
        cfps_rec_t sounds; cfk_rec_t tweak;
        CHECK(st_load(OBJ_CFPSND,&sounds,sizeof sounds)==sizeof sounds && !memcmp(&sounds,&old_sounds,sizeof sounds),
              "power cut preserves previous pattern sounds copy");
        CHECK(st_load(cfk_obj(0),&tweak,sizeof tweak)==sizeof tweak && !memcmp(&tweak,&old_tweak,sizeof tweak),
              "power cut preserves previous sound edit copy");
        printf("BACKGROUND CUT chip=%u kind=%u old_copy=readable\n",chip,kind);
    }
}

static void sound_and_foreground(void)
{
    st_async_drain(); watch = 0;
    trk[0].p[P_ATK] = 31; cf_edited(0); cfk_build(0, &cfk_rec);
    uint32_t hash = cfk_rec.check;
    CHECK(cfk_background_write(0, &cfk_rec, 0u) == 0, "sound tweak queued");
    for (unsigned i=0; !fnor.suspended && st_async_busy() && i<1000; i++) {
        advance_us(100); st_async_poll();
    }
    CHECK(fnor.suspended, "ordinary-read fixture has a suspended NOR operation");
    uint8_t byte;
    CHECK(st_read(0, &byte, 1) == 0 && fnor.suspended && st_async_busy(),
          "disjoint ordinary read preserves suspended background command");
    cfk_rec_t snapshot;
    CHECK(st_load(cfk_obj(0), &snapshot, sizeof snapshot) == sizeof snapshot && snapshot.check == hash,
          "sound loading sees immutable pending tweak");
    trk[0].p[P_ATK] = 62;
    cfk_take(0, 0);
    CHECK(trk[0].p[P_ATK] == 31, "actual sound reload applies pending snapshot");
    cfk_drop(0, 0); drive_job();
    CHECK(cfk_st[0].drop && !cfk_st[0].edited, "completion cannot resurrect a dropped tweak");
    cfk_flush();
    CHECK(st_load(cfk_obj(0), &snapshot, sizeof snapshot) == sizeof snapshot && !snapshot.edited,
          "backup flush persists a drop received during save");

    cs.bpm++; cf_settings_record();
    CHECK(cfs_background_put(CF_SET_OBJ, &cf_rec, sizeof cf_rec, 0u) == 0, "settings queued before foreground write");
    /* A caller may already own st_buf when st_put drains the background job. */
    uint8_t expected[96]; memset(expected, 0x5a, sizeof expected); memcpy(st_buf, expected, sizeof expected);
    CHECK(st_put(OBJ_CFEDIT2, st_buf, sizeof expected, ST_ROLL) == 0, "foreground write drains queued save");
    uint8_t actual[96];
    CHECK(st_load(OBJ_CFEDIT2, actual, sizeof actual) == sizeof actual && !memcmp(actual, expected, sizeof actual),
          "draining autosave preserves foreground scratch source");

    cs.bpm++; cf_settings_record();
    CHECK(cfs_background_put(CF_SET_OBJ, &cf_rec, sizeof cf_rec, 0u) == 0, "queued save before LIST");
    uint32_t saved = cf_rec.check;
    crb_list();
    CHECK(!st_async_busy() && cfs_saved == saved && crb.listed, "backup LIST drains and includes pending save");
}
static void failed_drop_retry(void)
{
    st_async_drain(); sim_on=0;
    for(unsigned part=0;part<3;part++)cfk_on[part]=0;
    trk[0].p[P_ATK]=42;cf_edited(0);cfk_build(0,&cfk_rec);
    CHECK(cfk_write(0,&cfk_rec,0u)==0,"valid tweak before failed deletion");
    cfk_drop(0,0);sim_on=1;cfk_poll(fm1_ms,0);
    CHECK(st_async_busy()&&st_async.obj==cfk_obj(0),"real poll queues deletion");
    for(unsigned i=0;st_async_busy()&&st_async.phase!=STA_VERIFY&&i<100000;i++) {
        advance_us(100);st_async_poll();
    }
    CHECK(st_async.phase==STA_VERIFY,"deletion reached readback");
    emu_flash[st_async.at]^=1;                    /* corrupt exactly the just-written record */
    st_async_drain();
    CHECK(cfk_st[0].drop&&cfk_retry_ms&&!st_flash.fault,"failed readback retains deletion for retry");
    flash_run_ms(1100,0);cfk_poll(fm1_ms,0);st_async_drain();
    cfk_rec_t disk;
    CHECK(st_load(cfk_obj(0),&disk,sizeof disk)==sizeof disk&&!disk.edited&&!cfk_st[0].drop,
          "retry commits deletion instead of resurrecting old tweak");
}
static void verify_restart(void)
{
    CHECK(!st_async_busy()&&!fnor.suspended&&!st_io_active,"update handoff leaves NOR ready and save complete");
    printf("RESTART busy=%d suspended=%u io_active=%d checks=%u failures=%u\n",
           st_async_busy(),fnor.suspended,st_io_active,checks,failed);
    fflush(stdout);if(failed)_Exit(1);
}
static void legacy_loop_shared_chunk(void)
{
    static cfl_data_t legacy;
    static sq_pat_t migrated;
    static uint8_t queued[SQ_CHUNK], disk[SQ_CHUNK];
    st_async_drain();
    sq_defaults(); cs.beats = 4; cs.chord.algo = CF_ALG_TOP_LOCK;
    legacy.magic = CFL_MAGIC; legacy.len = 8u * CFL_PPQN;
    legacy.nlayers = 1; legacy.algo = CF_ALG_TOP_LOCK; legacy.beats = 4;
    legacy.nev = CFL_MAX_EV;
    const cfl_ev_t events[] = {{0, 15, CFL_DOWN}, {1, 15, 0}, {2, 7, CFL_DOWN},
                              {380, 7, 0}, {384, 4, CFL_DOWN}, {760, 4, 0}};
    memcpy(legacy.ev, events, sizeof events);
    for (unsigned i = sizeof events / sizeof events[0]; i < CFL_MAX_EV; i++)
        legacy.ev[i] = events[5];             /* full-sized, sorted loop; repeated release is inert */
    CHECK(st_save(OBJ_CFLOOP, &legacy, sizeof legacy) == 0, "maximum legacy loop seeded");
    CHECK((void *)&sq_save_view.loop == (void *)sq_save_view.chunk,
          "legacy import and save chunk actually share storage");
    memset(queued, 0xa5, sizeof queued);
    memcpy(sq_save_view.chunk, queued, sizeof queued);
    CHECK(st_async_put_ref(OBJ_PROJECT0, sq_save_view.chunk, sizeof queued, ST_ROLL, 0) == 0,
          "borrowed chunk pending before legacy import");
    sq_from_loop();
    CHECK(!st_async_busy() && st_load(OBJ_PROJECT0, disk, sizeof disk) == sizeof queued &&
          !memcmp(disk, queued, sizeof queued), "import drains borrowed chunk before overwriting it");
    CHECK(sq_has(0) && sq_st.pat[0].nev == 2 && sq_st.pat[0].tb[SQ_CHORDS] == 2,
          "maximum legacy loop becomes two chords across two bars");
    migrated = sq_st.pat[0];
    memset(&sq_st, 0, sizeof sq_st); sq_load();
    CHECK(!memcmp(&sq_st.pat[0], &migrated, sizeof migrated),
          "cooperative save persisted the migrated pattern before releasing the loop");
    memset(disk, 0xa5, 16);
    CHECK(st_load(OBJ_CFLOOP, disk, sizeof disk) == 16, "successful migration clears legacy loop");
    for (unsigned i = 0; i < 16; i++) CHECK(disk[i] == 0, "legacy tombstone bytes unchanged");
    printf("POOL SHARING loop=%zu chunk=%zu save_view=%zu checks=%u failures=%u\n",
           sizeof legacy, sizeof sq_save_view.chunk, sizeof sq_save_view, checks, failed);
}
#include "cf_seq_recovery_test.c"

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    unsigned chip = strstr(argv[1], "ucun") ? 1u : (unsigned)atoi(argv[1]); rate = 44100;
    web_boot(); web_step(5000); web_enc(EMU_E_PRESETS, -4); web_step(1500);
    web_keys(1u << 7); web_step(500); st_async_drain();
    if (strncmp(argv[1], "restart", 7)) legacy_loop_shared_chunk();
    wave = fopen("/dev/null", "wb"); if (!wave) return 2;
    fnor_reset(emu_flash, chip, 1); fnor.byte_us = 2;
    memset(&st_flash, 0, sizeof st_flash); st_flash_identify(chip ? 0xB36014u : 0x856014u);
    st_runtime = 1; sim_base = fm1_ms * 1000;
    next_sof = 24000; next_timer = 2400; next_audio = 128u * 544u; next_midi = 500000;
    cf_usb_mock_attach(ep0buf); usb.up = usb.config = 1; usb_cdc_on = 0;
    ua_reset(); ua_cfg_build(); ua_rate_set(rate); ua_set_interface(UA_IF_CAP, 1); ua_service(); sim_on = 1;
    if(!strncmp(argv[1],"restart",7)) {
        cs.bpm++;cf_settings_record();
        CHECK(cfs_background_put(CF_SET_OBJ,&cf_rec,sizeof cf_rec,0u)==0,"save queued before update gesture");
        for(unsigned i=0;!fnor.suspended&&st_async_busy()&&i<1000;i++){advance_us(100);st_async_poll();}
        CHECK(fnor.suspended,"update fixture has a suspended NOR operation");
        setenv("EMU_STUB",!strncmp(argv[1],"restart-rom",11)?"0":"2",1);atexit(verify_restart);
        emu_hal.buttons=(1u<<panel.btn[B_OCTDN])|(1u<<panel.btn[B_OCTUP])|(1u<<panel.btn[B_HOME]);
        uint32_t start=fm1_ms;
        while (fm1_ms-start<6000u) { advance_us(1000u); cr_update_poll(); }
        CHECK(0,"update gesture reaches the stub");return 1;
    }
    autosave_controls(0); draw_rows=30; autosave_controls(1); draw_rows=0;
    sound_and_foreground();failed_drop_retry();background_records();background_snapshot_edits();
    CHECK(!st_flash.fault && !fnor.bad_read && !fnor.bad_progress, "NOR remains readable with valid suspend/resume progress");
    CHECK(!missing && !ua.cap_underruns && !ua.cap_overruns && !analog_late, "continuous USB/DAC service during UI autosave");
    CHECK(service_max_ms<=20,"all measured autosave service iterations fit 20ms");
    printf("MAIN LOOP service_max_ms=%u full_frame_max_ms=%u idle_full_frame_ms=%u physical_timing=false\n",service_max_ms,draw_max_ms,draw_idle_ms);
    const uint8_t query[]={0x7d,0x46,0x4c,85};
    cf_main_loop_max_ms=17;
    CHECK(crb_handle(query,sizeof query) && CRB_OUT[6]==53 && crb_r32(CRB_OUT+7+52*5)==17,
          "AUDIO STATS appends the measured main-loop maximum");
    CHECK(cf_main_loop_max_ms==0,"reading AUDIO STATS resets its main-loop window");
    background_power_cuts(chip);
    seq_recovery_tests(chip);
    printf("SETTINGS ASYNC chip=%u checks=%u failures=%u\n", chip, checks, failed);
    fclose(wave); return failed ? 1 : 0;
}
