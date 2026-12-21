/* SPDX-License-Identifier: GPL-3.0-only
 * Host-only. Actual UI, simulated panel & USB session; no unlock in production
 * without the host's descriptor check. Optional RGB24 + WAV at 30 fps. */
#define CF_ARP_PAUSE_FIXTURE
#include "cf_arp_pause_test.c"
static FILE *frames;
static unsigned frame;
static void show(unsigned count)
{
    while(count--) {
        unsigned ms=(frame+1)*1000/30-frame*1000/30;
        pump(ms);
        if (frames) {
            static uint8_t rgb[240*240*3];
            for (int i=0;i<240*240;++i) {
                uint16_t p=emu_hal.lcd[i], c=p>>8|p<<8;
                rgb[i*3]=(c>>11)*255/31;
                rgb[i*3+1]=((c>>5)&63)*255/63;
                rgb[i*3+2]=(c&31)*255/31;
            }
            CHECK(fwrite(rgb,sizeof rgb,1,frames)==1,"frame written");
        }
        frame++;
    }
}
static void press(int b) {web_buttons(1u<<b);show(2);web_buttons(0);show(2);}
static void turn(int e,int n) {web_enc(e,n);show(5);}
static void check_card_position(void)
{
    /* Check the rendered frame, independent of the animation's origin. */
    int top=(FB_H-200)/2, left=(FB_W-208)/2;
    CHECK(fb[top*FB_W+FB_W/2]==5 && fb[(FB_H-top-1)*FB_W+FB_W/2]==4 &&
          fb[(FB_H/2)*FB_W+left]==4 && fb[(FB_H/2)*FB_W+FB_W-left-1]==4,
          "Biotron card has equal margins on opposite sides");
}
static void check_guide_pair(void)
{
    /* Both charts must be readable at once, even after the old 2.2 s
     * auto-advance time. Sample the key faces, not the travelling light. */
    int lower=0;
    for(int k=0;k<CF_NKEYS;++k) {
        int up=cf_key_is_upper(k), index;
        int button=cf_key_role_cfg(&cs.chord,k,&index)==CF_ROLE_BUTTON;
        int y=BIO_GUIDE_KEYS+(up?0:12)+2;
        for(int m=BIO_ROOTS;m<=BIO_KEYS;++m) {
            int x=(m==BIO_KEYS?130:14)+lower*6-(up?3:0)+1;
            uint8_t pixel=fb[y*FB_W+x];
            if(button && (m==BIO_ROOTS || cf_is_off(&cs.chord,index)))
                CHECK(pixel==FL_BG3,"chords disabled in ROOTS and HOLD disabled in both");
            else {
                int hue=button?FL_R_ROSE:FL_R_JADE;
                CHECK(pixel==FL_C(hue,0) || pixel==FL_C(hue,1),"paired note and chord maps");
            }
        }
        lower+=!up;
    }
}
static void check_bloom_turn(void)
{
    /* Freeze the wind and stars. When the firefly returns, only the tips
     * of its four rays should change at the instant it lands. */
    static uint8_t before[(BIO_GUIDE_BASE-BIO_GUIDE_TOP)*FB_W];
    uint32_t origin=cv_turn_ms;
    uint8_t *scene=fb+BIO_GUIDE_TOP*FB_W;
    for(int beat=1;beat<=14;beat++) {
        cv_turn_ms=cu.now-beat*330u+1;
        bio_guide_draw();
        memcpy(before,scene,sizeof before);
        --cv_turn_ms;
        bio_guide_draw();
        int changed=0;
        for(size_t i=0;i<sizeof before;i++) changed+=scene[i]!=before[i];
        CHECK(changed<=8,"open petals survive a returning firefly");
    }
    cv_turn_ms=origin;
    bio_guide_draw();
}
static void midi_in_bio(unsigned s,unsigned d,unsigned v) {
    CHECK(midi_enqueue((s>>4)|(s<<8)|(d<<16)|(v<<24),1),"MIDI queue");
}
int main(int argc,char**argv) {
    web_boot();
    if (argc==2) {
        bio_pref.unlocked=bio_pref.taught=1;
        cf_bio_link=1; ++cf_bio_session;
        pump(500);
        CHECK(cf_intro_on && !bio.intro,"regular title first");
        pump(1600);
        CHECK(!cf_intro_on && bio.intro,"flower after boot");
        pump(5300);
        CHECK(!bio.intro && bio.guide==1 && cf_bio_stats.guide=='1',
              "first frame presented even on a returning cold boot");
        cf_bio_link=0;pump(70);
        CHECK(!bio.guide && cf_bio_stats.guide=='1',"unplug keeps the evidence for USB");
        return !!failed;
    }
    pump(1900);
    CHECK(!bio_pref.unlocked && screen_pages(SCR_GLO)==GLO_BIOTRON,"locked factory");
    tap(EMU_B_ARP); web_enc(EMU_E_K2,12); pump(80);
    CHECK(cs.arp.mode==CF_ARP_STRUM_DOWN,"only nine modes at first");
    web_enc(EMU_E_K2,-12);pump(80);tap(EMU_B_ARP);
    CHECK(cu.scr==SCR_HOME,"normal ARP button");
    if(argc==3) {
        frames=fopen(argv[1],"wb");wav=fopen(argv[2],"wb");
        if (!frames||!wav)return 2;
        header(0);
    }
    cf_bio_link=1; ++cf_bio_session;
    show(32);
    CHECK(bio.intro && bio_pref.unlocked && cfb.bio,"discovery and chime");
    CHECK(ui_arp_on() && bio_arp() && cfa_k.on && cfc.hold &&
          !strcmp(garden_group[ui_arp_style() >> 3],"Duo R") &&
          !strcmp(garden_lines[ui_arp_style()].name,"Tide"),"automatic live defaults");
    check_card_position();
    show(126);
    CHECK(bio.guide==1 && !cfb.on,"start guide after the full cue");
    CHECK(cfb.mid.pos==2*sizeof bio_mid && cfb.side.pos==2*sizeof bio_side,"both streams reached the end");
    show(93);
    turn(EMU_E_SELECT,1); CHECK(bio.guide==2,"role guide");
    check_guide_pair();
    show(100);
    check_guide_pair();
    turn(EMU_E_SELECT,1);show(96); CHECK(bio.guide==3,"ARP guide");
    check_bloom_turn();
    turn(EMU_E_SELECT,1);show(10);
    CHECK(!bio.guide && bio_pref.taught && cf_bio_stats.guide=='F',"finish");
    midi_in_bio(0x91,62,78);midi_in_bio(0xb1,90,64);show(20);
    CHECK(bio_note[62]==255&&bio.level&&bio_cc==64,"root and plant signal");
    midi_in_bio(0x92,62,54);midi_in_bio(0x81,62,0);show(12);
    CHECK(bio_note[62]==255,"same note on another channel");
    midi_in_bio(0x82,62,0);show(5);
    CHECK(!bio_note[62],"last release");
    press(EMU_B_HOME);show(28);CHECK(bio_pref.mode==BIO_KEYS,"HOME switches mode");
    check_card_position();
    press(EMU_B_GLO);turn(EMU_E_SELECT,-1);show(53);
    CHECK(cu.page[SCR_GLO]==GLO_BIOTRON,"dedicated page");
    press(EMU_B_HOME); CHECK(bio_pref.mode==BIO_KEYS,"HOME from GLO does not switch roles");
    press(EMU_B_ARP);
    turn(EMU_E_K1,-1);turn(EMU_E_K2,-1);
    CHECK(!ui_arp_on() && !cfa_k.on && ui_arp_mode()==CF_ARP_STRUM_DOWN,"manual choices win");
    turn(EMU_E_K1,1);turn(EMU_E_K2,1);show(30);
    CHECK(cu.scr==SCR_ARP&&bio_arp()&&ui_arp_on()&&cfa_k.on,"new mode");
    press(EMU_B_ARP);
    CHECK(bio.edit && bio.depth_ms && bio.depth_ms<BIO_DEPTH_MS,"entering Biotron settings");
    show(17);
    CHECK(bio.edit && bio.depth_ms==BIO_DEPTH_MS,"edit with ARP");
    turn(EMU_E_K1,-1);turn(EMU_E_K2,-2);
    CHECK(ui_arp_style()==4 && cfa_style()==4,"start turning from Duo R Tide");
    turn(EMU_E_K1,1);turn(EMU_E_K2,2);turn(EMU_E_K3,5);turn(EMU_E_K4,10);
    CHECK(bio_pref.style==14&&bio_pref.change==85&&bio_pref.seed==11,"all controls");
    web_keys((1u<<9)|(1u<<15));show(105);
    CHECK(cfa_k.n==4&&cfa_k.idx,"panel plays through settings");
    press(EMU_B_ARP);show(50);
    CHECK(!bio.edit&&!cu.page[SCR_ARP],"back to Pattern");
    web_keys(0);show(12);
    if (frames) {
        fclose(frames);rewind(wav);header(wav_frames);fclose(wav);wav=0;frames=0;
        CHECK(peak>300&&peak<32767,"audible preview");
    }
    turn(EMU_E_SELECT,1);press(EMU_B_ARP);
    unsigned midway=bio.depth_ms;
    CHECK(midway && midway<BIO_DEPTH_MS && !cv_slide(),"ARP takes over from SELECT");
    press(EMU_B_ARP);
    CHECK(!bio.edit && bio.depth_ms<midway && cu.page[SCR_ARP]==1,"reverse to Feel in place");
    tap(EMU_B_ARP);web_enc(EMU_E_K2,-1);pump(40);
    CHECK(bio.edit && ui_arp_style()==13 && bio.depth_ms>=BIO_TITLE_MS,"knob takes effect during entry");
    turn(EMU_E_K2,1);show(16);
    tap(EMU_B_ARP);
    CHECK(!bio.edit && bio.depth_ms && bio.depth_ms<BIO_DEPTH_MS,"leaving Biotron settings");
    turn(EMU_E_SELECT,-1);
    CHECK(!bio.depth_ms && !cu.page[SCR_ARP],"SELECT takes over from ARP");
    turn(EMU_E_SELECT,1);
    press(EMU_B_ARP);press(EMU_B_HOME);
    CHECK(cu.scr==SCR_HOME&&!bio.edit&&!bio.depth_ms,"exit via HOME");
    for(int layout=0;layout<4;++layout) {
        cs.chord.algo=layout;cf_send_config();pump(50);
        int found=0;
        for(int k=0;k<27;++k) {
            int idx;
            if (cf_key_role_cfg(&cs.chord,k,&idx)==CF_ROLE_BUTTON&&cf_is_off(&cs.chord,idx)){
                midi_in_bio(0x91,k+53,96);pump(45);
                CHECK(!bio_note[k+53]&&!cu.xkeys,"never HOLD");
                midi_in_bio(0x81,k+53,0);pump(40);found++;
            }
        }
        CHECK(found==1 && cfc.hold,"same protected HOLD in all four layouts");
    }
    midi_in_bio(0x91,63,100);pump(70);
    CHECK(bio_note[63] && cu.xkeys,"CHORDS uses panel notes");
    cf_bio_link=0;usb_midi_lost=1;pump(250);
    CHECK(!bio_note[63]&&!cu.xkeys&&!cu.xroots&&!bio.linked,"detach");
    CHECK(!ui_arp_on() && !cfa_k.on && !cs.arp_keep,"switching off and on cannot overwrite prior Off");
    CHECK(cf_settings_write(0)>=0,"flash write");
    cf_bio_prefs_t old=bio_pref;
    bio_pref=(cf_bio_prefs_t)CF_BIO_DEFAULT;
    cs.arp.mode=0; cf_settings_load();
    CHECK(!memcmp(&bio_pref,&old,sizeof old)&&bio_arp(),"saved settings and permanent unlock");
    CHECK(cfs_current_hash()==cfs_saved,"no repeated save");
    cf_bio_link=1; ++cf_bio_session;pump(4000);
    CHECK(bio.intro,"full scene repeats");
    pump(1050);
    CHECK(bio.intro && bio.guide==1,"the departing card already covers Living Flower");
    /* The title and its caption are visible as the connection card slides away. */
    static uint8_t heading[BIO_GUIDE_TOP*FB_W];
    memcpy(heading,fb,sizeof heading);
    tap(EMU_B_OCTUP);
    pump(220);
    CHECK(!bio.intro && bio.guide==1,"octave during the last slide cannot bypass the guide");
    uint8_t header_now[sizeof heading];
    memcpy(header_now,fb,sizeof heading);
    bio_dusk();
    CHECK(!memcmp(heading,fb,sizeof heading),"same heading under the card and after the cue");
    tap(EMU_B_OCTDN);
    CHECK(bio.guide==1 && !memcmp(header_now,fb,sizeof heading),
          "playing controls keep the first page visible");
    CHECK(cfs_current_hash()==cfs_saved,"showing the guide does not rewrite settings");
    tap(EMU_B_HOME);
    CHECK(!bio.guide && bio_pref.mode==old.mode && cf_bio_stats.guide=='H',
          "exit without changing the player's role");
    tap(EMU_B_GLO);web_enc(EMU_E_K4,1);pump(80);
    CHECK(bio.guide==1 && cf_bio_stats.guide=='H',"manual replay leaves automatic guide history alone");
    tap(EMU_B_HOME);
    CHECK(cu.scr==SCR_HOME&&!bio.guide,"skip guide");
    /* Plant notes must not suppress the title music, even on the
     * first USB packet. Exiting or unplugging fades it. */
    ++cf_bio_session;
    pump(550);
    midi_in_bio(0x91,65,80);pump(120);
    CHECK(bio.intro && cfb.bio && cfb.on && !bio_note[65] && bio.pending==1,"silent held note during cue");
    midi_in_bio(0x81,65,0);pump(70);
    CHECK(cfb.on && !cfb.yield && !bio.pending,"the first release preserves the cue, no delayed tap");
    tap(EMU_B_HOME);pump(50);
    CHECK(!bio.intro && !bio.guide && !cfb.on && cf_bio_stats.guide=='S',"HOME cancels the cue");
    ++cf_bio_session;pump(620);
    CHECK(cfb.on && cfb.bio,"reconnected after cancelling");
    cf_bio_link=0;usb_midi_lost=1;pump(80);
    CHECK(!bio.intro && !cfb.on && !bio_note[65],"no chime or stuck key after unplug");
    bio_pref.mute=1;cf_bio_link=1;++cf_bio_session;pump(700);
    CHECK(bio.intro && !cfb.on,"sound off leaves the picture intact");
    pump(4700);CHECK(bio.guide==1 && !cfb.on,"muted connection still starts the guide");
    tap(EMU_B_HOME);
    cf_bio_link=0;usb_midi_lost=1;pump(80);
    /* A selection made in a previous build keeps its slot on disk while
     * the shared player and the display use its R counterpart. */
    tap(EMU_B_ARP);tap(EMU_B_ARP);
    CHECK(bio.edit,"open settings after reconnect");
    for(unsigned slot=0;slot<16;slot++) {
        bio_pref.style=slot;
        cf_settings_record();
        cs=cf_rec.s;
        cfs_read_bio();
        cf_send_config();pump(35);
        cf_knob_t group={0},style={0},change={0},seed={0};
        ui_knob_info(0,&group);ui_knob_info(1,&style);
        ui_knob_info(2,&change);ui_knob_info(3,&seed);
        CHECK(bio_pref.style==slot && cfp_cfg.bio_style==(slot|4),"old IDs preserved, variations live");
        CHECK(!strcmp(group.val,slot<8?"Notes R":"Duo R") &&
              !strcmp(style.val,garden_lines[slot|4].name),"only R in both cells");
        CHECK(!change.dis && !seed.dis,"variations always available");
        turn(EMU_E_K1,slot<8?-1:1);
        CHECK(bio_pref.style==slot,"a turn at the end leaves old data intact");
        turn(EMU_E_K1,slot<8?1:-1);
        CHECK(bio_pref.style==((slot|4)^8),"one detent changes banks without changing style position");
    }
    for(int bank=0;bank<2;bank++) {
        turn(EMU_E_K1,bank?1:-1);turn(EMU_E_K2,-5);
        for(int i=0;i<4;i++) {
            if(i)turn(EMU_E_K2,1);
            CHECK(cfp_cfg.bio_style==bank*8+4+i,"four styles in each R bank");
        }
    }
    printf("Biotron frames=%u peak=%u checks=%u failed=%u\n",frame,peak,checks,failed);
    return !!failed;
}
