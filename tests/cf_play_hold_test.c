/* SPDX-License-Identifier: GPL-3.0-only */
/* HOLD re-strikes: real firmware, renderer, MIDI and recording handoff.
 * Build as the other EMU_WEB host fixtures. Each invocation has a fresh boot.
 * Arguments: check|baseline|trace RETRIG GLIDE PRESET [ARP: 0 off, 1 clocked, 2 strum].
 * trace is also runnable against the pre-change player for byte-exact comparison. */
#include "../tools/emu/web/emu_web.c"
static unsigned checks, failed, ons[16], offs[16], midi_held[16][128];
static uint32_t pcm_hash=2166136261u, midi_hash=2166136261u;
static int tracing;
#define CHECK(c,m) do { checks++; if (!(c)) { failed++; if(failed<30) fprintf(stderr,"FAIL %d: %s\n",__LINE__,m); } } while(0)
static void midi(void)
{
    for(uint32_t p;(p=web_midi_out_take());) {
        midi_hash=(midi_hash^p)*16777619u;
        unsigned st=p>>8&255,n=p>>16&127,ch=st&15,vel=p>>24&127;
        if((st&240)==144 && vel) { ons[ch]++; midi_held[ch][n]++; }
        if((st&240)==128 || ((st&240)==144&&!vel)) {
            offs[ch]++; if(midi_held[ch][n]) midi_held[ch][n]--;
        }
    }
}
static void pump(unsigned ms)
{
    while(ms--) {
        web_step(1);
        while(web_avail()>=128) {
            web_render(128);
            for(unsigned i=0;i<128;i++) for(unsigned ch=0;ch<2;ch++) {
                float f=ch?web_out_r()[i]:web_out_l()[i]; uint32_t bits;
                memcpy(&bits,&f,sizeof bits); pcm_hash=(pcm_hash^bits)*16777619u;
            }
        }
        midi();
    }
}
static void snapshot(void)
{
    if(!tracing)return;
    printf("state %u serial %u onset %u arp %u/%u pcm %08x midi %08x\n",
        cf_now_ms,cfc.out.serial,cfp.onset,cfa_k.idx,cfa_k.si,pcm_hash,midi_hash);
    for(unsigned p=0;p<2;p++) {
        printf("part %u on %u off %u queue %u\n",p,ons[p],offs[p],vsq[p].n);
        for(unsigned i=0;i<NVOICE;i++) {
            voice_t *v=&trk[p].v[i];
            if(v->active)printf("v %u %u %u %u %u %d %d\n",i,v->note,v->gate,v->stage,v->age,v->pitch_cur,v->gstep);
        }
    }
}
/* The audio-side key handler: inspect before the next rendered block too. */
static void key(unsigned k,int down,unsigned ms)
{
    cf_ev_in_t e={0};e.op=CFE_KEY;e.a=k;e.v=down;cf_apply(&e);
    pump(ms);snapshot();
}
static void caps(void)
{
    for(unsigned p=0;p<2;p++) {
        unsigned gated=0;
        for(unsigned i=0;i<NVOICE;i++) if(trk[p].v[i].active&&trk[p].v[i].gate) {
            voice_t *v=&trk[p].v[i];gated++;
            CHECK(has(p?cfp.bass:cfp.note,p?cfp.nb:cfp.n,v->note),"no gated voice outside current chord/bass");
        }
        CHECK(gated<=trk_nvoice(&trk[p]),"allocator's current part/core-1 cap respected");
        CHECK(p||gated<=CF_CHORD_POLY,"CF_CHORD_POLY respected");
    }
}
static void attack(unsigned k,unsigned expected_chord,unsigned expected_bass)
{
    unsigned on0=ons[0],on1=ons[1],off0=offs[0],off1=offs[1],age=vage;
    unsigned oldn=cfp.n,oldb=cfp.nb,ser=cfc.out.serial;
    key(k,1,12);
    CHECK(ons[0]-on0==expected_chord,"every chord tone receives note-on, including common tones");
    CHECK(ons[1]-on1==expected_bass,"bass and octaver receive note-on");
    CHECK(offs[0]-off0==oldn&&offs[1]-off1==oldb,"re-strike sends old note-offs before new note-ons");
    CHECK(cfc.out.serial==ser+1,"one press is one model serial for REC");
    for(unsigned p=0;p<2;p++) {
        const uint8_t *notes=p?cfp.bass:cfp.note; unsigned n=p?cfp.nb:cfp.n;
        for(unsigned i=0;i<n;i++) {
            voice_t *v=trk_voice_of(&trk[p],notes[i]);
            CHECK(v&&v->age>age,"each sounding note has a new attack, not merely MIDI output");
        }
    }
    caps();
}
static void glide_check(unsigned k)
{
    uint8_t old[2][CF_MAX_NOTES];unsigned count[]={cfp.n,cfp.nb};
    memcpy(old[0],cfp.note,cfp.n);memcpy(old[1],cfp.bass,cfp.nb);
    unsigned age=vage,on0=ons[0],on1=ons[1];
    key(k,1,0);midi();
    CHECK(ons[0]-on0==cfp.n&&ons[1]-on1==cfp.nb,"gliding chord/bass start new attacks");
    unsigned moving=0;
    for(unsigned p=0;p<2;p++) {
        const uint8_t *notes=p?cfp.bass:cfp.note;unsigned n=p?cfp.nb:cfp.n;
        uint8_t a[24],b[24];int pairs=cf_match(old[p],count[p],notes,n,a,b);
        for(int i=0;i<pairs;i++) {
            voice_t *v=trk_voice_of(&trk[p],notes[b[i]]);
            CHECK(v&&v->age>age,"glide re-starts envelope immediately");
            if(!v||old[p][a[i]]==notes[b[i]])continue;
            moving++;
            if(trk[p].engine==ENGI_FM6) {
                fm6_voice_t *s=fm6_state(&trk[p],v);const uint8_t *ed=fm6_ed(&trk[p]);
                unsigned from=clamp((int)old[p][a[i]]+ed[FP_TRNSP]-24,0,127);
                CHECK(s->porta[0]==fm6_logfreq(&ed[0],from),"FM operator begins at old pitch");
                CHECK(s->porta[0]!=s->base[0],"FM operator has a distinct glide target");
            } else {
                CHECK(v->pitch_cur==old[p][a[i]]*16,"VA begins at previous chord/bass pitch");
                CHECK(v->gstep>0&&v->pitch_cur!=v->pitch16,"VA glide advances toward new pitch");
            }
        }
    }
    CHECK(moving>=4,"new root exercises multiple chord tones and both bass voices");
    pump(2500);
    for(unsigned p=0;p<2;p++)for(unsigned i=0;i<NVOICE;i++) {
        voice_t *v=&trk[p].v[i];if(!v->active||!v->gate)continue;
        if(trk[p].engine==ENGI_FM6) {
            fm6_voice_t *s=fm6_state(&trk[p],v);
            CHECK(s->porta[0]==s->base[0],"FM reaches new pitch");
        } else CHECK(v->pitch_cur==v->pitch16,"VA reaches new pitch");
    }
    caps();
}
/* Ordered MIDI packet fingerprints captured BEFORE the fix at a4221f4.
 * All three presets produced identical MIDI; this avoids host float dependencies.
 * [RETRIG][Glide off/on][HOLD off / HOLD+clocked ARP / HOLD+strum]. */
static const uint32_t midi_before[4][2][3] = {
    {{0x0f845a1du, 0x1c7803ffu, 0xd5426139u}, {0x0f845a1du, 0x1c7803ffu, 0xd5426139u}},
    {{0x20f400f4u, 0x9800a3abu, 0x76eaf532u}, {0x9481dbfcu, 0x1c7803ffu, 0xfbfafcf6u}},
    {{0x9481dbfcu, 0x1c7803ffu, 0xfbfafcf6u}, {0x9481dbfcu, 0x1c7803ffu, 0xfbfafcf6u}},
    {{0xffd5c138u, 0xb12a8e7du, 0x09cef6acu}, {0xffd5c138u, 0xb12a8e7du, 0x09cef6acu}},
};
int main(int argc,char **argv)
{
    if(argc<5)return 2;
    int baseline=!strcmp(argv[1],"baseline");
    tracing=!strcmp(argv[1],"trace");unsigned rt=atoi(argv[2]),g=atoi(argv[3]),preset=atoi(argv[4]);
    unsigned arp=argc>5?atoi(argv[5]):0;
    web_boot();pump(1800);web_enc(EMU_E_PRESETS,preset);pump(300);
    cs.chord.algo=CF_ALG_TOP_LOCK;cs.chord.quantize=CF_Q_OFF;
    cs.retrig=rt;cs.bass_on=1;cs.octaver=1;cs.midi_out=1;cs.ch_chord=0;cs.ch_bass=1;
    cu.arp_on=arp!=0;cs.arp.mode=arp==2?CF_ARP_STRUM_UP:CF_ARP_UP;
    cf_send_config();pump(50);trk[0].p[P_GLIDE]=g;
    key(20,1,20);key(20,0,20); /* latch major */
    if(tracing||baseline) {
        if(arp){key(25,1,20);key(25,0,20);}
        key(7,1,200);key(7,0,60);key(7,1,160);key(9,1,180);
        key(22,1,70);key(22,0,70);key(9,0,80);key(7,0,80);
        key(7,1,100);key(7,0,70);key(7,1,80);
        if(arp){key(25,1,20);key(25,0,20);}key(7,0,1800);
        CHECK(rt<4&&arp<3&&(g==0||g==50),"baseline case is in captured matrix");
        if(rt<4&&arp<3)CHECK(midi_hash==midi_before[rt][g!=0][arp],"ordered MIDI trace equals pre-change behavior");
        if(baseline)printf("BASELINE rt=%u glide=%u preset=%u arp=%u failures=%u\n",rt,g,preset,arp,failed);
        return failed?1:0;
    }
    key(25,1,20);key(25,0,20);CHECK(cfc.hold,"HOLD enabled by mapped key");
    attack(7,3,2);key(7,0,140);
    unsigned before_on=ons[0];attack(7,3,2);CHECK(ons[0]==before_on+3,"same root attacks twice");
    /* Wait's gather window has expired; a held root must still take a new type. */
    pump(120);attack(22,3,2);CHECK(cfc.out.type==CF_T_MIN,"HOLD overrides Wait's kept chord type");
    key(22,0,20);key(7,0,120);
    /* Same latched type: key-down re-strikes before its normal toggle-on-release. */
    attack(22,3,2);key(22,0,20);
    key(20,1,20);key(20,0,120);
    if(g)glide_check(9);else attack(9,3,2);
    key(9,0,120);
    /* An unchanged external MIDI root uses the same event path. */
    attack(CF_KEY_EXT+62,3,2);key(CF_KEY_EXT+62,0,30);attack(CF_KEY_EXT+62,3,2);key(CF_KEY_EXT+62,0,30);
    CHECK(cfp_cfg.retrig==rt&&cs.retrig==rt,"stored and runtime RETRIG remain untouched");
    /* Record the audio->UI take events, including a same-root press. */
    sqp.on=1;sqp.rec=SQ_CHORDS;sqp.rserial=cfc.out.serial;sqp.ropen=0;sqp.cin=0;
    unsigned rw=sqp_rw;
    key(7,1,20);key(7,0,80);key(7,1,20);
    CHECK(sqp_rw-rw==3,"REC sees onset, end, second onset for repeated root");
    CHECK(sqp_rq[rw%SQR_N].kind==1&&sqp_rq[(rw+1)%SQR_N].kind==2&&sqp_rq[(rw+2)%SQR_N].kind==1,"REC event order preserved");
    sqp.on=0;sqp.rec=0xff;sqp.ropen=0;key(7,0,20);
    /* Fast changes exercise queued starts and faded tails. */
    for(unsigned i=0;i<100;i++) {key(i&1?7:9,1,i%5);key(i&1?7:9,0,0);}
    pump(50);caps();key(25,1,20);key(25,0,4000);
    CHECK(!cfp.n&&!cfp.nb,"HOLD off releases the held chord and bass");
    for(unsigned p=0;p<2;p++) {
        CHECK(!vsq[p].n,"no pending voice survives release");
        for(unsigned i=0;i<NVOICE;i++)CHECK(!trk[p].v[i].gate,"no stuck gated voice after release");
        for(unsigned i=0;i<128;i++)CHECK(!midi_held[p][i],"MIDI note-ons have matching note-offs");
    }
    printf("HOLD rt=%u glide=%u preset=%u checks=%u failures=%u\n",rt,g,preset,checks,failed);
    return failed?1:0;
}
