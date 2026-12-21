/* SPDX-License-Identifier: GPL-3.0-only
 * Host panel + actual MIDI and render paths. Same flags as cf_arp_pause_test.c. */
#define CF_ARP_PAUSE_FIXTURE
#include "cf_arp_pause_test.c"

static void plant(unsigned n, int down)
{
    unsigned status = down ? 0x91 : 0x81;
    CHECK(midi_enqueue((status>>4) | status<<8 | n<<16 | (down ? 78u<<24 : 0), 1), "USB input");
}

static void octave(unsigned button)
{
    web_buttons(1u<<button);
    pump(12);
    web_buttons(0);
    pump(8);
}

static void clear_notes(void)
{
    pump(680);
    for (unsigned ch=0; ch<2; ++ch)
        for (unsigned i=0; i<128; ++i)
            CHECK(!held[ch][i], "no held MIDI notes");
    CHECK(!cfa_k.cur_on && !cfa_k.sn && !cfa_k.n && !cfp.nb, "idle between phrases");
}

static void config(int style, int latch)
{
    cs.chord.octave=0;
    cs.arp.latch=latch;
    ui_open(SCR_ARP);bio.edit=1;
    web_enc(EMU_E_K1,style<8?-1:1);pump(40);
    int delta=(style&3)-(ui_arp_style()&3);
    if(delta){web_enc(EMU_E_K2,delta);pump(40);}
    CHECK(cfa_style()==style,"chosen style reaches the player");
    ui_open(SCR_HOME);
    cf_send_config();
    pump(40);
}

/* Saved CLOCK In, but no incoming transport. This input intentionally
 * falls between ticks if a free pattern keeps running during silence. */
static void cold_start(void)
{
    cs.bpm=110; cs.arp.rate=6; cs.arp.oct=2; cs.arp.latch=0;
    cs.clock_in=1; cs.arp.mode=CF_ARP_BIOTRON; cu.arp_on=1;
    bio_pref.unlocked=bio_pref.taught=1; bio_pref.style=13;
    cf_send_config();cf_send_metro();pump(1650);
    cf_bio_link=1; ++cf_bio_session; pump(5360);
    CHECK(cfc.hold && bio.guide, "connection enables HOLD before playing");
    web_keys(1u<<25); pump(32); web_keys(0); pump(32);
    CHECK(!cfc.hold, "manual release enables the isolated-note scenario");
    unsigned first=cfa_k.steps;
    for (unsigned i=0; i<19; ++i) {
        plant(62,1); pump(42);
        CHECK(cfa_k.sn==1 && cfa_k.son[0] && cfa_k.idx==1 && cfa_k.garden_style==GARDEN_TIDE,
              "a new isolated root starts Tide immediately");
        CHECK(trk_voice_of(&trk[0],cfa_k.snote[0]), "live voice active during the attack");
        plant(62,0);pump(1147);
        CHECK(!cfa_k.garden_started && !cfa_k.n, "local idle ends even with CLOCK In");
    }
    CHECK(bio.guide==1 && cfa_k.steps-first==19, "returning guide allows notes after the cue");
    CHECK(!sqp.on && !cfm.running && !dmp.on, "playing a plant does not start stored tracks");
    CHECK(cf_bio_stats.notes==19 && cf_bio_stats.roots==19 && cf_bio_stats.attacks==19,
          "separate USB, input and live ARP counts");
}

int main(int argc, char **argv)
{
    web_boot();
    if (argc==2 && !strcmp(argv[1],"cold")) {
        cold_start();
        printf("Cold boot, %u input / %u live / %u failures\n",cf_bio_stats.notes,cf_bio_stats.attacks,failed);
        return !!failed;
    }
    pump(1900);
    ++cf_bio_session; cf_bio_link=1; pump(100); tap(EMU_B_HOME);
    CHECK(cfc.hold, "HOLD is automatic after a skipped cue");
    web_keys(1u<<25); pump(32); web_keys(0); pump(32);
    CHECK(!cfc.hold, "test normal note-offs with auto HOLD switched off");
    cs.bpm=120; cs.arp.rate=4; cs.arp.oct=2; cs.arp.gate=80;
    cs.arp.mode=CF_ARP_BIOTRON; cu.arp_on=1; cs.clock_in=1;
    int full=argc==2 && !strcmp(argv[1],"full");
    if(!full){web_enc(EMU_E_K1,-2);pump(50);}
    CHECK(cfc.cfg.quantize==(full?CF_Q_FULL:CF_Q_OFF),"Full by default, manually selectable Off");
    cs.chord.algo=CF_ALG_TOP_LOCK;
    cs.midi_out=1; cs.ch_chord=0; cs.ch_bass=1; cs.bass_on=1;
    cf_send_metro();
    for (int i=0; i<8; ++i) {
        config(i<4 ? 4+i : 8+i, 0);
        plant(62,1); pump(40);
        voice_t *voice=trk_voice_of(&trk[0],50);
        CHECK(voice && held[0][50] && cfa_k.idx==1, "first beat audible");
        unsigned age=voice ? voice->age : 0, gate=cfa_k.gate_left;
        octave(EMU_B_OCTUP);
        CHECK(cfa_k.idx==1 && cfa_k.gate_left<gate && cfa_k.gate_left, "preserve pulse and gate");
        CHECK(held[0][62] && !held[0][50] && voice && voice->age==age &&
              voice->note==62 && voice->pitch_cur==62*16, "same voice up immediately, no new attack");
        octave(EMU_B_OCTDN);
        CHECK(held[0][50] && !held[0][62] && voice && voice->age==age &&
              voice->pitch_cur==50*16, "same voice back down");
        unsigned first=ons;
        plant(62,0); plant(62,1); pump(15);
        CHECK(held[0][50] && ons==first, "adjacent refresh leaves the rhythm in control");
        plant(62,0); clear_notes();
    }
    config(13,0);
    plant(62,1); pump(310);
    unsigned before=ons;
    octave(EMU_B_OCTUP);
    CHECK(ons==before && cfa_k.idx==2 && cfa_k.note[0]==62, "rest stays silent");
    pump(470);
    CHECK(cfa_k.idx==4 && held[0][62], "first attack after rest uses the new register");
    plant(62,0); clear_notes();

    config(14,1);
    web_keys(1u<<20);pump(40);web_keys(0);pump(40);
    plant(62,1);pump(80);plant(62,0);pump(35);
    CHECK(cfa_k.latched && cfa_k.n==3 && cfa_k.sn==3 && cfp.nb, "latched pad with bass");
    uint8_t bass=cfp.bass[0];
    octave(EMU_B_OCTUP);
    CHECK(held[0][62] && held[0][full?65:66] && held[0][69] && !held[0][50] &&
          held[1][bass+12] && !held[1][bass], "pad and bass move after key-up");
    pump(660);
    CHECK(cfa_k.latched && cfa_k.idx==4 && cfa_k.cur_on && held[0][62], "low bed with answer");
    octave(EMU_B_OCTDN);
    CHECK(held[0][50] && held[0][full?53:54] && cfa_k.note[0]==50, "pad and answer return together");
    cs.arp.latch=0; cf_send_config();clear_notes();

    config(4,0);
    web_keys(1u<<20);pump(40);web_keys(0);pump(40);
    cs.chord.octave=-3;cf_send_config();pump(25);
    plant(39,1);pump(40);
    CHECK(held[0][0], "low root at the MIDI floor");
    plant(39,0);clear_notes();
    CHECK(ons==offs,"balanced attacks and releases");
    printf("Biotron OCT and repeated USB notes, %u on / %u off, %u failures\n",ons,offs,failed);
    return !!failed;
}
