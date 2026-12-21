/* SPDX-License-Identifier: GPL-3.0-only
 * Real panel, MIDI queue, player and synth. Build as cf_arp_pause_test.c.
 * Arguments 0..3 select a layout; cold exercises the power-on logo. */
#define CF_ARP_PAUSE_FIXTURE
#include "cf_arp_pause_test.c"

static void packet(unsigned s, unsigned n, unsigned v)
{
    CHECK(midi_enqueue((s>>4) | s<<8 | n<<16 | v<<24,1),"plant packet");
}
static void plant_disconnect(void)
{
    cf_bio_link=0; usb_midi_lost=1; pump(90);
    CHECK(!bio.pending && !bio.waiting && !cu.xroots && !cu.xkeys, "no pending plant keys");
}
static void key(int k)
{
    web_keys(1u<<k);pump(32);web_keys(0);pump(32);
}
static void plant_connect(void)
{
    ++cf_bio_session;cf_bio_link=1;
}

int main(int argc,char **argv)
{
    if (argc!=2) return 2;
    int cold=!strcmp(argv[1],"cold"), layout=atoi(argv[1]);
    web_boot();
    if(!cold) pump(1850);
    cs.chord.algo=layout;cs.chord.quantize=CF_Q_OFF;cs.chord.octave=0;
    cs.clock_in=1;cs.midi_out=1;cu.arp_on=0;cs.bass_on=0;
    cs.ch_chord=0;cs.bpm=92;bio_pref.mode=BIO_ROOTS;
    cf_send_config();cf_send_metro();pump(20);
    plant_connect();
    packet(0x91,58,82);packet(0xb1,90,100);pump(90);
    CHECK(cfc.hold && cf_sn.out.hold && !cfc.out.sounding && !ons,"automatic HOLD before audio");
    CHECK(cfc.cfg.quantize==CF_Q_FULL && cs.chord.quantize==CF_Q_OFF,"Full before first notes, Off retained");
    CHECK(cfa_k.on && cfa_mode()==CF_ARP_BIOTRON && cfa_style()==GARDEN_TIDE,
          "attach overrides a disabled live ARP even before the first display frame");
    CHECK(bio_cc_seen && bio.pending==1 && cf_bio_stats.notes==1,"sensor stays live");
    packet(0x81,58,0);pump(100);CHECK(!bio.pending,"tap discarded");
    packet(0x91,64,76);packet(0x92,64,77);pump(100);
    packet(0xb1,123,0);pump(70);
    CHECK(bio.pending==1,"other channel still owns the key");
    if(cold) CHECK(cf_intro_on,"ordinary splash goes first");
    unsigned budget=8500;
    while(bio.waiting && budget--) {
        CHECK(!cfc.out.sounding && !ons,"silent until both titles end");
        pump(1);
    }
    pump(22);
    CHECK(bio.guide==1 && !cfb.on && !bio.pending && ons==1,"only the held key enters once");
    unsigned note=cf_key_root_note(&cfc.cfg,CF_KEY_EXT+64);
    voice_t *v=trk_voice_of(&trk[0],note);
    CHECK(v && v->rise>30000 && held[0][note],"first voice begins near zero");
    CHECK(cfa_k.sn==1 && cfa_k.son[0] && cfa_k.garden_style==GARDEN_TIDE,"Tide starts on its pad");
    /* Switch off from the panel to exercise the non-ARP re-strike and fade too. */
    tap(EMU_B_HOME);tap(EMU_B_ARP);web_enc(EMU_E_K1,-1);pump(25);
    CHECK(!cfa_k.on && cfc.hold && cfc.out.sounding,"manual ARP off preserves HOLD");
    unsigned remaining=cfp_bio.left;
    panic_req |= 1u; pump(20);
    v=trk_voice_of(&trk[0],note);
    CHECK(v && v->rise>0 && v->rise<remaining && abs((int)v->rise-(int)cfp_bio.left)<=CTL,
          "a re-strike keeps the entrance ramp within one control block");
    packet(0x82,64,0);pump(125);
    CHECK(v && v->gate && v->rise>15500 && v->rise<18400,"held voice fades through half volume");
    packet(0x91,62,78);pump(20);
    note=cf_key_root_note(&cfc.cfg,CF_KEY_EXT+62);
    v=trk_voice_of(&trk[0],note);
    CHECK(v && v->rise>13500 && v->rise<17400,"new voice shares the same ramp");
    packet(0x81,62,0);pump(460);
    CHECK(v && !v->rise && !cfp_bio.left && cfc.nroots==1 && cfc.hold,"full level and HOLD");
    key(25);CHECK(!cfc.hold && !cfc.out.sounding,"manual HOLD off");
    tap(EMU_B_HOME);
    packet(0x91,65,82);pump(70);packet(0x81,65,0);pump(50);
    CHECK(!cfc.hold && !cfc.out.sounding,"input cannot re-enable HOLD");
    plant_disconnect();
    plant_connect();pump(200);packet(0x91,62,78);pump(45);
    CHECK(cfc.hold && !cfc.out.sounding,"reconnect re-arms once");
    tap(EMU_B_HOME);
    CHECK(!cfb.on && !bio.waiting && cfc.out.sounding && cfp_bio.left,"skip starts the same fade");
    packet(0x81,62,0);pump(70);plant_disconnect();
    CHECK(!cfc.hold && !cfc.out.sounding && !cfp.n && ons==offs,"unplug releases auto HOLD");
    key(25);
    CHECK(cfc.hold,"manual HOLD with no plant");
    plant_connect();pump(80);key(7);
    CHECK(cfc.out.sounding && cfc.nroots==1,"player can still play");
    plant_disconnect();
    CHECK(cfc.hold && cfc.out.sounding && cfc.root_key[0]==7,"manual HOLD survives cancellation");
    key(25);
    plant_connect();pump(200);tap(EMU_B_HOME);
    key(7);
    v=trk_voice_of(&trk[0],cf_key_root_note(&cfc.cfg,7));
    CHECK(cfp_bio.left && v && !v->rise,"manual notes bypass the plant ramp");
    plant_disconnect();
    CHECK(!cfc.hold && !cfc.nroots && ons==offs,"no stuck note after detach");
    if (layout >= CF_ALG_SIDE) {
        sq_ev_t e={.trk=SQ_CHORDS,.rootkey=25,.algo_oct=(3u<<2)|layout,.btns=1};
        sq_ev_t resolved;
        cf_chord_t old;
        CHECK(sq_resolve_now(&old,&e,&cs.chord,&resolved) && resolved.n==3 &&
              resolved.note[0]==78+12*CF_OCT_BASE && !old.hold, "old Side F# is a note in saved patterns");
    }
    /* Two plant channels still down at handoff must not cancel the
     * first ARP gate by being presented as two changes of harmony. */
    cs.arp.mode=CF_ARP_BIOTRON;cu.arp_on=1;cs.arp.rate=6;
    bio_pref.style=13;bio_pref.mode=BIO_ROOTS;cf_send_config();pump(30);
    plant_connect();pump(240);
    packet(0x91,62,78);packet(0x92,39,65);pump(60);
    unsigned start=ons;
    tap(EMU_B_HOME);
    CHECK(cfa_k.n==2 && cfa_k.idx==1 && cfa_k.sn==2 && ons==start+2 &&
          cfa_k.garden_style==GARDEN_TIDE && cfa_k.snote[0]==38+12*CF_OCT_BASE &&
          cfa_k.snote[1]==62+12*CF_OCT_BASE && /* Eb snaps down to D in C major. */
          trk_voice_of(&trk[0],cfa_k.snote[0]) && trk_voice_of(&trk[0],cfa_k.snote[1]),
          "Tide starts on the complete held chord, with both gates live");
    plant_disconnect();
    CHECK(!cfc.hold && !cfa_k.n && !cfa_k.cur_on && ons==offs,"no leftover plant ARP");
    CHECK(cfa_k.on && cfa_style()==13 && bio_arp(),"previous Push choice restored");
    printf("entry %s: %u on, %u off, %u failures\n",argv[1],ons,offs,failed);
    return !!failed;
}
