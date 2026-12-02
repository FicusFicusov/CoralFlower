/* SPDX-License-Identifier: GPL-3.0-only */
/* Production ALNK ISR and shedding, with explicit independent DMA time and
 * per-block costs (not a benchmark or a claim about the physical FM-1).
 * A slow first block must be visible even when all/4 would miss it. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef __APPLE__
#define __attribute__(x)             /* ELF section labels are target-only, as in hostsim.c */
#endif
#define CF_EVENT_DIAG 1
#define CF_UNIT 1
#define CF_PROFILE_DMA_BLOCKS 1
#define FM1_TICKS_PER_US 24u
#define HALF_FRAMES 128u
#define FS 44100u
#define CTL 32u
#define FELUCCA_UAC 0
#define CF_VLOAD 0
#define VL_TARGET 2379u
#define NPART 1u
#define NVOICE 4u
#define V_POLY 0u
#define FM1_AUDIO_HALF 0x80u
typedef struct { uint32_t active, gate, stage, age, note; int32_t env; } voice_t;
typedef struct { voice_t v[NVOICE]; } track_t;
static track_t trk[NPART];
static struct { uint32_t cpu_q8; } song;
static struct { uint32_t stale; } cr_dbg;
static uint32_t now, costs[4], block, lag, nested_us, voice_kills, voice_steals;
static uint32_t log_irq_ticks, clock_irq_ticks, missed_entries, killed_after_block;
static uint32_t test_trace_ticks(void);
static void clock_interrupt(void);
#define CFD_TICKS() test_trace_ticks()
static uint8_t voice_tight;
static int fx_usb_fixed, fx_out_blk;
static int32_t out_frac[2*CTL];
static uint32_t fm1_ticks(void) { clock_interrupt(); return now; }
static void fm1_irq_off(void) {}
static void fm1_irq_on(void) {}
#include "../firmware/src/cf_diag.c"
static uint8_t fm1_audio_pending(void) { return FM1_AUDIO_HALF; }
static void fm1_audio_ack_aux(uint8_t p) { (void)p; }
static void fm1_audio_ack_half(void) {}
static uint32_t fm1_audio_free_half(void) { return now/(HALF_FRAMES*544u)&1u; }
static void fm1_audio_init(int32_t *a,uint32_t n,void (*f)(void),uint32_t p) { (void)a;(void)n;(void)f;(void)p; }
void isr_alnk0(void) {}
static void cr_prof_window(void) {}
static void cr_prof_half(void) {}
static uint32_t cr_prof_entry(uint32_t t,uint32_t per) { (void)t;(void)per;cr_dbg.stale+=missed_entries;missed_entries=0;return lag; }
static void cr_prof_whole(uint32_t us,int late,uint32_t all,uint32_t t5,uint32_t per) {
    (void)us;(void)late;(void)t5;(void)all;(void)per;
}
static unsigned trk_vmode(const track_t *t) { (void)t;return V_POLY; }
static unsigned lowest_held(const track_t *t) { (void)t;return 0; }
static void voice_kill(voice_t *v) { v->gate=0;v->stage=4;voice_kills++;killed_after_block=block;CFD_EVENT(CFD_AUDIO,CFD_VOICES,0,1,0); }
static void usb_fixed_dac(int32_t *out,uint32_t n) { (void)out;(void)n; }
static void mix_block(int32_t *out,uint32_t n);
#include "../firmware/src/audio.c"
static void clock_interrupt(void) {
    if (clock_irq_ticks) { now+=clock_irq_ticks;t5_nested_ticks+=clock_irq_ticks;clock_irq_ticks=0; }
}
static uint32_t test_trace_ticks(void) {
    if (log_irq_ticks) { now+=log_irq_ticks;t5_nested_ticks+=log_irq_ticks;log_irq_ticks=0; }
    return now;
}
static int observe_dma, exposed;
static unsigned dma_half;
static void mix_block(int32_t *out,uint32_t n) {
    for(unsigned i=0;i<n*2;i++)out[i]=100;
    if (observe_dma) {
        volatile const int32_t *at = abuf + dma_half * HALF_WORDS + block * CTL * 2u;
        for (unsigned i=0;i<n*2;i++) exposed += at[i] != -32768;
    }
    now += costs[block++]*24u;
    t5_nested_ticks += nested_us*24u;
}
static unsigned checks, failed;
#define CHECK(c,m) do {checks++;if(!(c)){failed++;fprintf(stderr,"FAIL %s:%d %s\n",__FILE__,__LINE__,m);}}while(0)
static unsigned count(unsigned kind) {
    unsigned n=0;
    for(unsigned i=0;i<cf_diag.n[CFD_AUDIO];i++) {
        cf_diag_event_t e;cf_diag_read_event(CFD_AUDIO,i,&e);n+=(e.tag&65535u)==kind;
    }
    return n;
}
static void render(unsigned a,unsigned b,unsigned c,unsigned d,unsigned entry_lag) {
    now=((now/(HALF_FRAMES*544u))+2u)*(HALF_FRAMES*544u)+entry_lag*24u;
    lag=entry_lag*24u;costs[0]=a;costs[1]=b;costs[2]=c;costs[3]=d;block=0;
    fm1_alnk0_irq();
    CHECK(block==4,"real ISR renders all four blocks");
}
static void start_guard_case(void) {
    memset(trk,0,sizeof trk);
    trk[0].v[0]=(voice_t){1,1,1,1,48,1000};
    trk[0].v[1]=(voice_t){1,0,2,2,64,500};
    shed_req=0;shed_credit=SHED_CREDIT_MAX;shed_deferred=0;
    shed_first_ticks=HALF_TICKS/4;
    nested_us=voice_kills=0;killed_after_block=99;
}
static void guard_cases(void) {
    start_guard_case();
    render(670,670,670,670,0); render(670,670,670,670,0);
    CHECK(!shed_req && !voice_kills && shed_credit < (int32_t)SHED_CREDIT_MAX,
          "two short CPU peaks spend measured credit while DAC deadlines have headroom");
    for(unsigned i=0;i<3;i++) render(450,450,450,450,0);
    CHECK(shed_credit==(int32_t)SHED_CREDIT_MAX && !voice_kills,"idle time repays the bounded credit");

    start_guard_case();
    for(unsigned i=0;i<48 && !voice_kills;i++) {
        /* High/low blocks average 2530 us, but old two-over-85 never sees a pair. */
        if(i&1) render(570,570,570,570,0);
        else render(695,695,695,695,0);
    }
    CHECK(voice_kills==1,"sustained alternating overload is acted on despite cheap intervening halves");
    start_guard_case();
    shed_credit=0;
    render(700,700,700,700,0);
    CHECK(shed_req==SHED_RESERVE,"exhausted credit queues a reserve decision");
    render(400,400,400,400,0);
    CHECK(!voice_kills && !shed_req,"recovered current blocks cancel the pending soft decision");
    for(unsigned i=0;i<6;i++)render(400,400,400,400,0);
    render(650,650,650,650,0);
    CHECK(!voice_kills&&!shed_req&&shed_credit>0,"a repaid old deficit cannot remove a later tail");

    start_guard_case();
    render(550,550,550,550,0);
    render(450,450,450,450,2400);
    CHECK(voice_kills==1 && killed_after_block==0,"a hazardous start reacts before the first block despite full credit");
    start_guard_case();missed_entries=1;
    render(650,650,650,650,0);
    CHECK(voice_kills==1 && killed_after_block==0,"a lost whole boundary reacts even when the residual entry lag is zero");
    start_guard_case();
    render(3000,20,20,20,0);
    CHECK(voice_kills==1 && killed_after_block==1,"a newly missed first publication triggers before the next block");
    start_guard_case();
    render(400,400,400,3500,0);
    CHECK(!voice_kills && shed_req==SHED_DMA0+3,"a threatened final block queues immediate work at the next boundary");
    render(250,250,250,250,0);
    CHECK(voice_kills==1&&killed_after_block==0,"the final-block deadline request outranks soft credit");
    start_guard_case();
    for(unsigned i=0;i<20;i++){shed_req=0;shed_occupancy(9u*HALF_TICKS,0);}
    CHECK(shed_credit==-(int32_t)SHED_CREDIT_MAX,"a long stall cannot accumulate unbounded debt");
    for(unsigned i=0;i<20;i++){shed_req=0;shed_occupancy(0,0);}
    CHECK(shed_credit==(int32_t)SHED_CREDIT_MAX,"accumulated credit is bounded during silence");
}
int main(void) {
    now=100000u;cf_diag_start(0,1,0);
    render(450,450,450,450,0);
    CHECK(!count(CFD_BLOCK_LATE)&&!count(CFD_AUDIO_LATE)&&!count(CFD_SHED_REQUEST),"healthy schedule does not report lateness or overload");
    cf_diag_start(1,2,0);cr_dbg.stale=0;
    for (unsigned i=0;i<2u*HALF_WORDS;i++) abuf[i]=-32768;
    dma_half=(now/(HALF_FRAMES*544u)+2u)&1u;
    observe_dma=1; fx_out_blk=1;
    for (unsigned i=0;i<2u*CTL;i++) out_frac[i]=(int32_t)(i+1u);
    render(3400,30,30,30,0);
    CHECK(!exposed,"the DMA reader sees the old completed samples throughout DSP work");
    for (unsigned i=0;i<HALF_WORDS;i++)
        CHECK(abuf[dma_half*HALF_WORDS+i]==12800+out_frac[i%(2u*CTL)],"only final signed DAC words including clean fractional bits are published");
    observe_dma=0; fx_out_blk=0;
    CHECK(cr_dbg.stale==1,"the always-on counter records the uneven block deadline once");
    CHECK(count(CFD_BLOCK_LATE)==1&&count(CFD_AUDIO_LATE)==1,"actual first-block completion exposes the injected missed deadline");
    for(unsigned i=0;i<cf_diag.n[CFD_AUDIO];i++) {
        cf_diag_event_t event;cf_diag_read_event(CFD_AUDIO,i,&event);const cf_diag_event_t *e=&event;
        if((e->tag&65535u)==CFD_BLOCK_LATE)CHECK(e->tag>>16==1u&&e->a==3400u*24u-HALF_FRAMES*544u,"first-block mask and lateness match independent DMA deadline");
    }
    cf_diag.active=0;
    unsigned traces=count(CFD_BLOCK_LATE);
    render(800,400,400,400,2300);
    CHECK(cr_dbg.stale==2 && count(CFD_BLOCK_LATE)==traces,
          "a 2300 us entry delay and slow first block count even with event capture off");
    cf_diag_start(2,3,0);start_guard_case();shed_credit=350u*24u;
    cf_diag.flash_at=100;cf_diag.flash_ticks=297u*24;cf_diag.flash_seq=1;
    nested_us=50;
    render(650,650,650,650,400);
    render(650,650,650,650,400);
    CHECK(shed_req&&count(CFD_SHED_REQUEST)==1,"two overloaded halves request a voice release");
    render(650,650,650,650,0);
    CHECK(voice_kills==1&&trk[0].v[1].stage==4&&trk[0].v[0].gate,"actual shedding releases the eligible voice and preserves the lowest held note");
    CHECK(count(CFD_SHED)==1&&count(CFD_VOICES)==1,"actual voice loss is dated even without a PCM zero gap");
    CHECK(count(CFD_FLASH_WINDOW)==1,"most recent flash window accompanies anomaly once per lane");
    CHECK(felucca_dbg.last_us==2400u,"nested TIMER5 cost is distinct from render time");
    /* Review P2: a nested tick in logging is AFTER the render snapshot. It must
     * not be subtracted from that earlier render or affect the voice budget. */
    cf_diag_start(3,4,0);shed_req=0;shed_credit=0;t5_nested_ticks=0;log_irq_ticks=50u*24u;
    CHECK(shed_check(2400u*24u,100u*24u,0)==2400u,"nested IRQ during event logging does not alter captured render time");
    CHECK(t5_nested_ticks==50u*24u&&count(CFD_SHED_REQUEST)==1,"post-snapshot nested IRQ actually injected");
    uint32_t t0=now,snapshot_nested;
    t5_nested_ticks=0;now+=2400u*24u;clock_irq_ticks=50u*24u;
    uint32_t all=audio_wall_snapshot(t0,&snapshot_nested);
    CHECK(all==2450u*24u&&snapshot_nested==50u*24u,"timestamp/counter snapshot retries through a nested IRQ");
    guard_cases();
    printf("EVENT DEADLINES checks=%u failures=%u\n",checks,failed);
    return failed?1:0;
}
