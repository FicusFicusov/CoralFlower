/* SPDX-License-Identifier: GPL-3.0-only
 * Title card, first connection guide, HOME instrument and the ARP branch. */
#include "cf_bio_art.h"

static void bio_glint(int x, int y, int r, uint8_t c)
{
    fb_hline(x-r, y, 2*r+1, c);
    fb_vline(x, y-r, 2*r+1, c);
    fb_pset(x,y,FL_INK);
}
static void bio_mark(const uint8_t *p, int w, int h, int x, int y, int scale, uint8_t c)
{
    for (int j=0, a=0; j<h; ++j)
        for (int i=0; i<w; ++i, ++a)
            if (p[a>>3] & (128u >> (a&7))) fb_rect(x+i*scale,y+j*scale,scale,scale,c);
}
#include "cf_bio_title.c"
/* Page illustrations use the UI palette. A matching miniature blossom marks
 * a chord, a closed bud marks one note and a resting step shows a seed. */
static void bio_floret(int x,int y,int size,int tilt,uint8_t ramp)
{
    uint8_t eye=fl_eye_ramp(ramp);
    uint8_t inks[]={FL_C(ramp,0),FL_C(ramp,1),FL_C(eye,0),FL_C(eye,1)};
    bio_corolla(x,y,size,1024,tilt,inks);
}
static void bio_leaf(int x,int y,int side,int w,int height)
{
    for (int i=0;i<w;i++) {
        int a=i*512/w,dy=height*i/w,h=bio_sin(a,w/4);
        fb_vline(x+side*i,y-dy-h,2*h+1,FL_C(FL_R_JADE,2));
        fb_vline(x+side*i,y-dy-h,h,FL_C(FL_R_JADE,1));
        fb_pset(x+side*i,y-dy,FL_C(FL_R_JADE,3));
        if (i>w/2) fb_pset(x+side*i,y-dy-h,FL_C(FL_R_JADE,1));
    }
}
static void bio_bug(int x,int y,int lit)
{
    fb_rbox(x-3,y-3,7,7,2,C_ACC(3));
    fb_rbox(x-2,y-2,5,5,1,C_ACC(1));
    bio_glint(x,y,lit?4:2,C_ACC(0));
}
static void bio_living(int x,int y,int s,int on)
{
    int wave=bio_sin(cu.now/2,2), reach=on?bio.level/32:0;
    int head=x+wave,top=y-15*s-reach,stem=y+4*s-top;
    for (int j=0;j<=stem;j++) {
        int u=j*1024/stem;
        int dx=head-bio_sin(u/2,2*s)-bio_mul(wave,u);
        fb_hline(dx-s,top+j,2*s+1,FL_C(FL_R_LIME,2));
        fb_hline(dx-s,top+j,s,FL_C(FL_R_LIME,1));
    }
    bio_leaf(x,y+s,1,s*9,s*6+wave);
    bio_leaf(x-2*s,y-6*s,-1,s*6,s*3-wave);
    bio_floret(head,top,s*152+reach*7,wave,FL_R_ROSE);
    int by=y-10*s;
    bio_board(x-27*s,by,2,0,on?bio.level:-1);
    if (on) bio_signal(x-21*s,by,x-8*s,6,cu.now%1340u);
}
static int bio_stem(int x,int t)
{
    return bio_sin(x*5+t,4)+bio_sin(x*9-t,2);
}
/* SELECT moves sideways. ARP lifts the parent title into the top bar.
 * Use the two native font sizes, keeping each word whole on slow frames.
 * The subtitle follows the visible title. Input follows the button. */
static int bio_arp_head(void)
{
    const char *parent=CF_ARP_NAME[CF_ARP_BIOTRON];
    int t=bio.depth_ms;
    int child=t>=BIO_TITLE_MS;
    if (!t) {
        draw_head(parent);
        return 0;
    }
    if (!child) {
        int rise=bio_ease(t,0,BIO_TITLE_MS);
        fb_text_halo(&CF_FONT_UI,6+bio_mul(14,rise),HEAD_Y-bio_mul(5,rise),
                     parent,FL_INK,FL_BG,2);
    } else {
        int lift=bio_ease(t,BIO_TITLE_MS,345);
        int x=44+bio_mul(32,bio_out(t,BIO_TITLE_MS,305)), y=20-bio_mul(19,lift);
        fb_clip(0,Y_TOP,FB_W,Y_VIEW+H_VIEW);
        if (lift>860) draw_chevron(65,Y_TOP+5,1,C_ACC(1));
        fb_text_halo(&CF_FONT_UI,x,y,parent,lift>650?FL_INK2:FL_INK,FL_BG,1);
        fb_clip(0,Y_VIEW,FB_W,Y_VIEW+H_VIEW);
        fb_text_halo(&CF_FONT_UI,6,HEAD_Y+5-bio_mul(5,lift),
                     garden_lines[ui_arp_style()].name,lift<150?FL_INK2:FL_INK,FL_BG,2);
    }
    draw_icon(234,HEAD_Y+14,SCR_ARP,C_ACC(1));
    return child;
}

/* One wave travels out along the two halves of the stem, then back in
 * on return. Only the drawing moves, never the sequencer's playhead. */
static int bio_wave(int x)
{
    int t=bio.depth_ms-2*bio_abs(x-96);
    return t>0 && t<220 ? bio_sin(t*512/220,1024) : 0;
}
static void bio_pollen(int center,int y)
{
    for(int side=-1;side<=1;side+=2) {
        for(int i=0;i<5;i++) {
            int t=bio.depth_ms-23*i;
            int arc=bio_sin(bio_unit(t,0,320)/2,1024);
            if(arc<=0) continue;
            int x=center+side*bio_mul(102,bio_ease(t,0,320));
            int h=y-bio_mul(arc,17+i*2)+bio_sin(t*4+i*179,i+1);
            int r=bio_mul(arc,5-i);
            if(r) bio_glint(x,h,r,i?FL_C(FL_R_FIRE,0):C_ACC(0));
        }
    }
}
/* The normal GLO/ARP backdrop can otherwise put a second plant right
 * through the buds and the button hint. Keep one little night sky here. */
static void bio_horizon(int x0,int y)
{
    fb_rbox(x0-4,y-4,224,63,2,FL_L0);
    fb_rect(x0-4,y+24,224,22,FL_L1);
    fb_checker(x0-4,y+24,224,4,FL_L0);
    for(int i=0;i<17;i++) {
        int x=x0+3+i*13, yy=y+(i*23)%25;
        fb_pset(x,yy,bio_sin(cu.now/3+i*233,9)>5?FL_INK3:FL_L2);
    }
}
static void bio_branch(int x0,int y,int style,int run)
{
    int len=garden_lines[style].length;
    uint32_t step=run && cf_sn.arp_idx ? cf_sn.arp_idx-1 : cu.now/290u;
    const char *pattern=garden_phrase(style,bio_pref.seed,bio_pref.change,step/len);
    int at=step%len,wind=(cu.now/9u)&1023u;
    /* HOME colours the chord by its root, including inversions. The
     * player retains the latched chord after the physical keys go up. */
    unsigned n=bio.guide?0:run?cf_sn.arp_n:cf_sn.out.n;
    const uint8_t *notes=run?cf_sn.arp_note_list:cf_sn.out.note;
    uint8_t root=n?fl_plant_ramp(cf_sn.out.root_pc):FL_R_ROSE;
    unsigned bed=0;
    int left=x0+12,base=y+44;
    int moving=bio.depth_ms && bio.depth_ms<BIO_DEPTH_MS;
    for (int i=-5;i<198;i++) {
        int h=base+bio_stem(i,wind);
        fb_vline(left+i,h,3,FL_C(FL_R_JADE,2));
        fb_pset(left+i,h,FL_C(FL_R_JADE,1));
        if (i%32==7) bio_leaf(left+i,h+1,1,9,-4);
    }
    for (int i=0;i<len;i++) {
        char kind=garden_kind(pattern[i]);
        if(kind=='C'||kind=='P') bed=kind=='P' && n>2?n-2:0;
        int dx=i*192/(len-1), x=left+dx,h=base+bio_stem(dx,wind);
        int lift=kind=='L'?15:kind=='F'?18:kind=='M'?20:kind=='H'?23:21;
        int wave=moving?bio_wave(dx):0;
        lift+=bio_mul(6,wave);
        int tip=h-lift, side=i&1?1:-1,lit=i==at;
        if(kind=='-') {
            /* A held step extends the previous stem along the branch. */
            int from=left+(i-1)*192/(len-1);
            for(int q=from;q<=x;q++)
                fb_vline(q,base+bio_stem(q-left,wind)-3,2,lit?C_ACC(0):C_ACC(2));
        } else if(kind=='.') {
            fb_rbox(x-2,h-1,5,5,1,FL_C(FL_R_JADE,3));
            fb_rect(x-1,h,3,2,lit?C_ACC(0):FL_INK2);
        } else {
            int tall=kind=='C'||kind=='P';
            int drift=bio_sin(2*wind+dx*5,2);
            for(int j=0;j<lift;++j) {
                int xx=x+drift*(lift-j)/lift+side*bio_sin(j*512/lift,2);
                fb_hline(xx-1,tip+j,2,FL_C(FL_R_JADE,2));
                fb_pset(xx-1,tip+j,FL_C(FL_R_JADE,1));
            }
            bio_leaf(x+side,h-3,side,len>12?5:8,5);
            if(tall) bio_floret(x+drift,tip,(lit?162:144)+bio_mul(94,wave),0,root);
            else {
                int xx=x+drift;
                uint8_t ramp=FL_R_ROSE;
                if(n) {
                    /* The sounding note also covers voice-leading on chord changes. */
                    uint8_t note=run && lit && cf_sn.arp_idx ? cf_sn.arp_note :
                                 notes[garden_voice(pattern,i,n,bed)];
                    ramp=fl_plant_ramp(note);
                }
                uint8_t eye=fl_eye_ramp(ramp);
                fb_rbox(xx-4,tip-2,9,7,2,FL_C(FL_R_JADE,2));
                fb_rbox(xx-3,tip-5,7,9,2,FL_C(ramp,2));
                fb_rbox(xx-3,tip-4,6,6,1,FL_C(ramp,1));
                fb_rect(xx-2,tip-5,3,4,FL_C(ramp,0));
                fb_rect(xx-1,tip-4,2,3,lit?FL_INK:FL_C(eye,0));
                fb_pset(xx,tip-6,FL_C(ramp,0));
                if(wave>220) bio_floret(xx,tip,bio_mul(210,wave),side,ramp);
            }
            if(lit) bio_glint(x+drift,tip,2,FL_C(FL_R_FIRE,0));
        }
    }
    if(moving) bio_pollen(left+96,base-7);
    /* Stay over the current step while playing. In preview the firefly
     * arches from one step to the next, including rests. */
    int u=run || at==len-1?0:bio_ease(cu.now%290u,125,290);
    int x=left+(192*(1024*at+u)/(len-1)+512)/1024;
    int yy=y+5-bio_sin(u/2,3)+bio_sin(wind*3,1);
    bio_bug(x,yy,bio_sin(wind*4,8)>2);
}
static void bio_tip(int x0,const char *text)
{
    int w=chip_text(0,0,text,FL_INK2,0);
    fb_rect(x0+104-w/2,VIEW_Y+60,w+8,15,FL_BG);
    draw_chip_text(x0+108-w/2,VIEW_Y+62,text,FL_INK2);
}
#include "cf_bio_modes.c"
static const char *bio_mode_notes(int mode)
{
    return mode==BIO_KEYS?"Notes + chords":"Notes only";
}
static void view_biotron(int x0)
{
    int y=VIEW_Y,x=x0+55;
    bio_horizon(x0,y);
    bio_board(x,y+24,2,0,cf_bio_link?bio.level:-1);
    fb_rect(x+27,y+5,108,11,FL_L0);
    fb_text(&CF_FONT_UI,x+30,y+5,cf_bio_link?"Connected":"Disconnected",cf_bio_link?C_ACC(0):FL_INK2,1);
    fb_text(&CF_FONT_UI,x+30,y+20,bio_mode_notes(bio_pref.mode),FL_INK,1);
    for(int i=0;i<16;++i) {
        int h=4+i/2;
        fb_rbox(x+30+i*7,y+51-h,5,h,1,i*8<bio.level?C_ACC(1):FL_BG3);
    }
    bio_tip(x0,"turn [KNOB4] for the guide");
}
/* GUIDE is a full-screen lesson, independent of the page behind it. */
enum { BIO_GUIDE_CAPTION=42, BIO_GUIDE_TOP=80, BIO_GUIDE_BASE=BIO_GUIDE_TOP+100,
       BIO_GUIDE_KEYS=BIO_GUIDE_TOP+33, BIO_GUIDE_NAV=205 };
static void bio_guide_sky(void)
{
    /* Same ordered dusk and hills as HOME. The four-pixel gradient
     * repeats across a row, so compute its colours just once per row. */
    const int y=BIO_GUIDE_TOP;
    for(int j=0;j<BIO_GUIDE_BASE-y;j++) {
        int t=fl_sky_t(j,94);
        uint8_t band[4];
        for(int x=0;x<4;x++) band[x]=fl_grad(FL_DUSK,5,t,x,j/2);
        for(int x=0;x<FB_W;x++) fb[(y+j)*FB_W+x]=band[(x>>1)&3];
    }
    for(int x=0;x<FB_W;x+=2) {
        int far=fl_hill_far(x/2,BIO_GUIDE_BASE),near=fl_hill_near(x/2,BIO_GUIDE_BASE);
        fb_rect(x,far,2,near-far,FL_L0);
        fb_rect(x,near,2,BIO_GUIDE_BASE-near,FL_BG);
    }
    if(bio.guide==2) return;  /* keep the keyboard labels clear */
    for(int i=0;i<26;i++) {
        int x=6+i*9,yy=y+6+i*49%66;
        int p=bio_sin(cu.now/2+i*258,8);
        if(p>4 && i%3==0) bio_glint(x,yy,p/3,FL_C(FL_R_PEACH,0));
        else fb_pset(x,yy,p>0?FL_INK3:FL_L2);
    }
}
/* Both examples stay visible. The reader does not have to wait for a
 * timed switch to compare the same key on two different layouts. */
static void bio_guide_modes(void)
{
    for (int m=BIO_ROOTS; m<=BIO_KEYS; ++m) {
        int x=bio_guide_center(m);
        fb_text_c(&CF_FONT_UI,x,BIO_GUIDE_TOP+1,bio_modes[m],bio_mode_tint(m),2);
        bio_keyboard(BIO_GUIDE_MAP,m,BIO_GUIDE_KEYS,0);
        const char *notes=bio_mode_notes(m);
        fb_text_halo(&CF_FONT_UI,x-fb_text_w(&CF_FONT_UI,notes,1)/2,BIO_GUIDE_TOP+70,notes,FL_INK,FL_BG,1);
        fb_text_c(&CF_FONT_UI,x,BIO_GUIDE_TOP+85,m==BIO_ROOTS?"You choose":"Biotron chooses",FL_INK2,1);
        fb_text_c(&CF_FONT_UI,x,BIO_GUIDE_TOP+97,"the chord type",FL_INK2,1);
    }
}

/* Eight blooms for the two banks of four. Bounce back at the end like
 * the Up/Down arpeggiator. Keep the preview independent of live notes. */
static void bio_guide_arp(void)
{
    static const uint8_t height[8]={27,43,57,36,49,61,43,29};
    static const uint8_t rose[]={FL_C(FL_R_ROSE,0),FL_C(FL_R_ROSE,1),
                                 FL_C(FL_R_FIRE,0),FL_C(FL_R_FIRE,1)};
    enum { BEAT=330, PERIOD=14*BEAT };
    int t=(cu.now-cv_turn_ms)%PERIOD, step=t/BEAT;
    int at=step<7?step:14-step,dir=step<7?1:-1;
    int u=bio_ease(t%BEAT,55,BEAT);
    for(int i=0;i<8;i++) {
        /* A returning firefly can reach an open flower. Let the earlier
         * bloom finish instead of snapping back to a bud for one frame. */
        int dt=PERIOD,pop=0,bloom=0;
        for(int pass=0;pass<2;pass++) {
            int age=t-(pass?14-i:i)*BEAT;
            if(age<0) age+=PERIOD;
            if(age>=1590) continue;
            if(age<dt) dt=age;
            int open=bio_out(age,0,125);
            int lift=open-bio_ease(age,205,880);
            int spread=open-bio_ease(age,770,1590);
            if(lift>pop) pop=lift;
            if(spread>bloom) bloom=spread;
        }
        int x=22+28*i,side=i&1?1:-1;
        int sway=bio_sin(cu.now/3+i*93,2);
        int h=height[i]+bio_mul(4,pop), y=BIO_GUIDE_BASE-h;
        for(int j=0;j<h;j++) {
            int stem=x+bio_sin(512*j/h,side*4)+sway*j/h;
            int yy=BIO_GUIDE_BASE-1-j;
            fb_hline(stem-1,yy,3,FL_C(FL_R_JADE,2));
            fb_pset(stem-1,yy,FL_C(FL_R_JADE,1));
            if(j==h/3) bio_leaf(stem,yy,side,12,7+sway);
            if(j==h/2) bio_leaf(stem,yy,-side,10,6-sway);
        }
        bio_corolla(x+sway,y,193+bio_mul(31,bloom)+bio_mul(106,pop),
                    575+bio_mul(449,bloom),sway,rose);
        if(dt>125 && dt<645) {
            int rise=bio_out(dt,125,645);
            draw_icon1(x-4+bio_sin(rise/2,side*5),y-16-bio_mul(14,rise),
                       SCR_SQ,dt<405?FL_C(FL_R_FIRE,0):FL_INK2);
        }
    }
    int py=height[at]+bio_mul(height[at+dir]-height[at],u);
    bio_bug(22+28*at+bio_mul(28*dir,u),BIO_GUIDE_BASE-py-16-bio_sin(u/2,15),u<230);
}
static void bio_guide_draw(void)
{
    static const char *const title[]={"Living Flower","Play modes","8 ARP styles"};
    int pg=bio.guide-1;
    fb_fill(FL_BG);
    fb_text_c(&CF_FONT_UI,120,10,title[pg],FL_INK,2);
    if (pg!=1) {
        draw_chip_text_c(BIO_GUIDE_CAPTION,pg?"Find Biotron in [ARP]":"Attach both clips to a plant.",FL_INK);
    } else if(cf_bio_link) {
        fb_text_c(&CF_FONT_UI,120,BIO_GUIDE_CAPTION,"On the main screen",FL_INK2,1);
        draw_chip_text_c(BIO_GUIDE_CAPTION+16,"press [HOME] to switch",FL_INK);
    }

    bio_guide_sky();
    fb_clip(0,BIO_GUIDE_TOP,FB_W,pg==1?BIO_GUIDE_NAV:BIO_GUIDE_BASE);
    if (!pg) bio_living(157,BIO_GUIDE_BASE-12,3,cf_bio_link);
    else if (pg==1) bio_guide_modes();
    else bio_guide_arp();
    fb_unclip();

    draw_chip_text_c(BIO_GUIDE_NAV,pg==2?"[SELECT] done":"[SELECT] next",FL_INK2);
    draw_page_marks(98,BIO_GUIDE_NAV+19,pg,3,pg>0,1);
}
