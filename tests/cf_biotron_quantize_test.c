/* SPDX-License-Identifier: GPL-3.0-only
 * Host panel, player and pattern store. Same flags as cf_arp_pause_test.c. */
#define CF_ARP_PAUSE_FIXTURE
#include "cf_arp_pause_test.c"

static void quantize(int q)
{
    cf_knob_t value={0},key={0},scale={0};
    CHECK(cu.scr==SCR_HOME,"HOME");
    ui_knob_info(0,&value);ui_knob_info(1,&key);ui_knob_info(2,&scale);
    CHECK(!strcmp(value.val,Q_NAME[q]) && cfc.cfg.quantize==q,"panel and player agree");
    CHECK(!!key.dis==(q==CF_Q_OFF) && !!scale.dis==(q==CF_Q_OFF),"KEY and SCALE availability");
}
static void connect_plant(void)
{
    cf_bio_link=1; ++cf_bio_session; pump(100);
    CHECK(cfc.cfg.quantize==CF_Q_FULL && cfc.hold && cfa_style()==GARDEN_TIDE,"Full from the first frame");
    tap(EMU_B_HOME);pump(70);
    quantize(CF_Q_FULL);
}
static void unplug(int q)
{
    cf_bio_link=0; usb_midi_lost=1; pump(140);
    quantize(q);
    cfs_snapshot();
    CHECK(cf_rec.s.chord.quantize==q,"no temporary Full in saved settings");
}
static void turnq(int d,int expected)
{
    web_enc(EMU_E_K1,d);pump(100);quantize(expected);
}

int main(void)
{
    web_boot();pump(2100);
    cs.chord.algo=CF_ALG_TOP_LOCK;cs.chord.tonic=0;cs.chord.scale=CF_SC_MAJOR;
    cs.chord.quantize=CF_Q_OFF;cf_send_config();pump(70);
    quantize(CF_Q_OFF);
    connect_plant();
    cfs_snapshot();
    CHECK(cf_rec.s.chord.quantize==CF_Q_OFF,"auto Full must not overwrite Off on save");
    turnq(1,CF_Q_FULL);  /* already at the upper limit */
    cfs_snapshot();
    CHECK(cf_rec.s.chord.quantize==CF_Q_OFF,"no accidental save at knob limit");
    web_enc(EMU_E_K2,1);pump(110);CHECK(cs.chord.tonic==1,"unlocked KEY");
    web_enc(EMU_E_K2,-1);pump(110);CHECK(cs.chord.tonic==0,"back to C");
    tap(EMU_B_HOME);pump(1520);quantize(CF_Q_FULL);
    unplug(CF_Q_OFF);
    turnq(1,CF_Q_BASIC);
    connect_plant();
    cfs_snapshot();
    CHECK(cf_rec.s.chord.quantize==CF_Q_BASIC,"saved Basic survives a connection");
    int major=-1,root=-1;
    for(int k=0;k<CF_NKEYS;k++){
        int role,idx;role=cf_key_role_cfg(&cfc.cfg,k,&idx);
        if(role==CF_ROLE_BUTTON && idx==8)major=k;
        if(role==CF_ROLE_ROOT && cf_key_root_note(&cfc.cfg,k)%12==2)root=k;
    }
    if(major<0||root<0)return 2;
    sq_ev_t old={.trk=SQ_CHORDS,.rootkey=root,.btns=1<<8,.algo_oct=(3u<<2)|CF_ALG_TOP_LOCK,.len=16};
    sq_ev_t now;
    CHECK(sq_resolve(&sqp.cm,&old,&cfc.cfg,&now) && now.mask==0x91,"existing Follow chord still D major");
    web_keys((1u<<root)|(1u<<major));pump(200);
    CHECK(cfc.out.root_pc==2 && cfc.out.mask==0x89,"live D major becomes D minor in C major");
    web_keys(0);pump(80);
    unplug(CF_Q_BASIC);
    connect_plant();
    turnq(-1,CF_Q_BASIC);
    turnq(-1,CF_Q_OFF);
    tap(EMU_B_HOME);pump(1510);quantize(CF_Q_OFF);
    connect_plant(); /* USB re-enumeration without an intervening UI frame */
    unplug(CF_Q_OFF);
    connect_plant();
    turnq(-1,CF_Q_BASIC);turnq(1,CF_Q_FULL);
    unplug(CF_Q_FULL);
    connect_plant();unplug(CF_Q_FULL);
    printf("Auto Full: %u checks, %u failures\n",checks,failed);
    return !!failed;
}
