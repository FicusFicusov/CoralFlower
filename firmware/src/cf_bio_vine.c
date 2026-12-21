/* SPDX-License-Identifier: GPL-3.0-only
 * Two shoots start under the blossom, meet over MODE and keep all their
 * pixels inside this knob. The firefly takes the same path in one lap. */
static void bio_vine(void)
{
    if (cu.scr!=SCR_ARP || !bio_arp() || bio.edit || cu.page[SCR_ARP]) return;
    unsigned age=cu.now-bio.vine;
    int reach=age<340 ? (int)age*80/340 : 80;
    int fly=(int)(age%4100u)/13-37;
    fb_clip(62,Y_KNOBS,118,FB_H);
    for(int j=0;j<2;j++) {
        for(int i=0;i<reach;i++) {
            int x=i<27?89-i:i<53?63:63+i-53;
            int y=i<23?35:i<57?57-i:1;
            int px=j?179-x:x, py=Y_KNOBS+y;
            int dx=i>=23 && i<57 ? (j?-1:1):0;
            int dy=dx?0:y>18?-1:1;
            int trail=fly-(j?159-i:i);
            fb_pset(px-dx,py-dy,C_ACC(2));
            fb_pset(px,py,trail>=0 && trail<9 ? C_ACC(0):C_ACC(1));
            if (trail==0) {
                fb_pset(px+dx,py+dy,C_ACC(0));
                fb_pset(px,py,FL_INK);
                fb_pset(px-dx,py-dy,FL_INK);
            }
        }
        if(reach>8) {
            int bend=bio_sin((int)(cu.now/3u)+j*295,1);
            int dir=j?1:-1, stem=89+j;
            /* A pair of leaves cups the blossom. Two smaller shoots curl
             * back from the shoulders, leaving the value its full width. */
            for(int k=0;k<11 && k+8<reach;k++) {
                int x=stem+dir*(k+4);
                int y=Y_KNOBS+35-(k*(5+bend)+5)/10;
                int w=k<3?1:k<8?2:k<10?1:0;
                fb_vline(x,y-w,w*2+1,C_ACC(2));
                fb_vline(x,y-w,w,C_ACC(1));
                fb_pset(x,y-w,k>3?C_ACC(0):C_ACC(1));
            }
            if(reach>54) {
                for(int k=0;k<8 && k+54<reach;k++) {
                    int x=j?115-k:64+k, y=Y_KNOBS+4+k*(6-bend)/7;
                    int w=k<2?1:k<5?2:k<7?1:0;
                    fb_vline(x,y-w,2*w+1,C_ACC(2));
                    fb_vline(x,y-w,w,C_ACC(1));
                    fb_pset(x,y-w,C_ACC(0));
                }
            }
        }
    }
    uint8_t ramp=(cf_sn.arp_n||cf_sn.out.n) ? fl_plant_ramp(cf_sn.out.root_pc):FL_R_ROSE;
    sq_ink_t ink={ramp,fl_eye_ramp(ramp)};
    int open=age>180;
    sq_sprite(open?86:87,Y_KNOBS+(open?28:30),open?SQ_BLOOM7:SQ_BLOOM5,
              open?7:5,open?7:5,ink);
    fb_unclip();
}
