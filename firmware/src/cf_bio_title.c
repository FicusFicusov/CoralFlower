/* SPDX-License-Identifier: GPL-3.0-only
 * CoralFlower × Biotron. The connection card shares its clock with the cue
 * (tools/gen_biotron_cue.cjs). Curves are Q10. No sprite framebuffer. */
static const uint32_t bio_inks[] = {
    0x000000,0x100b19,0x181020,0x291839,0x4a2441,0x915071,0x84402e,0xb43018,0xf67508,0xffc629,
    0xffe698,0xeeeee6,0xf7b1ac,0xe86879,0x20b673,0x186d41,0x186d6a,0x083839,0x5ab629,0xb4e24a,
    0xd6e34c,0xaca194,0x5a504a,0x66446c,0x680c26,0xcf753a,0x3a2040,0x653044,0x331926,0x24142f,
    0x382032,0xffffff,0xff8050,0xff533f,0xd13838,0xffaf48,0xfff6bc,0x21142d,0x321c3c,0x522544,
    0x82304a,0xbf4850,0xf57048,0xffa442,0xffd971,0xfff1af,0xfffadb,0x362037,0x673144,0xac4948,
    0x82aba2,0x466a74,0x2a354a
};
static void bio_palette(void)
{
    for (unsigned i=0; i<sizeof bio_inks/sizeof *bio_inks; i++) {
        uint32_t c=bio_inks[i];
#if !defined CF_EMU && !defined CF_PANEL_PLAIN
        c=cf_panel_fix(c,i>5);
#endif
        cf_pal[i]=c;
    }
    fb_palette(cf_pal,64);
}
static void bio_dusk(void)
{
    /* Only the first frame and the two slides need to draw the page below.
     * One indexed screen, including when the USB page is behind us. */
    static const uint8_t dark[64]={
        0,1,2,3,23,26,3,0, 26,4,3,2,26,4,3,2,
        26,4,3,2,26,3,2,1, 26,3,2,1,26,3,2,1,
        26,4,3,2,26,4,3,2, 26,3,2,1,26,3,2,1,
        26,3,2,1,26,3,2,1, 1,2,3,3,1,2,3,3
    };
    for (int i=0;i<FB_W*FB_H;++i) fb[i]=dark[fb[i]&63u];
}
static int bio_abs(int n) { return n<0?-n:n; }
static int bio_mul(int x,int q) { return (x*q+512)>>10; }
static int bio_unit(int t,int a,int b) { return t<a?0:t>=b?1024:(t-a)*1024/(b-a); }
static int bio_out(int t,int a,int b)
{
    int s=1024-bio_unit(t,a,b);
    return 1024-bio_mul(bio_mul(s,s),s);
}
static int bio_ease(int t,int a,int b)
{
    int s=bio_unit(t,a,b);
    return bio_mul(bio_mul(s,s),3072-2*s);
}
static int bio_sin(int a,int r) { return (fl_fsin((unsigned)a&1023u)*r+8192)>>14; }
static int bio_cos(int a,int r) { return bio_sin(a+256,r); }
static void bio_spark(int x,int y,int r,int c)
{
    if (r<1) return;
    int w=(r*4+2)/5;
    fb_hline(x-w,y,w*2+1,c);
    fb_vline(x,y-r,r*2+1,c);
    if (r>=4) fb_rect(x-1,y-1,3,3,c);
    if (r>=6) {fb_rect(x-1,y-2,3,5,c);fb_rect(x-2,y-1,5,3,c);}
    if (r>2) fb_pset(x,y,31);
}
static void bio_gem(int x,int y,int r,int c)
{
    for (int j=-r;j<=r;j++) {
        int w=r-bio_abs(j);
        fb_hline(x-w,y+j,2*w+1,c);
    }
}
static void bio_circle(int x,int y,int r,int c,int fill)
{
    if (r<=0) return;
    for (int i=r,j=0,d=1-r;j<=i;++j) {
        for (int s=-1;s<=1;s+=2) {
            if (fill) {
                fb_hline(x-i,y+s*j,2*i+1,c);
                fb_hline(x-j,y+s*i,2*j+1,c);
            } else {
                fb_pset(x-i,y+s*j,c);fb_pset(x+i,y+s*j,c);
                fb_pset(x-j,y+s*i,c);fb_pset(x+j,y+s*i,c);
            }
        }
        if (d>=0) d-=2*--i;
        d+=2*j+3;
    }
}
/* Both animations rest in the centre of the full LCD. Slide in from
 * below the last row, keeping the frame, clip and artwork together. */
static int bio_open_card(int t,int peak,int settle,int leave,int end,int lift)
{
    enum { H=200, W=208, REST=(FB_H-H)/2, LEFT=(FB_W-W)/2, TRAVEL=FB_H-REST };
    int y=FB_H-bio_mul(TRAVEL+3,bio_out(t,0,peak))+bio_mul(3,bio_ease(t,peak,settle));
    if(t>=leave)
        y+=bio_mul(TRAVEL,bio_ease(t,leave,end))-bio_sin(bio_unit(t,leave,end)/2,lift);
    static const uint8_t cut[7]={7,5,4,3,2,1,1};
    for (int i=0;i<=2;++i) {
        int y0=y+i;
        for(int j=0;j<H-i*2;++j){
            int d=j<H/2-i?j:H-1-i*2-j;
            int x=LEFT+i+(d<7?cut[d]:0);
            int c=!i?(j<10?23:4):i==1?(j<5?5:3):j<75?2:j<131?29:1;
            fb_hline(x,y0+j,FB_W-2*x,c);
        }
    }
    fb_hline(68,y,104,5);
    for(int x=29;x<220;x+=181) {
        bio_gem(x,y+14,2,23);fb_pset(x,y+14,12);
        bio_gem(x,y+H-16,2,23);
    }
    fb_clip(LEFT+2,y+2,LEFT+W-2,y+H-2);
    return y-32;  /* Both illustrations were authored with their top edge at row 32. */
}

/* The peach bud breathes, pulls the satellites in, then squashes for two frames. */
static void bio_charge(int t,int cy)
{
    int p=bio_unit(t,300,1500), u=bio_out(t,100,470), heat=bio_ease(t,1300,1500);
    if (!u) return;
    int p2=bio_mul(p,p), p3=bio_mul(p,p2);
    int q=bio_sin(bio_mul(1956,p)+bio_mul(2282,p3),1024);
    int r=80-bio_mul(4,u)-bio_mul(47,(p2*2+p)/3);
    int y=cy+17-bio_mul(17,u)-bio_sin(p/2,2);
    int z=bio_mul(u,891+bio_mul(215,p)+bio_mul(31,q)+bio_mul(82,heat));
    bio_circle(120,cy,bio_mul(56+bio_mul(3,q),u),3,1);
    bio_circle(120,cy,bio_mul(43+bio_mul(3,q),u),26,1);
    bio_circle(120,y,bio_mul(32+bio_mul(3,q),z),4,1);
    bio_circle(120,y,bio_mul(26,z),heat>530?48:27,1);
    bio_circle(120,cy,r+5,4,0);
    bio_circle(120,cy,r,p>850?12:5,0);
    for (int j=0;j<4;++j) {
        int a=j*256+41+bio_mul(90,p)+bio_mul(326,p3);
        int x=120+bio_cos(a,r), yy=cy+bio_sin(a,r);
        bio_gem(x,yy,4,2);bio_gem(x,yy,3,13);bio_gem(x,yy,1,10);
        for (int h=-1;h<=1;h+=2) {
            int b=a+h*1467/r;
            bio_gem(120+bio_cos(b,r),cy+bio_sin(b,r),1,12);
        }
        bio_spark(120+bio_cos(j*256,r+10),cy+bio_sin(j*256,r+10),3,12);
    }
    for(int i=0;i<17;++i) {
        static const uint8_t dust[]={12,13,9,10};
        int k=(i*355+t*86/100+bio_mul(922,p3))&1023, k2=bio_mul(k,k);
        int a=i*391+bio_mul(85,p)+bio_mul(98,k2), d=86-bio_mul(72,k2);
        if(bio_abs(d-r)<4) continue;
        int x=120+bio_cos(a,d), yy=cy+bio_sin(a,d);
        int l=bio_mul(bio_sin(k/2,u),1024+3*p);
        l=(l+512)>>10;
        if(!(i&3)) bio_spark(x,yy,l+1,12);
        else if(l) {
            fb_line(x,yy,x+bio_cos(a,l),yy+bio_sin(a,l),i&1?5:6);
            fb_rect(x,yy,2,2,dust[i&3]);
        }
    }
    if(t<300) {bio_spark(120,cy,bio_mul(12,u),10);return;}
    int hot=q>245||heat>870, white=q>717||heat>910;
    uint8_t cols[8]={0,32,33,12,34,hot?9:35,hot?10:9,white?31:hot?36:10};
    int sq=t>=1466?2:t>=1433?1:0;
    int row=y-24+2*sq;
    for(int j=0;j<22;j++) {
        if ((sq && j==17) || (sq==2 && j==11)) continue;
        for(int i=0;i<21;++i) {
            int a=j*21+i,v=(bio_bud[a>>1]>>(a&1?0:4))&15;
            if (v) fb_rect(99+i*2+(i>10?sq:-sq),row,i==10?2+sq*2:2,2,cols[v]);
        }
        row+=2;
    }
    for(int j=0;j<5;j++) {
        fb_rect(104+2*j,y+13+2*j,6+2*j,2,j<2?19:14);
        fb_rect(130-4*j,y+13+2*j,6+2*j,2,j<2?18:15);
    }
    fb_rect(116,y+22,8,3,15);fb_rect(116,y+22,4,3,14);
    fb_rect(118,y+10,4,4,19);fb_rect(116,y+14,8,4,14);
    if(white) bio_spark(120,y-9,3+bio_mul(3,heat),31);
}

/* Dithered amber flash. Walk concentric spans, never a square root per pixel. */
static void bio_burst(int dt,int x,int y)
{
    if(dt>=510) return;
    static const uint8_t dither[]={0,2,3,1};
    static const uint8_t glow[]={2,37,38,39,40,41,42,43,44,45,46};
    static const uint8_t ray[]={2,37,47,48,49,42,43,9,44,45,46};
    int ex=bio_out(dt,-50,220), fade=1024-bio_ease(dt,126,479);
    int r=bio_mul(44+bio_mul(37,ex),fade);
    if (r>0) {
        uint8_t levels[82];
        for (int i=0;i<=r;i++) {
            int v=1024-i*1024/r;
            levels[i]=bio_mul(40,(v+2*bio_mul(v,v))/3);
        }
        for (int j=-r;j<=r;j++) {
            int d=bio_abs(j);
            for (int i=0;i<=r;i++) {
                if (i*i+j*j>d*d+d) ++d;
                if(d>=r) break;
                int c=(levels[d]+dither[(i&1)+2*(j&1)])>>2;
                if(c) {fb_pset(x+i,y+j,glow[c]);fb_pset(x-i,y+j,glow[c]);}
            }
        }
    }
    int turn=12+bio_mul(68,bio_out(dt,0,850));
    for(int k=0;k<14 && fade;k++) {
        int a=turn+(k*1024+7)/14, dx=bio_cos(a,1024),dy=bio_sin(a,1024);
        int wide=bio_abs(dx)>bio_abs(dy), major=wide?dx:dy,minor=wide?dy:dx;
        int len=bio_mul(bio_mul((k&1)?78:96,ex),bio_abs(major));
        int slope=minor*1024/major;
        for (int j=1;j<=len;j++) {
            int v=j*1024/len, l=major<0?-j:j,b=bio_mul(l,slope);
            int w=(1434+bio_mul(4506,v)+bio_abs(major)/2)/bio_abs(major);
            int light=bio_mul(40-bio_mul(19,v),1024-bio_unit(v,645,1024));
            for(int m=0;m<w;++m) {
                int n=b+m-w/2, h=dither[(l&1)+2*(n&1)], c=(light+h)>>2;
                if(c && h<bio_mul(4,fade)) fb_pset(x+(wide?l:n),y+(wide?n:l),ray[c]);
            }
        }
    }
    int p=bio_out(dt,0,580),f=1024-bio_ease(dt,145,510);
    for (int j=0;j<19;j++){
        static const uint8_t flakes[]={9,13,35,12};
        int a=j*391+bio_mul(73,p),dist=bio_mul(66+(j*31)%27,p);
        int xx=x+bio_cos(a,dist), yy=y+bio_sin(a,dist)+bio_mul(4,bio_mul(p,p));
        if (!(j%3)) bio_spark(xx,yy,bio_mul(5,f),10);
        else {
            a+=bio_mul(440,p);
            int l=bio_mul(2+j%3,f),dx=bio_cos(a,l),dy=bio_sin(a,l);
            fb_line(xx-dx,yy-dy,xx+dx,yy+dy,flakes[j%4]);
            fb_pset(xx,yy,11);
        }
    }
    if(dt<310) bio_circle(x,y,bio_mul(81,bio_out(dt,0,310)),dt<125?10:dt<183?35:4,0);
    int core=bio_mul(19,1024-bio_ease(dt,0,365));
    bio_circle(x,y,core,9,1);bio_circle(x,y,core*85/100,44,1);
    bio_circle(x,y,core*63/100,45,1);bio_circle(x,y,core*36/100,46,1);
    if(dt<55){
        int h=dt<18?61:dt<34?43:23;
        for(int j=-h;j<=h;j++){
            int w=17-bio_mul(17,bio_out(bio_abs(j),0,h));
            fb_hline(x-w,y+j,2*w+1,31);
            fb_vline(x+j,y-w,2*w+1,31);
        }
        bio_circle(x,y,h/4,31,1);
    }
}

/* The rear petals lift before the two near lips unroll. The cool underside
 * stays against the stalk. Draw the small flower from the same pixel art on
 * the guide, the ARP branch and the BIOTRON page. */
/* Both sprites use one byte per horizontal run, high nibble length,
 * low nibble ink (0 transparent). One line per row. The flower uses
 * p/r for petals and y/o for its centre, in that palette order. */
static const uint8_t bio_petals[]={
    /* ...........ppp........... */ 0xb0,0x31,0xb0,
    /* ..........ppppp.......... */ 0xa0,0x51,0xa0,
    /* ....ppp...pppprr...pp.... */ 0x40,0x31,0x30,0x41,0x22,0x30,0x21,0x40,
    /* ...ppppp..pppprr..ppppr.. */ 0x30,0x51,0x20,0x41,0x22,0x20,0x41,0x12,0x20,
    /* ...pppprr..pprr..ppprr... */ 0x30,0x41,0x22,0x20,0x21,0x22,0x20,0x31,0x22,0x30,
    /* ....pprpr..prrr.ppprr.... */ 0x40,0x21,0x12,0x11,0x12,0x20,0x11,0x32,0x10,0x31,0x22,0x40,
    /* .pp..rprrr.rrr.pprrr..pp. */ 0x10,0x21,0x20,0x12,0x11,0x32,0x10,0x32,0x10,0x21,0x32,0x20,0x21,0x10,
    /* ppppp.rrrppyyrprrrr.ppprr */ 0x51,0x10,0x32,0x21,0x23,0x12,0x11,0x42,0x10,0x31,0x22,
    /* .pppprrrppoyyyorrpppprrr. */ 0x10,0x41,0x32,0x21,0x14,0x33,0x14,0x22,0x41,0x32,0x10,
    /* ..rpppprrpoyyyorpppprrr.. */ 0x20,0x12,0x41,0x22,0x11,0x14,0x33,0x14,0x12,0x41,0x32,0x20,
    /* ...rrrrrprrooorprrrrrr... */ 0x30,0x52,0x11,0x22,0x34,0x12,0x11,0x62,0x30,
    /* .....rrpppprrpppprrr..... */ 0x50,0x22,0x41,0x22,0x41,0x32,0x50,
    /* .....pppprpppppprppp..... */ 0x50,0x41,0x12,0x61,0x12,0x31,0x50,
    /* ....ppprrrrppprrrrrprr... */ 0x40,0x31,0x42,0x31,0x52,0x11,0x22,0x30,
    /* ...pprrrr.rprrr..rrrrr... */ 0x30,0x21,0x42,0x10,0x12,0x11,0x32,0x20,0x52,0x30,
    /* ...rrrr...pprrr....rr.... */ 0x30,0x42,0x30,0x21,0x32,0x40,0x22,0x40,
    /* ..........prrrr.......... */ 0xa0,0x11,0x42,0xa0,
    /* ...........rrr........... */ 0xb0,0x32,0xb0,
};
static void bio_corolla(int cx,int cy,int size,int open,int tilt,const uint8_t *inks)
{
    /* 25 by 18 hand-cut cells. Map shared boundaries to whole pixels;
     * the lower lip and upper petals unfold at different rates. */
    const uint8_t *run=bio_petals;
    int flare=bio_mul(140,1024-open);
    for (int j=0;j<18;++j) {
        int fan=clampi(open*3/2-(j>=11?510:0),0,1024);
        int w=bio_mul(size,260+bio_mul(764,fan));
        int h=bio_mul(size,400+bio_mul(624,open));
        int y=cy+(((j-9)*h+128)>>8);
        int y1=cy+(((j-8)*h+128)>>8);
        int x0=cx+tilt*(9-j)/9;
        for(int col=0;col<25;) {
            int start=col, r=*run++, v=r&15;
            col+=r>>4;
            if(!v) continue;
            /* Keep the original per-cell lift while the petals open. */
            for(int i=start;i<col;i++) {
                int x=((i*w-12*w-w/2+128)>>8);
                int x1=(((i+1)*w-12*w-w/2+128)>>8);
                int lift=bio_mul(bio_abs(i-12),flare);
                if(x1>x&&y1>y)fb_rect(x0+x,y-lift,x1-x,y1-y,inks[v-1]);
            }
        }
    }
}
/* The asymmetrical white board, gold contacts, USB socket, chip and
 * touch pad. The same pixel grid is used at both instrument scales. */
static void bio_board(int x,int y,int s,int card,int light)
{
    static const uint8_t face[]={
        /* .....777....... */ 0x50,0x37,0x70,
        /* ....387833..... */ 0x40,0x13,0x18,0x17,0x18,0x23,0x50,
        /* ...344444433... */ 0x30,0x13,0x64,0x23,0x30,
        /* ..34445544453.. */ 0x20,0x13,0x34,0x25,0x34,0x15,0x13,0x20,
        /* .3444333444453. */ 0x10,0x13,0x34,0x33,0x44,0x15,0x13,0x10,
        /* .3433244434452. */ 0x10,0x13,0x14,0x23,0x12,0x34,0x13,0x24,0x15,0x12,0x10,
        /* .4324455544452. */ 0x10,0x14,0x13,0x12,0x24,0x35,0x34,0x15,0x12,0x10,
        /* .34456776544552 */ 0x10,0x13,0x24,0x15,0x16,0x27,0x16,0x15,0x24,0x25,0x12,
        /* .34564444654452 */ 0x10,0x13,0x14,0x15,0x16,0x44,0x16,0x15,0x24,0x15,0x12,
        /* .34644444464552 */ 0x10,0x13,0x14,0x16,0x64,0x16,0x14,0x25,0x12,
        /* .34544666454552 */ 0x10,0x13,0x14,0x15,0x24,0x36,0x14,0x15,0x14,0x25,0x12,
        /* .35446777644552 */ 0x10,0x13,0x15,0x24,0x16,0x37,0x16,0x24,0x25,0x12,
        /* .38467777764852 */ 0x10,0x13,0x18,0x14,0x16,0x57,0x16,0x14,0x18,0x15,0x12,
        /* .39467797764952 */ 0x10,0x13,0x19,0x14,0x16,0x27,0x19,0x27,0x16,0x14,0x19,0x15,0x12,
        /* .38467777764852 */ 0x10,0x13,0x18,0x14,0x16,0x57,0x16,0x14,0x18,0x15,0x12,
        /* .35446777644552 */ 0x10,0x13,0x15,0x24,0x16,0x37,0x16,0x24,0x25,0x12,
        /* .34544666454552 */ 0x10,0x13,0x14,0x15,0x24,0x36,0x14,0x15,0x14,0x25,0x12,
        /* .34644444464532 */ 0x10,0x13,0x14,0x16,0x64,0x16,0x14,0x15,0x13,0x12,
        /* .34564444654332 */ 0x10,0x13,0x14,0x15,0x16,0x44,0x16,0x15,0x14,0x23,0x12,
        /* 344456776544532 */ 0x13,0x34,0x15,0x16,0x27,0x16,0x15,0x24,0x15,0x13,0x12,
        /* 343445554444552 */ 0x13,0x14,0x13,0x24,0x35,0x44,0x25,0x12,
        /* 343344444554552 */ 0x13,0x14,0x23,0x54,0x25,0x14,0x25,0x12,
        /* 344343333443552 */ 0x13,0x24,0x13,0x14,0x43,0x24,0x13,0x25,0x12,
        /* 35444324442352. */ 0x13,0x15,0x34,0x13,0x12,0x34,0x12,0x13,0x15,0x12,0x10,
        /* .3543244432352. */ 0x10,0x13,0x15,0x14,0x13,0x12,0x34,0x13,0x12,0x13,0x15,0x12,0x10,
        /* .355444432352.. */ 0x10,0x13,0x25,0x44,0x13,0x12,0x13,0x15,0x12,0x20,
        /* ..3555542252... */ 0x20,0x13,0x45,0x14,0x22,0x15,0x12,0x30,
        /* ...23555552.... */ 0x30,0x12,0x13,0x55,0x12,0x40,
        /* .....22222..... */ 0x50,0x52,0x50,
    };
    static const uint8_t ui[]={0,0,FL_C(FL_R_COPPER,2),FL_C(FL_R_FIRE,0),FL_INK,
        FL_C(FL_R_SAGE,1),FL_C(FL_R_SAGE,2),FL_C(FL_R_SAGE,3),FL_INK2};
    static const uint8_t scene[]={0,0,6,9,11,50,51,52,21};
    const uint8_t *ink=card?scene:ui;
    int lamp=light<0?ink[6]:light>70?(card?9:FL_C(FL_R_FIRE,0)):
                                  light>16?(card?19:C_ACC(0)):(card?14:FL_C(FL_R_JADE,1));
    const uint8_t *run=face;
    for(int j=0;j<29;++j) for(int i=0;i<15;) {
        int r=*run++, n=r>>4, v=r&15;
        if(v) fb_rect(x+(i-7)*s,y+(j-13)*s,n*s,s,v==9?lamp:ink[v]);
        i+=n;
    }
    if(light>16) {
        int r=light>70?2*s:s;
        bio_gem(x,y,r,lamp);
        fb_pset(x,y,ink[4]);
    }
}

/* A short trail of light, with a slower afterglow. No wire over the stem. */
static void bio_signal(int x,int y,int to,int rise,int phase)
{
    for(int i=0;i<4;++i) {
        int p=phase-54*i;
        if (p<0 || p>1024) continue;
        int xx=x+bio_mul(to-x,p), yy=y-bio_sin(p/2,7)-bio_mul(rise,p);
        int color=i?C_ACC(1):C_ACC(0);
        if(i) fb_rect(xx,yy,2,2,color);
        else bio_glint(xx,yy,3,color);
    }
}

static void bio_wire(int x,int y,int end)
{
    int reach=clampi(17+(end-y)*4/25,13,25);
    for (int w=5;w>=3;w-=2) {
        int last=x, prev=y;
        for(int j=1;j<=22;++j) {
            int p=j*1024/22,q=1024-p;
            int a=bio_mul(bio_mul(q,q),p)*3,b=bio_mul(bio_mul(p,p),q)*3;
            int u=bio_ease(j,0,22);
            int xx=x+bio_mul(68-x,u)-bio_mul(reach,a+b);
            int yy=y+bio_mul(end-y,u)+bio_mul(2,a)-bio_mul((end-y)*23/100,b);
            int n=bio_abs(yy-prev)+bio_abs(xx-last);
            if(!n) n=1;
            for(int i=0;i<=n;i++)
                fb_rect(last+(xx-last)*i/n-w/2,prev+(yy-prev)*i/n-w/2,w,w,w==5?17:18);
            last=xx;prev=yy;
        }
    }
}
static void bio_jaws(int x,int y)
{
    fb_rect(x-26,y-6,27,12,22);fb_rect(x-26,y-6,22,3,11);fb_rect(x-26,y-3,20,2,21);
    fb_rect(x-11,y-8,14,3,21);fb_rect(x,y-8,3,6,21);
    fb_rect(x-11,y+5,14,3,21);fb_rect(x,y+2,3,6,21);
    fb_rect(x-12,y-2,9,6,16);fb_rect(x-8,y-2,5,3,15);fb_rect(x-22,y+2,12,2,21);
    fb_rect(x-44,y-8,22,16,15);fb_rect(x-44,y-8,22,13,18);fb_rect(x-44,y-8,22,3,19);
    fb_rect(x-35,y-5,3,10,15);
}

static void bio_plant(int t,int y0,int title,int logo)
{
    if(t<1700) return;
    /* Same rose and gold as the power-on splash, in the card palette.
     * The bud before the flash keeps its original warm glow. */
    static const uint8_t inks[]={12,13,9,8};
    int grow=bio_out(t,1700,1850), open=bio_out(t,1800,1980);
    int bounce=bio_sin(bio_unit(t,1810,2110)/2,80);
    int size=bio_mul(710-bio_mul(114,title)+bounce,open);
    int sway=bio_mul(bio_sin(t*3/4,3),1024-title);
    int hinge=bio_sin(t*2/5,2)+sway;
    int cx=120+hinge,cy=y0+131-bio_mul(16,title)-bounce/22;
    int base=y0+230,plug=y0+176-bio_mul(28,title);
    int h=base+bio_mul(cy-base,grow)+size*5/256;
    int dock=bio_out(t,1840,2010), gap=78-bio_mul(78,dock);
    if(dock) bio_wire(78-gap,plug,logo+1);
    int end=logo-7<base?logo-7:base;
    for(int j=h;j<end;j++) {
        int p=bio_unit(j,cy,plug), bend=bio_sin(p/2,4);
        int x=120+bio_mul(hinge,1024-p)-bend;
        int w=5-bio_mul(1,title);
        fb_hline(x-w,j,2*w,15);fb_hline(x-w,j,w,18);
    }
    if(dock) {
        /* A cross-section of the HOME leaf: a rolled tip, lit upper edge
         * and a vein that carries one pulse back to the clip. */
        int g=bio_out(t,1860,2030), leaf=bio_mul(30-bio_mul(4,title),g);
        int y=y0+194-bio_mul(36,title);
        for(int i=0;i<leaf;i+=2){
            int p=i*1024/leaf, y1=y-bio_mul(bio_mul(20,g),p);
            int a=bio_sin(p/2,9), ht=bio_mul(a,g);
            fb_rect(122+i,y1-ht-1,2,ht*2+3,16);
            fb_rect(122+i,y1-ht-1,2,ht+1,14);
            if(i>7) fb_rect(122+i,y1-ht-1,2,2,14);
            fb_rect(122+i,y1,2,2,17);
        }
        bio_jaws(120-gap,plug);
        if (t>=2010 && t<2720) {
            int n=(t-2000)*30/1000;
            if(n>=1 && n<=17 && ((n-1)&3)<2) {
                int p=(n-1)/4;
                fb_rect(79+4*p,plug-4,3,7,20);
                fb_rect(107,plug-2,8,3,19);
            }
        }
    }
    if(!size) return;
    int tilt=bio_sin((t-1930)/2,2);
    bio_corolla(cx,cy,size,open,tilt,inks);
    /* Five specks of pollen leave the cup towards the five notes. */
    for(int i=-2;i<=2;++i) {
        int at=(69+4*i)*1000/30;
        int u=bio_unit(t,at-174,at);
        if (u && u<1024) {
            int x=cx+bio_mul(120+26*i-cx,u);
            int y=cy+bio_mul(y0+81+6*i*i-cy,u)-bio_sin(u/2,7);
            bio_spark(x,y,2,10);
        }
    }
    if(t>=2700) {
        int p=(t-2700)%1600;
        if(p<300) bio_spark(cx,cy-2,bio_sin(p*512/300,4),36);
    }
}

static void bio_sky(int t,int top,int title)
{
    static const int8_t glints[][3]={{-73,-39,5},{73,-26,6},{-61,3,3},{55,18,4},{76,31,3},{-80,22,4}};
    int amount=bio_mul(bio_ease(t,1820,2100),1024-bio_mul(410,title));
    for (int i=0;i<6;i++) {
        int f=717+bio_cos(t*114/100+i*375,409);
        int r=bio_mul(bio_mul(amount,f),glints[i][2]);
        bio_spark(120+glints[i][0],top+131+glints[i][1]-bio_mul(9,title),r,i%3?10:12);
    }
    if(t>=2700) for(int i=0;i<7;++i) {
        int p=((t-2700)*1024/1670+i*391)&1023;
        int x=120+(i&1?1:-1)*(24+bio_mul((i*17)%18+5,bio_out(p,0,1024))+bio_sin(p*4/5+i*163,2));
        int y=140-bio_mul(32+i%3*5,bio_out(p,0,1024));
        int w=bio_mul(i%3?1:2,bio_sin(p/2,title));
        if(bio_abs(x-120)<40 || y>117) fb_rect(x,y+top,w,w,i%3==0?5:i%3==1?48:23);
    }
    for(int i=-2;i<=2;++i) {
        int dt=t-(69+4*i)*1000/30;
        if (dt<0) continue;
        int x=120+26*i,y=top+81+6*i*i;
        int w=dt<80?5+2*bio_mul(7,bio_out(dt,0,80)):dt<114?19:dt<142?17:15;
        for(int s=1;s>=0;s--) for(int j=0;j<w;j++) for(int k=0;k<w;k++) {
            int a=((2*j+1)*15/(2*w))*15+(2*k+1)*15/(2*w);
            int v=(bio_star[a>>2]>>(6-(a&3)*2))&3;
            if(v) fb_pset(x+k-w/2,y+j-w/2+s,s?6:dt<80?(v==1?31:12-v):11-v);
        }
        if (dt<200) bio_spark(x+7,y-6,bio_sin(dt*512/200,5),31);
    }
}
static void bio_logos(int t,int top,int logo)
{
    if(t<=2700) return;
    int y=top+34+bio_mul(6,bio_out(t,2700,2990));
    bio_mark(bio_coral,34,9,44,y,2,13);
    bio_mark(bio_flower,41,9,114,y,2,20);
    int l=bio_mul(24,bio_out(t,2780,3010));
    if(l) {
        fb_hline(110-l,y+27,l,23);fb_hline(130,y+27,l,23);
        bio_gem(110-l,y+27,1,5);bio_gem(129+l,y+27,1,5);
        for(int j=0;j<6;j++) {
            fb_rect(117+j,y+24+j,2,2,11);fb_rect(122-j,y+24+j,2,2,11);
        }
    }
    if(t>=2870) {
        static const uint8_t rows[]={6,7,8,9,10,11,12,13,15,17,18,19,20,22};
        fb_rect(66,logo,4,8,11);fb_rect(106,logo,4,8,11);
        fb_rect(70,logo,2,2,11);fb_rect(70,logo+2,6,2,11);
        fb_rect(74,logo+4,16,2,11);fb_rect(86,logo+2,10,2,11);fb_rect(92,logo,14,2,11);
        for(int j=0;j<14;j++) for(int i=0;i<66;i++) {
            int a=rows[j]*66+i;
            if(bio_playtronica[a>>3]&(128u>>(a&7))) fb_rect(54+i*2,logo+8+j*2,2,2,11);
        }
    }
    if(t>=3100) fb_text_c(&CF_FONT_UI,120,top+216-bio_mul(6,bio_out(t,3100,3260)),"Biotron connected",19,1);
}
enum { BIO_SLIDE_OUT = BIO_CUE_MS - 600 };
static void bio_title(void)
{
    int t=(int)(cu.now-bio.start);
    int top=bio_open_card(t,234,300,BIO_SLIDE_OUT,BIO_CUE_MS,12);
    if(t<1500) bio_charge(t,top+131);
    else {
        int title=bio_out(t,2700,3000);
        int logo=top+231-bio_mul(62,bio_out(t,2870,3100));
        static const int8_t shake[]={1,-1,0,1,-1,0};
        bio_burst(t-1500,120+(t<1700?shake[(t-1500)*3/100]:0),top+131);
        bio_plant(t,top,title,logo);
        bio_sky(t,top,title);
        bio_logos(t,top,logo);
    }
    fb_unclip();
}
