/* SPDX-License-Identifier: GPL-3.0-only
 * Solo audition and regression. Same sample renderer, gates, key scanner and
 * voice ownership as the instrument. A file per style, no accompaniment.
 * cc -std=gnu11 -O2 -w -DEMU_WEB -Itools/emu/web/compat -Ibuild/gen -Ifirmware/src
 *    tests/cf_garden_audio_test.c -o build/garden -lm
 * Run a fresh process for each style 0..15: build/garden STYLE OUT.wav [PRESET] */
#define CF_ARP_PAUSE_FIXTURE
#include "cf_arp_pause_test.c"
static void patterns(void) {
    unsigned short_count=0,medium=0,long_count=0;
    for(unsigned i=0;i<16;i++){
        const cf_garden_line_t *a=&garden_lines[i];
        unsigned steps=a->length*a->cells;
        CHECK(a->cells>=2 && !(a->cells & (a->cells-1)),"paired phrases");
        CHECK(strlen(a->score)==steps,"every cell is complete");
        CHECK((i&4)?a->answers && strlen(a->answers)==steps:!a->answers,"alternative replies");
        if(steps<=16)++short_count;
        else if(steps<=32)++medium;
        else ++long_count;
        for(unsigned len=1;len<=steps/2;len++)
            if(steps%len==0) CHECK(memcmp(a->score,a->score+len,steps-len),"not a short loop pasted twice");
        for(unsigned c=0;c<a->cells;c++){
            for(int alt=0;alt<=(a->answers!=NULL);alt++){
                const char *line=(alt?a->answers:a->score)+c*a->length;
                CHECK(*line!='.' && *line!='-',"every cell has a downbeat");
                if(alt) CHECK(memcmp(line,a->score+(c|1)*a->length,a->length),"answer differs from base");
                unsigned hits=0;
                for(unsigned pos=0;pos<a->length;pos++) {
                    char kind=garden_kind(line[pos]);
                    CHECK(strchr(i<8?"LFMH.-":"LFMHCP.-",kind),"group uses only its own vocabulary");
                    if(kind=='-')CHECK(pos && line[pos-1]!='.',"ties follow attacks");
                    if(kind=='-'||kind=='.')continue;
                    hits++;
                    for(unsigned n=1;n<=CF_MAX_NOTES;n++)
                        CHECK(garden_voice(line,pos,n,0)<n,"voice inside held chord");
                }
                CHECK(hits>=2,"each line moves");
            }
        }
        unsigned seen=0;
        for(unsigned c=0;c<128;c++){
            unsigned v=garden_variant(i,27,100,c);
            CHECK(v<3 && (v==0 || (i&4 && c&1)),"vary whole replies");
            CHECK(garden_variant(i,27,0,c)==0,"zero change = stable phrase");
            CHECK(!memcmp(garden_phrase(i,27,0,c),a->score+c%a->cells*a->length,a->length),"fixed score");
            if((i&4)&&(c&1)&&!(c&a->cells)) {
                CHECK(v && v!=garden_variant(i,27,100,c+a->cells),"successive answers differ");
                CHECK(!memcmp(garden_phrase(i,27,100,c),a->answers+((c%a->cells)-1+v-1)*a->length,a->length),"seek to variant");
            }
            seen |= 1u<<v;
        }
        CHECK(seen==(i&4?7:1),"all answers reachable");
    }
    CHECK(short_count==4&&medium==8&&long_count==4,"short, medium and long phrases");
}
int main(int argc,char**argv) {
    if(argc<3)return 2;
    unsigned i=atoi(argv[1]); if(i>15)return 2;
    patterns();
    web_boot();pump(1900);
    if(argc==4) {web_enc(EMU_E_PRESETS,atoi(argv[3]));pump(300);}
    bio_pref.unlocked=1;bio_pref.style=i;bio_pref.seed=11;bio_pref.change=100;
    cs.bpm=112;cs.arp.mode=CF_ARP_BIOTRON;cs.arp.rate=4;cs.arp.swing=50;cs.arp.gate=78;
    cs.bass_on=0;cs.midi_out=1;cs.chord.octave=1;
    cu.arp_on=1;cf_send_config();cf_send_metro();pump(250);
    CHECK(cfp_cfg.bio_style==(i|4),"only R banks available through the live controls");
    /* Keep the hidden scores independently renderable in this host fixture. */
    if (!(i&4)) cfp_cfg.bio_style=i;
    CHECK(!dmp.on&&!sqp.on&&cfa_k.on&&!cfm.running,"solo without PLAY");
    wav=fopen(argv[2],"wb");if(!wav)return 3;header(0);
    const cf_garden_line_t *a=&garden_lines[i];
    unsigned length=a->length*a->cells;
    unsigned steps=length*((i&4)||length<=16?2:1);
    printf("score %u %u %u ",i,length,a->length);
    unsigned attacks=0;
    for(unsigned c=0;c<steps/a->length;c++){
        const char *line=garden_phrase(i,11,100,c);
        printf("%.*s",a->length,line);
        for(unsigned t=0;t<a->length;t++){
            char kind=garden_kind(line[t]);
            attacks+=kind=='C'||kind=='P'?4:kind=='.'||kind=='-'?0:1;
        }
    }
    printf("\n");
    web_keys((1u<<9)|(1u<<15));pump(70);
    CHECK(cfa_k.n==4,"Dm7 from the panel");
    unsigned pitches=0;
    for(unsigned j=0;j<cfa_k.n;j++)pitches |= 1u<<(cfa_k.note[j]%12);
    CHECK(pitches==((1<<2)|(1<<5)|(1<<9)|1),"only D F A C");
    int wrong=0;
    unsigned ties=0,last_idx=0;
    for(unsigned j=70;j<steps*30000/112-14;j+=8) {
        pump(8);
        if(cfa_k.idx && last_idx!=cfa_k.idx){
            last_idx=cfa_k.idx;
            unsigned at=last_idx-1;
            const char *line=garden_phrase(i,11,100,at/a->length);
            if(line[at%a->length]=='-') {
                ++ties;
                CHECK(cfa_k.gate_left>0 && (cfa_k.cur || cfa_k.sn),"a tie is still sounding");
            }
        }
        for(unsigned k=0;k<128;k++)if(held[0][k]&&!(pitches&(1u<<(k%12))))wrong++;
    }
    CHECK(!wrong,"only chord tones");
    CHECK(cfa_k.idx==steps,"complete phrase on time");
    CHECK(ons==attacks,"exact attacks, no repeated note on a tie");
    web_keys(0);pump(50);
    CHECK(!cfa_k.n&&!cfa_k.cur&&!cfa_k.sn,"key-up releases all voices");
    for(unsigned j=0;j<128;++j)CHECK(!held[0][j],"no stuck MIDI notes");
    CHECK(offs==ons&&ons>3,"balanced MIDI");
    pump(1100);
    CHECK(peak>300&&peak<32767,"audible without clipping");
    rewind(wav);header(wav_frames);fclose(wav);
    printf("%s n=%u pitch=%03x steps=%u ties=%u on/off=%u/%u peak=%u rms=%.1f errors=%u\n",garden_lines[i].name,
           i,pitches,steps,ties,ons,offs,peak,sqrt(energy/(2*wav_frames)),failed);
    return failed?1:0;
}
