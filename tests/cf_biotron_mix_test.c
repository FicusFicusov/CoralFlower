/* SPDX-License-Identifier: GPL-3.0-only
 * Four actual sequencer tracks, including both ARP players, across the
 * connection animation. Simulated time is not a hardware deadline test. */
#define CF_ARP_PAUSE_FIXTURE
#include "cf_arp_pause_test.c"
int main(int argc, char **argv)
{
    web_boot(); pump(1800);
    sq_pat_t *p=&sq_st.pat[0];
    sq_fresh(p,4);
    p->bars=1; p->follow=0;
    for(int i=0;i<4;++i) p->tb[i]=1;
    p->arp=(1u<<SQ_CHORDS)|(1u<<SQ_LAYER);
    p->ev[0]=(sq_ev_t){.trk=SQ_CHORDS,.n=4,.len=96,.mask=0x491,.note={50,53,57,60},.root=2,.rootkey=255};
    p->ev[1]=(sq_ev_t){.trk=SQ_BASS,.n=1,.len=84,.note={38},.root=2,.rootkey=255};
    p->ev[2]=(sq_ev_t){.trk=SQ_LAYER,.n=3,.len=96,.mask=0x91,.note={65,69,72},.root=5,.rootkey=255};
    p->nev=3;
    p->hit[0][0]=0x1111; p->hit[1][0]=0x1010; p->hit[3][0]=0x5555;
    bio_pref.unlocked=1;bio_pref.style=14;bio_pref.seed=11;bio_pref.change=100;
    cs.arp.mode=CF_ARP_BIOTRON;cs.arp.rate=6;cs.arp.gate=81;
    cs.bpm=128;cs.ch_chord=0;cs.ch_bass=1;cs.ch_layer=2;cs.ch_drums=9;cs.midi_out=1;
    cf_send_config();cf_send_metro();pump(100);
    sqp_start(0,0);
    unsigned active[4]={0}, all=0, before=cu.frames;
    for(int i=0;i<1200;i++){
        if(i==40){++cf_bio_session;cf_bio_link=1;}
        if(i==800){cf_bio_link=0;usb_midi_lost=1;}
        if(i%20==0&&cf_bio_link) midi_enqueue(0xb|0xb1<<8|90<<16|((i/20)%5+61)<<24,1);
        unsigned bar=sqp.nbar;
        pump(8);
        if (bar != sqp.nbar || i==0) {
            unsigned expected=sqp.nbar*16u+1u;
            CHECK(cfa_sq[0].idx==expected&&cfa_sq[1].idx==expected,"12-step motif continues through the bar line");
        }
        int n=0;
        for(int k=0;k<4;k++){
            unsigned voiced=0;
            for(int v=0;v<NVOICE;v++)voiced |= trk[k].v[v].active;
            active[k]+=!!voiced;n+=!!voiced;
        }
        all+=n==4;
        if(i==350)CHECK(bio.intro&&sqp.on&&cfm.running,"intro while playing");
        if(i==760)CHECK(!bio.intro && bio.guide==1 && cf_bio_stats.guide=='1' && sqp.on,
                        "Living Flower presented with all tracks running");
    }
    printf("four tracks %u/%u/%u/%u simultaneous=%u frames=%u bar=%u notes=%u\n",
        active[0],active[1],active[2],active[3],all,cu.frames-before,sqp.nbar,ons);
    CHECK(all>50 && sqp.nbar>=5 && cu.frames-before>80,"playing and drawing");
    CHECK(cfa_sq[0].steps && cfa_sq[1].steps,"both track ARPs have played");
    sqp_stop();pump(100);
    CHECK(!sqp.aon&&!cfa_sq[0].sn&&!cfa_sq[1].sn,"release both ledgers");
    for (int c=0;c<16;c++) for(int k=0;k<128;k++)CHECK(!held[c][k],"no stuck MIDI notes after stop");
    if(argc>1) {
        /* Optional capture replay. A line contains ms, status, note/CC, value. */
        FILE *f=fopen(argv[1],"r"); if(!f)return 2;
        unsigned ms,s,k,v,last=0,note=0,cc=0;
        ++cf_bio_session;cf_bio_link=1;
        cu.arp_on=1;cf_send_config();
        unsigned start=ons;
        while(fscanf(f,"%u %x %u %u",&ms,&s,&k,&v)==4) {
            if(ms>last)pump(ms-last);
            last=ms;
            if((s&240)==144)note++;
            if((s&240)==176&&k==90)cc++;
            CHECK(midi_enqueue((s>>4)|(s<<8)|(k<<16)|(v<<24),1),"replay captured packets");
        }
        fclose(f);pump(40);
        CHECK(!midi_in_overflow&&bio_cc_seen&&bio.level&&ons>start,"plant input + ARP");
        if (last>5500) {
            CHECK(!bio.intro && bio.guide==1 && cf_bio_stats.guide=='1',
                  "continuous MIDI notes and CC90 leave the first guide page visible");
        }
        cf_bio_link=0;usb_midi_lost=1;pump(100);
        CHECK(!cu.xroots&&!cu.xkeys&&!cfa_k.n&&!cfa_k.sn&&!cfa_k.cur&&!cfp.nb,"unplug releases plant");
        printf("replay %u ms notes=%u CC90=%u MIDI out=%u failed=%u\n",last,note,cc,ons-start,failed);
    }
    return !!failed;
}
