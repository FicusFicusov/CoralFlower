/* SPDX-License-Identifier: GPL-3.0-only
 * Real player, panel, input queue and CFQ6 store. Same flags as cf_arp_pause_test.c. */
#define CF_ARP_PAUSE_FIXTURE
#include "cf_arp_pause_test.c"

static void plant(unsigned note, int down)
{
    unsigned st = down ? 0x91 : 0x81;
    CHECK(midi_enqueue((st >> 4) | st << 8 | note << 16 | (down ? 78u << 24 : 0), 1), "plant input");
    pump(55);
}
static void attach(void)
{
    ++cf_bio_session;
    cf_bio_link = 1;
    pump(110);
    CHECK(cfc.hold && ui_arp_on() && cfa_k.on && cfa_mode()==CF_ARP_BIOTRON &&
          cfa_style()==GARDEN_TIDE,"each connection selects Tide and HOLD");
    if (cu.scr==SCR_SQED) {
        pump(5350);
        for(int i=0;i<3;++i) { web_enc(EMU_E_SELECT,1);pump(85); }
        CHECK(!bio.guide && cu.scr==SCR_SQED,"finish guide in the same editor");
    } else tap(EMU_B_HOME);
    pump(100);
}
static void detach(void)
{
    cf_bio_link=0; usb_midi_lost=1; pump(130);
    CHECK(!cfc.hold && !cfa_k.n && !cfa_k.sn && !cfa_k.cur_on,"no hanging plant notes");
}
static void restart_store(void)
{
    if (sqp.on) tap(EMU_B_PLAY);
    pump(1600);
    for (int i=0;i<400 && (sq_dirty || st_async_busy());++i) pump(100);
    CHECK(!sq_dirty && !st_async_busy(),"background writer finished");
    static sq_store_t expected;
    expected=sq_st;
    memset(&sq_st,0,sizeof sq_st);
    sq_load();
    CHECK(!memcmp(&expected,&sq_st,sizeof sq_st),"exact reload, including old steps");
}
static void new_take(void)
{
    attach();
    plant(62,1); plant(62,0);
    CHECK(cfa_k.garden_style==GARDEN_TIDE && cfa_k.n,"held live pattern");
    tap(EMU_B_REC);
    pump(2850);
    tap(EMU_B_REC);
    unsigned pat=squ.pat;
    sq_pat_t *p=&sq_st.pat[pat];
    CHECK(p->nev==1 && sq_bio_style(p->ev)==GARDEN_TIDE && p->ev[0].len>6,
          "HOME REC captures the plant already playing on an empty part");
    CHECK(p->ev[0].algo_oct & SQ_BIO_FULL,"capture Full in the REC queue");
    detach();
    CHECK(!ui_arp_on() && !cfa_k.on && !cu.arp_on && !cs.arp_keep,"prior Off restored");
    restart_store();
    sqp_start(pat,0); pump(65);
    CHECK((sqp.aon&1) && cfa_sq[0].garden_style==GARDEN_TIDE && cfa_sq[0].sn &&
          trk_voice_of(&trk[0],cfa_sq[0].snote[0]),"Tide is audible after unplug and reload");
    sqp_stop();pump(90);
}
static void overdub(unsigned trk)
{
    unsigned pat=trk+1, player=trk==SQ_LAYER;
    sq_pat_t *p=&sq_st.pat[pat];
    sq_fresh(p,4);
    p->follow=0;
    p->ev[0]=(sq_ev_t){.trk=trk,.n=3,.pos=0,.len=48,.note={48,52,55},.rootkey=255,.mask=0x91};
    p->ev[1]=p->ev[0];p->ev[1].pos=48;
    p->ev[2]=(sq_ev_t){.trk=SQ_BASS,.n=1,.pos=0,.len=84,.note={36},.rootkey=255,.mask=1};
    p->nev=3;p->hit[1][0]=0x1111;
    p->steps[trk][0]=4;
    sq_pat_t before=*p;
    squ.pat=pat;squ.trk=trk;
    ui_open(SCR_SQ);
    tap(EMU_B_EDIT);
    CHECK(cu.scr==SCR_SQED,"open existing part");
    attach();
    plant(61,1);plant(61,0);
    CHECK(!memcmp(p,&before,sizeof before),"an open frame never passively records the plant");
    tap(EMU_B_REC);pump(220);tap(EMU_B_REC);
    CHECK(p->arp==0 && p->nev==3 && !memcmp(p->ev,before.ev,3*sizeof(sq_ev_t)),"cancelled count-in");
    if(sqp.on) tap(EMU_B_PLAY);
    pump(850);
    before=*p;
    tap(EMU_B_REC);pump(1050);
    plant(68,1);plant(68,0);
    pump(1680);tap(EMU_B_REC);
    if(sqp.on) tap(EMU_B_PLAY);
    detach();
    int a=sq_at(p,trk,0,0), b=sq_at(p,trk,0,8);
    CHECK(a>=0 && b>=0 && p->nev==3 && sqp_arp_step(p,&p->ev[a]) &&
          sq_bio_style(&p->ev[a])==GARDEN_TIDE && (p->ev[a].algo_oct & SQ_BIO_FULL),
          "overwritten step gets Tide and Full");
    CHECK(b>=0 && !memcmp(&p->ev[b],&before.ev[1],sizeof(sq_ev_t)) &&
          !sqp_arp_step(p,&p->ev[b]),"next chord stays plain");
    CHECK(p->hit[1][0]==0x1111 && sq_count(p,SQ_BASS)==1 && !(p->arp&10u),"bass and drums unchanged");
    sq_pat_t after=*p;
    sq_undo();
    CHECK(!memcmp(p,&before,sizeof before),"undo restores prior ARP and notes");
    sq_undo();
    CHECK(!memcmp(p,&after,sizeof after),"redo restores just the take");
    restart_store();
    sqp_start(pat,0);pump(65);
    CHECK(cfa_sq[player].garden_style==GARDEN_TIDE && cfa_sq[player].sn,"play the recorded step");
    pump(1020);
    CHECK(!sqp.aon && (player?sqp.ln:sqp.n)==3,"play original chord intact");
    sqp_stop();pump(80);
    tap(EMU_B_HOME);
}
static void mixed(void)
{
    unsigned pat=5;
    sq_pat_t *p=&sq_st.pat[pat];
    sq_fresh(p,4);
    p->follow=0;p->arp=1;
    sq_ev_t old={.trk=SQ_CHORDS,.n=3,.pos=48,.len=48,.note={48,52,55},.rootkey=255,.mask=0x91};
    sq_put(p,&old);
    squ.pat=pat;squ.trk=SQ_CHORDS;ui_open(SCR_SQ);tap(EMU_B_EDIT);
    attach();
    web_keys(1u<<7);pump(100);web_keys(0);pump(100);
    CHECK(p->nev==2 && p->arp==1 && !memcmp(p->ev,&old,sizeof old) &&
          sq_bio_style(&p->ev[1])==GARDEN_TIDE,"frame writes Tide beside existing ARP Down");
    detach();
    sqp_start(pat,0);pump(60);
    CHECK(cfa_sq[0].mode==CF_ARP_BIOTRON && cfa_sq[0].sn,"tagged step plays as Tide");
    pump(990);
    CHECK(cfa_sq[0].mode==CF_ARP_DOWN && cfa_sq[0].cur==55 && !cfa_sq[0].recorded_style,
          "existing downward arpeggio still starts from the top");
    sqp_stop();pump(100);
    tap(EMU_B_ARP);
    CHECK(!(p->arp&1),"track manually disabled");
    attach();
    sq_ev_t extra=old;
    extra.pos=24;extra.len=12;extra.btns=sq_capture_buttons(1);
    int i=sq_put_played(p,&extra);
    sq_touch();
    CHECK(i==2 && sqp_arp_step(p,&p->ev[i]) && !sqp_arp_step(p,&p->ev[0]) &&
          !sqp_arp_step(p,&p->ev[1]),"recording does not revive bypassed ARP on other steps");
    tap(EMU_B_ARP);tap(EMU_B_ARP);
    CHECK(cfa_k.on && (p->arp&1),"manual re-enable allows live Tide in the editor");
    detach();
    sq_del(p,2);sq_del(p,1);sq_touch();
    CHECK(!p->arp && p->nev==1 && !memcmp(p->ev,&old,sizeof old),
          "last tagged step removed: no stale selective track switch");
    tap(EMU_B_HOME);
}
static void follow_quantize(void)
{
    unsigned pat=6;
    sq_pat_t *p=&sq_st.pat[pat];
    sq_fresh(p,4);
    cs.chord.algo=CF_ALG_TOP_LOCK;cs.chord.tonic=0;cs.chord.scale=CF_SC_MAJOR;
    cs.chord.quantize=CF_Q_BASIC;cs.chord.octave=0;cf_send_config();pump(80);
    /* Same physical D and M on both steps. First take was played in Basic. */
    sq_ev_t old={.trk=SQ_CHORDS,.n=3,.pos=48,.len=36,.rootkey=9,.btns=1u<<8,
                 .algo_oct=(3u<<2)|CF_ALG_TOP_LOCK,.note={50,54,57},.root=2,.mask=0x91};
    sq_put(p,&old);
    squ.pat=pat;squ.trk=SQ_CHORDS;ui_open(SCR_SQ);tap(EMU_B_EDIT);
    attach();
    web_keys((1u<<9)|(1u<<20));pump(130);web_keys(0);pump(130);
    CHECK(p->follow && p->nev==2 && (p->ev[1].algo_oct & SQ_BIO_FULL),"Full in the editor frame");
    for(int pass=0;pass<2;pass++){
        if(pass){detach();restart_store();}
        sq_ev_t a,b;
        CHECK(!memcmp(&old,p->ev,sizeof old),"old Follow step unchanged");
        CHECK(sq_resolve(&sqp.cm,&p->ev[0],&cfc.cfg,&a) && a.mask==0x91 &&
              sq_resolve(&sqp.cm,&p->ev[1],&cfc.cfg,&b) && b.mask==0x89 && b.root==2,
              "Basic D major and recorded D minor survive unplug and reload");
        sqv_update(p);
        CHECK(sqv.mask[0]==0x91 && sqv.mask[1]==0x89,"same harmonies displayed and played");
        if(!pass){
            /* Live HOLD owns this part. First verify it is not doubled,
             * then let go on the panel to listen to the stored part. */
            sqp_start(pat,0);pump(55);
            CHECK(!sqp.aon && cfa_k.n && cfc.out.mask==0x89,"live HOLD plays the minor chord once");
            sqp_stop();pump(90);
            web_keys(1u<<25);pump(70);web_keys(0);pump(100);
            CHECK(!cfc.hold && !cfa_k.n,"released the live part before playback");
        }
        sqp_start(pat,0);pump(55);
        CHECK((sqp.aon&1) && sqp.dmask==0x89 && cfa_sq[0].garden_style==GARDEN_TIDE &&
              cfa_sq[0].sn && trk_voice_of(&trk[0],cfa_sq[0].snote[0]),"Tide plays the new minor chord");
        pump(1000);
        CHECK(!sqp.aon && sqp.dmask==0x91 && sqp.n==3 && sqp.note[1]%12==6 &&
              trk_voice_of(&trk[0],sqp.note[1]),"the existing D major still sounds its F sharp");
        sqp_stop();pump(90);
    }
    tap(EMU_B_HOME);
}
static void boundaries(void)
{
    cs.arp.mode=CF_ARP_BIOTRON;cu.arp_on=1;bio_pref.style=13;
    cf_send_config();pump(90);
    CHECK(sq_capture_buttons(7)==7,"unlocked Biotron without a cable uses normal track rules");
    attach();
    tap(EMU_B_ARP);
    web_enc(EMU_E_K2,-1);pump(80);
    CHECK(cfa_mode()==CF_ARP_STRUM_DOWN && sq_capture_buttons(7)==7,"ordinary mode with cable");
    web_enc(EMU_E_K2,1);pump(80);
    tap(EMU_B_ARP);web_enc(EMU_E_K2,-1);pump(80);
    sq_ev_t e={.trk=SQ_LAYER,.n=1,.len=12,.btns=sq_capture_buttons(7)};
    CHECK(sq_bio_style(&e)==13 && (e.btns&SQ_BUTTONS)==7,"capture manually selected Push");
    detach();
    CHECK(ui_arp_on() && cfa_k.on && !cfc.hold,"prior On restored");
    sq_pat_t p={0};sq_fresh(&p,4);
    p.nev=SQ_NEV;p.ev[0].len=72;p.ev[0].trk=SQ_LAYER;
    e.pos=12;
    CHECK(sq_put_played(&p,&e)<0 && p.ev[0].len==72 && !p.arp,"full pattern rejects insert without truncation");
    e.pos=0;
    CHECK(sq_put_played(&p,&e)>=0 && p.nev==SQ_NEV,"full pattern accepts replacement");
}
int main(void)
{
    web_boot();pump(2100);
    cs.bpm=120;cs.clock_in=0;cs.arp.rate=4;cs.arp.mode=CF_ARP_DOWN;cu.arp_on=0;
    cf_send_config();cf_send_metro();pump(100);
    new_take();
    overdub(SQ_CHORDS);overdub(SQ_LAYER);
    mixed();
    follow_quantize();
    boundaries();
    printf("Biotron takes: %u checks, %u failures\n",checks,failed);
    return !!failed;
}
