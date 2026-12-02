/* SPDX-License-Identifier: GPL-3.0-only */
/* Exercise the actual renderer, USB packetizer and command 87. Only the
 * synthetic CPU clock and the USB host are fixtures. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#define CF_USB_MOCK_CHECK(x,m) assert(x)
#include "cf_usb_mock.h"
#define FELUCCA_UAC 1
#define FELUCCA_CDC 1
#define FM1_TICKS_PER_US 1u
#include "../tools/emu/web/emu_web.c"
static void ua_service_paced(uint32_t t, int isr) { (void)t; (void)isr; /* SIE serviced at each simulated host SOF below. */ }
static FILE *pcm, *midi;
static unsigned packets, slow;
static unsigned midi_attacks[128];
static void host_counters(const char *when)
{
    printf("host_counters_%s packets=%u underruns=%u overruns=%u missed_usb_frames=%u host_holds=%u audio_halves=%u audio_late=%u audio_stale=%u\n",
           when, ua.tx_packets, ua.cap_underruns, ua.cap_overruns, ua.missed_frames,
           ua_dbg.holds, felucca_dbg.halves, felucca_dbg.late, cr_dbg.stale);
}
static uint64_t fixture_clock(void) { return (uint64_t)ua.rs_blocks * (slow ? 850u : 100u); }
static void play_ms(unsigned ms)
{
    for (unsigned i = 0; i < ms; i++) {
        web_step(1);
        while (web_avail() >= 128) web_render(128);
        for (uint32_t packet; (packet = web_midi_out_take());) {
            unsigned status = packet >> 8 & 255u, note = packet >> 16 & 127u, velocity = packet >> 24 & 127u;
            if (status == 0x99 && velocity) {
                midi_attacks[note]++;
                if (midi) fprintf(midi, "%u %u %u %u\n", packets, status, note, velocity);
            }
        }
        assert(cf_usb_mock_reg_ep[2][1] & 1u);
        assert(fwrite(cf_usb_mock_dma_capture, 1, cf_usb_mock_dma_size[2], pcm) == cf_usb_mock_dma_size[2]);
        packets++;
        unsigned frame = web_ms() & 2047u;
        cf_usb_mock_reg_global[S_FRAME1] = frame & 255u;
        cf_usb_mock_reg_global[S_FRAME2] = frame >> 8;
        cf_usb_mock_reg_ep[2][1] &= ~1u;
        ua_service();
        if (midi && packets == 24000u) host_counters("after");
    }
}
static int request(unsigned n, unsigned sub, unsigned index)
{
    const uint8_t q[] = {0x7d,0x46,0x4c,87,sub,index};
    return crb_handle(q, 4+n);
}
static void page(FILE *f)
{
    uint32_t len = crb_n - 6;
    assert(len == 3u + 5u * CRB_OUT[7] && len < 400);
    assert(fwrite(&len,4,1,f)==1 && fwrite(CRB_OUT+5,1,len,f)==len);
}
static void strike(unsigned note) { trk_note_on(&trk[DRUM_PART0], note, 100); }
static void change_drum_engine_and_restore(void)
{
    track_t *drums = &trk[DRUM_PART0];
    unsigned saved = drums->engine;
    drums->eng_req = saved == 0 ? 1 : 0;
    play_ms(12);
    assert(drums->engine != saved && !drums->xf_on);
    drums->eng_req = saved;
    play_ms(12);
    assert(drums->engine == saved && !drums->xf_on);
}
static void clear_fixture_voices(void)
{
    for (unsigned part = 0; part < 3; part++) {
        trk_all_off(&trk[part]);
        for (unsigned slot = 0; slot < NVOICE; slot++)
            if (trk[part].v[slot].active)
                voice_kill(&trk[part].v[slot]);
    }
}
int main(int argc, char **argv)
{
    assert(argc == 5 || argc == 6);
    if (argc == 6) { midi = fopen(argv[5], "w"); assert(midi); }
    FILE *flash = fopen(argv[1], "rb"); assert(flash);
    assert(fread(web_flash_stage(),1,WEB_FLASH_SIZE,flash)==WEB_FLASH_SIZE);
    fclose(flash); web_flash_stage_len(WEB_FLASH_SIZE); web_boot(); web_step(2000);
    while (web_avail() >= 128) web_render(128);
    cf_usb_mock_attach(ep0buf); usb.up = usb.config = 1; usb_cdc_on = 0;
    ua_reset(); ua_cfg_build(); ua_rate_set(48000); ua_set_interface(UA_IF_CAP,1);
    pcm = fopen(argv[2],"wb"); assert(pcm);
    FILE *wire = fopen(argv[3],"wb"); assert(wire);
    int snare = !strcmp(argv[4], "snare") || !strcmp(argv[4], "snare-load");
    int pattern = snare || !strcmp(argv[4], "pattern") || !strcmp(argv[4], "idle-pattern"), measure = !strcmp(argv[4], "cost");
    if (pattern || measure) cf_post(CFE_SEQ,1,0,0);
    if (midi) host_counters("before");
    play_ms(500);
    int arm = strcmp(argv[4],"idle-pattern") != 0;
#if CF_KICK_TRACE
    if (arm) {
        assert(!request(2,1,39));
        assert(request(snare ? 2 : 1,1,38) && cfk.state == 1);
        assert(cfk.target == (snare ? 38u : 36u));
        assert(request(2,1,cfk.target) && cfk.generation == 1);
        assert(!request(2,1,snare ? 36 : 38) && !request(2,3,0));
        assert(!request(2,2,0) && !request(1,9,0));
    }
    if (snare) {
        emu_model_t0 = emu_sim_us;
        emu_model_milli = 259400u;
        emu_model_ovh = 0;
        slow = !strcmp(argv[4], "snare-load");
        emu_model_instr = fixture_clock;
    }
#else
    assert(!request(1,1,0));
#endif
    if (!pattern && !measure) {
        emu_model_t0=emu_sim_us; emu_model_milli=259400u; emu_model_ovh=0; emu_model_instr=fixture_clock;
        /* Natural end, then the same sounding kick retriggered by MIDI35. */
        strike(36); play_ms(1100);
        strike(36); play_ms(30); strike(35); play_ms(1100);
        /* The panel's engine change fades the drum track and terminates its slots. */
        strike(36); play_ms(25); change_drum_engine_and_restore(); play_ms(176);
        /* A normal note-off sends the one-shot into its own release. It must
         * NOT be reported as immediate muting if the drum keeps rendering. */
        strike(36); play_ms(10); trk_note_off(&trk[3],36); play_ms(1100);
        /* Exhaust the shared budget with held melodic notes. voice_room uses
         * the normal victim priority and consumes the actual sounding kick. */
        strike(36); play_ms(10);
        for (unsigned p=0; p<3 && voices_busy_of(&trk[0]) < VBUDGET; p++)
            for (unsigned i=0; i<8 && voices_busy_of(&trk[0]) < VBUDGET; i++) {
                voice_t *v=&trk[p].v[i]; v->active=v->gate=1; v->stage=2; v->note=48+i;
            }
        assert(!voice_has_room(&trk[0])); assert(voice_room(&trk[0],0));
        clear_fixture_voices();
        play_ms(200);
        /* Move one still sounding physical slot to a different drum lane. */
        strike(36); play_ms(15); voice_t *v=drum_reuse(&trk[3],36); assert(v);
        voice_start(&trk[3],v,38,100,0); play_ms(1100);
        strike(36); play_ms(6); slow=1; play_ms(15); printf("pressure us=%u lag=%u shed=%u samples=%u rate=%u ready=%u\n",felucca_dbg.last_us,cr_dbg.lat,shed_count,ua.rs_blocks,ua.r48,ua.cap_ready); slow=0; play_ms(200);
        trk[3].p[P_MUTE]=1; strike(36); trk[3].p[P_MUTE]=0;
#if CF_KICK_TRACE
        /* Same drum track, full budget, unrendered slot: this is a budget
         * eviction, even though the allocator immediately reuses the slot. */
        strike(36);
        for (unsigned p=0; p<3 && voices_busy_of(&trk[0]) < VBUDGET; p++)
            for (unsigned i=0; i<8 && voices_busy_of(&trk[0]) < VBUDGET; i++) {
                voice_t *m=&trk[p].v[i]; m->active=m->gate=1; m->stage=2; m->note=48+i;
            }
        cfk.voice->env_out=0; strike(38);
        clear_fixture_voices();
        play_ms(120);
        /* A deferred seq request can be cancelled without ever rendering. */
        cfk_request(); trk[3].xf_on=1; trk[3].xf=2; strike(36);
        trk_note_off(&trk[3],36);
        assert(!trk[3].xp_n); trk[3].xf_on=0; trk[3].xf=0;
        play_ms(5);
        cfk_request(); trk[3].xf_on=1; trk[3].xf=2; strike(36);
        play_ms(125); /* switch completion replays deferred notes at engine_block */
        assert(cfk.hit && cfk.hit->start>cfk_request_frame[cfk.hit-cfk_hits]);
        change_drum_engine_and_restore();
#endif
    }
    web_perf_reset();
    uint64_t before = perf_instr();
    play_ms(pattern || measure ? 16300 : 12300);
    uint64_t after = perf_instr();
    printf("instructions=%llu audio_instructions=%llu audio_halves=%llu packets=%u\n",(unsigned long long)(after-before),(unsigned long long)perf_sum,(unsigned long long)perf_n,packets);
#if CF_KICK_TRACE
    if (arm) {
        assert(cfk.state==2 && cfk.count && cfk.overflow==0 && request(0,0,0));
        page(wire);
        for (unsigned j=0;j<cfk.count;j++) { assert(request(2,2,j)); page(wire); }
        assert(!request(2,2,cfk.count));
        if (snare) {
            unsigned witnesses = 0, deadline = 0, distance = 0;
            assert(midi_attacks[38] && midi_attacks[36] && midi_attacks[36] != midi_attacks[38]);
            for (unsigned j = 0; j < cfk.count; j++) {
                assert(request(2,3,j)); page(wire);
                cfk_hit_t *h = &cfk_hits[j];
                cfk_release_t *r = &cfk_releases[j];
                if (h->reason == CK_OPEN || h->reason == CK_REFUSED) { assert(!r->count); continue; }
                assert(r->count && r->count <= CFK_PUBLICATIONS && r->queued <= UA_CAP_RING);
                if (h->reason == CK_DEADLINE) { assert((h->detail >> 8 & 255u) == 38u); deadline++; }
                for (unsigned k = 0; k < r->count; k++) {
                    cfk_publication_t *p = &r->recent[k];
                    assert(p->frame + (k + 1u) * CTL == h->end);
                    assert(p->block == p->frame / CTL % (HALF_FRAMES / CTL));
                    assert(p->deadline == (HALF_FRAMES + p->block * CTL) * DAC_TICKS / 24u);
                    /* Only the USB FIR advances this fixture's block clock.
                     * Thus publication precedes this block's USB cost. */
                    assert(p->elapsed == p->lag + p->block * (slow ? 850u : 100u));
                    witnesses++;
                }
                distance += r->after != 0;
            }
            assert(witnesses && distance && (!slow || deadline));
            assert(!request(2,3,cfk.count));
            printf("snare_publications=%u completed_deadline=%u release_distances=%u\n", witnesses, deadline, distance);
        } else assert(!request(2,3,0));
        printf("rows=%u row_bytes=%zu storage_bytes=%zu state_bytes=%zu\n",cfk.count,sizeof(cfk_hit_t),sizeof cfk_hits,sizeof cfk);
        if (!pattern && !measure) {
            unsigned reasons[]={CK_NATURAL,CK_RETRIGGER,CK_STOP,CK_NATURAL,CK_BUDGET,CK_REPLACED,CK_DEADLINE,CK_REFUSED,CK_BUDGET,CK_REFUSED,CK_STOP};
            for (unsigned j=0;j<cfk.count;j++)
                printf("%u: reason=%u at=%u end=%u dry=%x (%u,%u,%u,%u) wall=%u/%u\n", j,
                       cfk_hits[j].reason,cfk_hits[j].start,cfk_hits[j].end,cfk_hits[j].dry_mask,
                       cfk_hits[j].dry[0],cfk_hits[j].dry[1],cfk_hits[j].dry[2],cfk_hits[j].dry[3],
                       cfk_hits[j].history[0].wall,cfk_hits[j].history[1].wall);
            fflush(stdout);
            assert(cfk.count==sizeof reasons/sizeof *reasons);
            for (unsigned j=0;j<cfk.count;j++) assert(cfk_hits[j].reason==reasons[j]);
            cfk_hit_t *d=&cfk_hits[6];
            assert(d->category==5 && d->level && d->units && d->dry[0] && d->dry_mask==1);
            for (unsigned k=0;k<2;k++) assert(d->history[k].wall+d->history[k].lag > SHED_TICKS);
            assert(cfk_hits[0].dry_mask==15 && cfk_hits[0].dry[3] && cfk_hits[1].dry_mask==3);
            assert(cfk_hits[4].units>=VBUDGET);
        }
        if (midi && packets < 24010u) play_ms(24010u - packets);
        assert(request(1,1,0) && cfk.generation==2 && cfk.count==0 && cfk.target==36);
        for (unsigned i=0;i<CFK_CAP+2;i++) strike(36);
        assert(cfk.overflow==2 && cfk.count==CFK_CAP);
        cfk_request(); strike(36); assert(cfk.overflow==3 && cfk.count==CFK_CAP);
    }
#endif
    if (midi) fclose(midi);
    fclose(pcm); fclose(wire); return 0;
}
