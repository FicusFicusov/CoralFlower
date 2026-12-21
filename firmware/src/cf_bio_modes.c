/* SPDX-License-Identifier: GPL-3.0-only
 * One map of the physical keys, at three sizes. Side has notes in both
 * rows. Read the actual layout, including a moved HOLD, just as input does. */
enum { BIO_HOME_MAP, BIO_CARD_MAP, BIO_GUIDE_MAP };
static int bio_guide_center(int mode) { return mode==BIO_KEYS?178:62; }
static uint8_t bio_mode_tint(int mode)
{
    return mode==BIO_KEYS?FL_C(FL_R_ROSE,0):FL_C(FL_R_FIRE,0);
}
static void bio_keyboard(int map,int mode,int y,int t)
{
    int small=map==BIO_HOME_MAP, card=map==BIO_CARD_MAP;
    int pitch=small?3:card?10:6;
    int left=small?26:(card?120:bio_guide_center(mode))-8*pitch;
    int row=small?4:12, lower=0;
    for(int k=0;k<CF_NKEYS;++k) {
        int idx, up=cf_key_is_upper(k);
        int x=left+pitch*lower-(up?pitch/2:0);
        lower+=!up;
        int button=cf_key_role_cfg(&cs.chord,k,&idx)==CF_ROLE_BUTTON;
        int enabled=!button || (mode==BIO_KEYS && !cf_is_off(&cs.chord,idx));
        int h=up?row-1:row+row/3, yy=y+(up?0:row);
        int w=pitch-1;
        if(small) {
            int hit=bio.level && ((cu.xkeys>>k)&1u);
            uint8_t c=!enabled?FL_INK3:hit?FL_INK:
                      button?FL_C(FL_R_ROSE,1):FL_C(FL_R_JADE,1);
            fb_rect(x-1,yy-1,w+2,h+2,FL_BG);
            fb_rect(x,yy,w,h,c);
            if(enabled) fb_hline(x,yy,w,hit?FL_INK:button?FL_C(FL_R_ROSE,0):C_ACC(0));
        } else if(card) {
            int dt=t-170-bio_abs(x+w/2-120)*3;
            int lit=enabled && dt>0;
            int lift=lit?bio_sin(bio_unit(dt,0,270)/2,4):0;
            yy-=up?lift:0;
            fb_rbox(x,yy,w,h,1,lit?(button?24:17):26);
            fb_rbox(x,yy,w,h-3,1,lit?(button?13:14):30);
            fb_hline(x+1,yy,w-2,lit?(button?12:19):4);
            if(lift>=3) bio_spark(x+w/2,yy+4,2,36);
            if(!enabled) fb_hline(x+3,yy+h/2,3,23);
        } else {
            /* The two examples share a beat. Notes match across the pair,
             * while only CHORDS can light up the chord buttons. */
            int lit=enabled && ((cu.now/360u)%16u)==(unsigned)(lower-1);
            uint8_t hue=button?FL_R_ROSE:FL_R_JADE;
            fb_rbox(x,yy,w,h,1,enabled?FL_C(hue,3):FL_BG3);
            if(enabled) {
                fb_rbox(x,yy,w,h-2,1,FL_C(hue,lit?0:1));
                if(lit) bio_glint(x+2,yy+h/2-1,2,FL_INK);
            } else fb_hline(x+1,yy+h/2,3,FL_INK3);
        }
    }
}

static void bio_home_status(void)
{
    if(!cf_bio_link || bio.intro || bio.switched ||
       cu.pop==POP_ALGO || cu.pop==POP_SOUND_CHORD || cu.pop==POP_SOUND_LAYER ||
       cu.pop==POP_SOUND_BASS) return;
    int y=Y_VIEW+H_VIEW-19;
    int mode=bio_pref.mode;
    int tint=bio_mode_tint(mode);
    bio_board(13,y,1,0,bio.level);
    for(int i=-1;i<=1;i+=2) {
        bio_gem(50+i*25,y-5,2,FL_BG);
        bio_gem(50+i*25,y-5,1,tint);
    }
    fb_text_halo(&CF_FONT_UI,50-fb_text_w(&CF_FONT_UI,bio_modes[mode],1)/2,
                 y-11,bio_modes[mode],tint,FL_BG,1);
    bio_keyboard(BIO_HOME_MAP,mode,y+3,0);
    /* The current mapping stays by the sensor. The action sits under
     * KEY / SCALE, with the beat lane free even in seven. */
    const char *hint="press [HOME]";
    char target[12]="for ";
    str_cpy(target+4,bio_modes[bio_next_mode()],sizeof target-4);
    int w=chip_text(0,0,hint,FL_INK,0);
    draw_chip_text(FB_W-6-w,y-18,hint,FL_INK);
    fb_text_halo(&CF_FONT_UI,FB_W-6-(w+fb_text_w(&CF_FONT_UI,target,1))/2,
                 y-2,target,FL_INK,FL_BG,1);
    if(bio.level) {
        unsigned age=cu.now-bio_pulse;
        int phase=cu.now%1080u;
        /* A light travels along the line under the playing rows. */
        for(int i=0;i<=59;++i) {
            int dy=bio_sin(i*9,2);
            int yy=y+11+dy;
            int d=i-phase/14;
            fb_pset(18+i,yy,d>=-10 && d<=0?FL_C(FL_R_JADE,1):FL_C(FL_R_JADE,3));
            if(!d) bio_glint(18+i,yy,1,tint);
        }
        /* Keep the spark in the keyboard margin, clear of the low leaves. */
        if(bio_pulse && age<300u)
            bio_glint(80+(int)age/36,y+9-bio_sin(age*512/300,7),age<210u?2:1,tint);
    }
}

/* A seed in an orbit of fireflies. The two sprays grow outwards, then
 * the pulse reaches the keys. In Side the petals become coral polyps. */
static void bio_spray(int t,int base,int side,int keys,int sea)
{
    static const uint8_t pink[]={12,13,9,8},gold[]={10,35,8,7};
    int length=bio_mul(64,bio_out(t,90,540));
    int prev=base+29;
    for(int i=0;i<=length;++i) {
        int x=120+side*(10+i);
        int y=base+29-(i*i)/95+bio_sin(i*10+t/3,2);
        fb_vline(x,y,prev+4-y,17);
        fb_vline(x,y,prev+2-y,sea?50:14);
        prev=y;
        if(i!=23 && i!=43 && i!=64) continue;
        int u=bio_out(t,130+i*3,430+i*3);
        int sway=bio_sin(t/2+side*i*6,2);
        int h=bio_mul((i==43?39:23)+sway,u), tip=y-h;
        int end=x+side*(i==64?6:-4)+sway;
        fb_line(x,y,end,tip,sea?50:14);
        fb_line(x+side,y,end+side,tip,sea?51:15);
        for(int j=0;j<h/2;++j) {
            int dy=j*3/4, w=bio_sin(j*1024/h,4);
            int xx=x+side*j,yy=y-7-dy;
            fb_vline(xx,yy-w,w,sea?50:14);
            fb_vline(xx,yy,w,sea?51:16);
        }
        int open=keys || i==43;
        int size=bio_mul(open?(i==43?262:175):100,u);
        if(sea) {
            for(int a=0;a<7;++a) {
                int p=t/6+a*146,r=size/24+bio_sin(p+t/2,1);
                int xx=end+bio_cos(p,r), yy=tip+bio_sin(p,r);
                fb_line(end,tip,xx,yy,keys?13:35);
                bio_gem(xx,yy,size/100,keys?12:10);
            }
            bio_gem(end,tip,size/54,11);
        } else if(open) {
            bio_corolla(end,tip,size,u,sway,keys?pink:gold);
            int age=t-480-side*(i-23)*6;
            if(age>0 && age<480) {
                int p=age*1024/480;
                bio_spark(end+side*bio_sin(p/2,5),tip-5-p/60,bio_sin(p/2,3),10);
            }
        }
        else {
            bio_gem(end,tip+1,size/18,15);
            bio_gem(end,tip-1,size/23,8);
            bio_gem(end,tip-2,size/30,10);
        }
    }
}

static void bio_switch_card(void)
{
    int t=(int)(cu.now-bio.switched),keys=bio_pref.mode==BIO_KEYS;
    int top=bio_open_card(t,175,BIO_MODE_IN,BIO_MODE_OUT,BIO_MODE_MS,0);
    int base=top+114, tint=keys?12:10;
    int r=bio_mul(36,bio_out(t,0,380));
    bio_circle(120,base,r+3,26,1);
    bio_circle(120,base,r,4,0);
    bio_circle(120,base,r-4,3,1);
    for(int i=0;i<24;i++) {
        int p=i*1024/24+t/8;
        int x=120+bio_cos(p,r),y=base+bio_sin(p,r);
        if(i%6) fb_pset(x,y,5);
        else bio_spark(x,y,2+bio_sin(p+t,1),tint);
    }
    for(int side=-1;side<=1;side+=2) {
        bio_spray(t,base,side,keys,!cfc_is_top(cs.chord.algo));
        bio_spark(120+side*79,top+69,3+bio_sin(t+side*193,2),tint);
        bio_spark(120+side*45,base-32,2+bio_cos(t+side*193,1),11);
    }
    int y=base+bio_sin(t/2,2)+bio_mul(19,1024-bio_out(t,0,240));
    bio_board(120,y,2,1,48+bio_cos(t*2,46));
    const char *name=bio_modes[bio_pref.mode];
    fb_text_c(&CF_FONT_UI,120,top+47,name,keys?24:6,2);
    fb_text_c(&CF_FONT_UI,120,top+45,name,tint,2);
    for(int i=-1;i<=1;i+=2) {
        fb_hline(i<0?48:165,top+55,27,23);
        bio_gem(120+48*i,top+55,2,tint);
    }
    /* ROOTS sends a single golden pulse down each arc to the notes.
     * CHORDS answers above the board with pollen from the open flowers. */
    if(!keys) for(int i=-3;i<=3;++i) {
        int end=bio_mul(24,bio_out(t,220+40*bio_abs(i),520+40*bio_abs(i)));
        for(int j=0;j<end;j++) {
            int x=120+i*j, yy=base+30+j*3/4-bio_sin(j*20,bio_abs(i)*3);
            fb_pset(x,yy,5);
            if(j && ((t/25+40-bio_abs(i)*4)%32)==j) bio_spark(x,yy,2,10);
        }
    }
    bio_keyboard(BIO_CARD_MAP,bio_pref.mode,top+166,t);
    fb_text_c(&CF_FONT_UI,120,top+205,keys?"Notes + chords":"Notes only",11,1);
    fb_unclip();
}
static void bio_overlay(int mode)
{
    if(mode) bio_switch_card();
    else bio_title();
}
