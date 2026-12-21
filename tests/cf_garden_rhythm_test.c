/* SPDX-License-Identifier: GPL-3.0-only
 * Capture the actual MIDI queue with an independent beat counter. Exercise
 * the live and grid players in CTL-sized increments without a UI frame loop.
 * See cf_garden_audio_test.c for the corresponding full audio render. */
#define CF_ARP_PAUSE_FIXTURE
#include "cf_arp_pause_test.c"
static unsigned worst, worst_gate, worst_release, attacks, meter_errors, gates, timing, releases;
static unsigned swung(unsigned i,unsigned unit,unsigned sw,int grid)
{
    /* ticks x 100, rounded to whole clock pulses only on the shared grid */
    unsigned second=2*unit*sw;
    if(grid)second=(second+50)/100*100;
    return (i&~1u)*unit*100+(i&1?second:0);
}
static void run(unsigned style,unsigned bpm,unsigned rate,unsigned swing,int grid)
{
    const cf_garden_line_t *a=&garden_lines[style];
    const unsigned unit=rate==4?12:rate==6?6:3, total=a->length*a->cells*2;
    const uint64_t base=(uint64_t)60*FS;
    cfp_cfg.arp.mode=CF_ARP_BIOTRON;
    cfp_cfg.arp.rate=rate; cfp_cfg.arp.swing=swing; cfp_cfg.arp.gate=78;
    cfp_cfg.arp.oct=1; cfp_cfg.vel=112; cfp_cfg.midi_out=1;
    cfp_cfg.bio_style=style;cfp_cfg.bio_change=100;cfp_cfg.bio_seed=11;
    cfp_cfg.bpm=bpm; cfp_cfg.clock_in=0;
    cf_grid.on=grid; cf_grid.g24=0;
    cfa_at=grid?&cfa_sq[0]:&cfa_k;
    cfa=(cfa_t){.part=grid?0:0xff,.on=1};
    const cf_chord_out_t chord = {.n=4,.note={50,53,57,60},.root_pc=2};
    unsigned next=0, accent[6]={0}, count=0;
    int held_notes[128]={0};
    unsigned until[128]={0};
    for(unsigned t=0; next<total && t<base*total/bpm;t+=CTL){
        if(grid) cf_grid.g24=(uint64_t)t*bpm*24/base;
        if (!t) cfa_chord(&chord,chord.n);
        else cfa_tick(CTL);
        unsigned velocity=0, n=0, pitches[CF_MAX_NOTES];
        for(uint32_t p;(p=web_midi_out_take())!=0;){
            unsigned s=p>>8&240, pitch=p>>16&127, v=p>>24&127;
            if(s==144&&v){
                CHECK(!held_notes[pitch],"no overlapping owners in a solo line");
                held_notes[pitch]=1;
                if(n<CF_MAX_NOTES)pitches[n]=pitch;
                velocity=v;n++;count++;
            } else if(s==128||s==144){
                CHECK(held_notes[pitch],"a release needs a matching attack");
                if(until[pitch]){
                    unsigned error=abs((int)t-(int)until[pitch]);
                    if(error>worst_release)worst_release=error;
                    CHECK(error<=CTL+4,"actual MIDI off at the end of the gate");
                    ++releases;
                }
                held_notes[pitch]=0;
            }
        }
        if(cfa.idx==next){CHECK(!n,"no early attacks");continue;}
        CHECK(cfa.idx==next+1,"one step at a time");
        unsigned k=next%a->length;
        const char *line=garden_phrase(style,11,100,next/a->length);
        char kind=garden_kind(line[k]);
        CHECK(n==(kind=='.'||kind=='-'?0:kind=='C'||kind=='P'?4:1),"matching attacks, ties and rests");
        unsigned at=swung(next,unit,swing,grid);
        int dt=(int)t-(int)((base*at+2400*bpm-1)/(2400*bpm));
        if(dt<0||dt>=CTL)timing++;
        if(abs(dt)>worst)worst=abs(dt);
        if(n){
            /* The first note of a tie is held in full, including swing. */
            unsigned end=next;
            while(k+end-next+1 < a->length && line[k+end-next+1]=='-')end++;
            unsigned last=swung(end,unit,swing,grid);
            unsigned finish=swung(end+1,unit,swing,grid);
            unsigned duration=base*((last-at)*100+(finish-last)*78)/(240000*bpm);
            /* Only the two bottom voices of the four-note pad last
             * beyond the gate. A later chord or a release stops them. */
            for(unsigned j=0;j<n&&j<CF_MAX_NOTES;++j)
                until[pitches[j]]=kind=='P' && j<2 ? 0 : t+duration;
            unsigned err=abs((int)duration-(int)cfa.gate_left);
            if(err>worst_gate)worst_gate=err;
            if(err>4){
                if(!gates)printf("gate: style %u step %u grid %d swing %u, expected %u, got %u\n",
                                  style,next,grid,swing,duration,cfa.gate_left);
                gates++;
            }
        }
        if(style==9||style==1){
            accent[k]=velocity;
            if(k==5){
                if(!grid&&bpm==112&&next<24)
                    printf("%s %u %u %u %u %u %u\n",a->name,accent[0],accent[1],accent[2],accent[3],accent[4],accent[5]);
                if(style==1){
                    if(!accent[0]||accent[0]!=accent[3]||accent[2]>=accent[3])meter_errors++;
                }else if(!accent[0]||!accent[2]||!accent[4]||accent[0]<=accent[2]||
                         accent[0]<=accent[4]||accent[1]>=accent[2]||accent[3]>=accent[4])meter_errors++;
            }
        }
        next++;
    }
    CHECK(next==total&&count>0,"complete phrases");
    attacks+=count;
    cfa_stop();
    for(uint32_t p;(p=web_midi_out_take())!=0;) if((p>>8&240)==128)held_notes[p>>16&127]=0;
    for(int i=0;i<128;i++)CHECK(!held_notes[i],"no hanging note at stop");
    cfa_at=&cfa_k;
}
int main(void)
{
    web_boot();pump(1850);
    for(unsigned style=0;style<16;style++)for(int grid=0;grid<2;grid++){
        run(style,112,4,50,grid);
        run(style,137,6,63,grid);
        run(style,173,8,75,grid);
    }
    CHECK(!timing,"sub-block clock error");
    CHECK(!meter_errors,"two rocking accents vs three waltz beats");
    CHECK(!gates,"swing carried through the full tie");
    printf("MIDI offs checked=%u worst release=%u samples\n",releases,worst_release);
    printf("MIDI attacks=%u worst tick=%u samples / %u timing errors=%u meter errors=%u gate errors=%u worst gate=%u failed=%u\n",
           attacks,worst,CTL,timing,meter_errors,gates,worst_gate,failed);
    return failed?1:0;
}
