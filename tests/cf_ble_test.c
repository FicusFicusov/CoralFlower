/* SPDX-License-Identifier: GPL-3.0-only */
/* Real BLE stack + fake WL82; no device accesses. cc -O1 -Itests/ble_fake
 * -fsanitize=undefined -fno-sanitize-recover=all tests/cf_ble_test.c -o /tmp/cf_ble_test */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#define CF_BLE 1
#define RING_PUBLISH() __asm__ volatile("" ::: "memory")
#define BLE_STATE_MEMORY
#define BLE_DMA_MEMORY __attribute__((aligned(4)))
#define FM1_RF_CAL_MEMORY
#define BLE_RF_RES
static volatile uint32_t fm1_ms = 5000;
static uint32_t ie_state = 1;
static uint32_t fm1_icfg(void) { return ie_state; }
static void fm1_irq_off(void) { ie_state = 0; }
static void fm1_icfg_set(uint32_t v) { ie_state = v; }
#define MQ 64u
static uint32_t midi_in_q[MQ], midi_in_src[MQ], midi_in_ms[MQ];
static volatile uint32_t mi_w, mi_r;
static volatile uint8_t ble_midi_lost;
static uint32_t global_overflow, enqueues;
static int midi_enqueue_at(uint32_t p, uint32_t source, uint32_t ms)
{
    if (mi_w - mi_r >= MQ) { global_overflow++; return 0; }
    midi_in_q[mi_w % MQ] = p;
    midi_in_src[mi_w % MQ] = source;
    midi_in_ms[mi_w % MQ] = ms;
    enqueues++;
    mi_w++;
    return 1;
}
#define ST_PAYLOAD_MAX 4000u
#define OBJ_CFBLE 42u
static uint8_t st_obj[ST_PAYLOAD_MAX] __attribute__((aligned(4)));
static int st_len = -1, st_saves, st_fail, mutate_save, quiet = 1;
static void changed_while_saving(void);
static int st_load(uint32_t obj, void *d, uint32_t max)
{
    assert(obj == OBJ_CFBLE);
    if (st_len < 0 || (uint32_t)st_len > max) return -1;
    memcpy(d, st_obj, (size_t)st_len); return st_len;
}
static int st_save(uint32_t obj, const void *s, uint32_t n)
{
    assert(obj == OBJ_CFBLE && n <= sizeof st_obj);
    if (st_fail) return -1;
    memcpy(st_obj, s, n); st_len = (int)n; st_saves++;
    if (mutate_save) { mutate_save = 0; changed_while_saving(); }
    return 0;
}
#define ST_ASYNC_MAX 512u
/* the background save (storage_async.c), done at once here: its result reaches done as the real one's would */
static int st_async_put(uint32_t obj, const void *s, uint32_t n, uint32_t how, void (*done)(int))
{
    int rc;
    (void)how;
    rc = st_save(obj, s, n);
    if (done) done(rc);
    return 0;
}
#define REST() (fm1_ms += 1500u)   /* cf_ble.c CFBL_SAVE_REST_MS: the record rests before its save */
static int st_read(uint32_t off, void *dst, uint32_t n) { (void)off; memset(dst, 0xFF, n); return 0; }
static int flash_ok = 1, cr_safe;
static struct { uint32_t failed; } bootguard;
static int cf_ble_quiet(void) { return quiet; }
static void fm1_ble_crumb_boot(void) {}
#include "../firmware/src/cf_ble.c"
static void changed_while_saving(void) { cfbl_rec.reserved++; cfbl_changed(); }
static unsigned checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr,"FAIL line %u: %s\n",__LINE__,#c); return 1; } } while (0)
static uint32_t pk(uint32_t st, uint32_t a, uint32_t b)
{ return (st == 0xF2u ? 3u : st >> 4) | st << 8 | a << 16 | b << 24; }
static void fresh(void)
{
    memset(&cfbl,0,sizeof cfbl); memset(&cfbl_rec,0,sizeof cfbl_rec);
    memset(&bcen,0,sizeof bcen); memset(&bll,0,sizeof bll); memset(&drv,0,sizeof drv);
    memset(&bscan,0,sizeof bscan); memset(&bhs_key,0,sizeof bhs_key); memset(&fk,0,sizeof fk);
    mi_w = mi_r = ble_midi_lost = global_overflow = enqueues = 0;
    st_len = -1; st_saves = st_fail = mutate_save = cr_safe = 0;
    quiet = flash_ok = 1; bootguard.failed = 0; rfs = 0; fm1_ms = 5000;
    fk.tick_per_read = 24; smp_passkey = BLE_NO_PASSKEY;
}
static void boot_mode(unsigned mode)
{
    cfbl_rec.magic=CFBL_MAGIC; cfbl_rec.ver=1; cfbl_rec.mode=(uint8_t)mode;
    ble_store_reset(&cfbl_rec.device);
    memcpy(st_obj,&cfbl_rec,sizeof cfbl_rec); st_len=sizeof cfbl_rec;
    cf_ble_boot(); cf_ble_supplies(1); cf_ble_start_boot();
}
static int t_boot(void)
{
    char s[80];
    fresh(); cf_ble_boot();                     /* 0.8: Off too, the radio starts at every power-on */
    CHECK(cfbl.booted && !cf_ble_mode() && cf_ble_will_start() && !cf_ble_running());
    cf_ble_start_boot(); CHECK(!cf_ble_running()); /* supply acknowledgement mandatory */
    cf_ble_supplies(1); cf_ble_start_boot();
    CHECK(cf_ble_running() && bll.state==LL_OFF && !cfbl.drain_work);   /* Off: silent, TIMER5 asleep */
    CHECK((cfbl_rec.addr[5]&0xC0u)==0xC0u);
    uint32_t started=cfbl.start_us;
    CHECK(cf_ble_set(CF_BLE_VISIBLE) && cf_ble_running() && !cfbl.pending && bll.state==LL_ADV);   /* K2: at once */
    cf_ble_status(s,sizeof s); CHECK(!strstr(s,"Restart") && !strstr(s,"Waiting"));
    quiet=0; cf_ble_poll(); CHECK(st_saves==0);
    quiet=1; st_fail=1; REST(); cf_ble_poll(); CHECK(cfbl.generation!=cfbl.saved_generation);
    st_fail=0; cf_ble_poll(); CHECK(st_saves==1 && cfbl.generation==cfbl.saved_generation);
    CHECK(((const cfbl_rec_t *)st_obj)->mode==CF_BLE_VISIBLE);
    CHECK(cf_ble_set(0) && bll.state==LL_OFF);
    CHECK(cf_ble_set(2) && bll.state==LL_SCAN && cfbl.start_us==started);
    CHECK(!cf_ble_set(3));
    fresh(); cr_safe=1; cf_ble_boot(); CHECK(!cfbl.booted && !cf_ble_will_start() && !cf_ble_set(1));
    fresh(); flash_ok=0; cf_ble_boot(); CHECK(!cfbl.booted && !cf_ble_will_start());
    /* a failed boot never starts the radio: K2 saves the mode, the screen asks for a power cycle */
    fresh(); bootguard.failed=1; boot_mode(0); CHECK(!cf_ble_running() && !cfbl.pending);
    CHECK(cf_ble_set(CF_BLE_VISIBLE) && !cf_ble_running() && cfbl.pending);
    quiet=0; cf_ble_poll(); cf_ble_status(s,sizeof s); CHECK(strstr(s,"Waiting to save"));
    quiet=1; REST(); cf_ble_poll(); cf_ble_status(s,sizeof s); CHECK(strstr(s,"Restart"));
    fresh(); bootguard.failed=1; boot_mode(1); CHECK(!cf_ble_running() && cfbl.pending);
    fresh(); boot_mode(0); CHECK(cf_ble_running() && bll.state==LL_OFF && !cfbl.drain_work);
    fresh(); cfbl_rec.magic=CFBL_MAGIC; cfbl_rec.ver=1; cfbl_rec.mode=1;
    memcpy(st_obj,&cfbl_rec,sizeof cfbl_rec); st_len=sizeof cfbl_rec;
    cf_ble_boot(); cf_ble_supplies(0); cf_ble_start_boot(); CHECK(!cf_ble_running() && cfbl.pending);
    return 0;
}
static int t_midi(void)
{
    uint32_t p, ms, i;
    fresh(); boot_mode(1);
    CHECK(!cf_ble_emit(pk(0x90,60,100)));
    cfbl.ready=1; fm1_ms=1000; CHECK(cf_ble_emit(pk(0x90,60,100)));
    fm1_ms=1010; CHECK(cf_ble_emit(pk(0xF8,0,0)));
    CHECK(ble_app_midi_peek(&p,&ms) && p==pk(0xF8,0,0) && ms==1010); ble_app_midi_pop();
    CHECK(ble_app_midi_peek(&p,&ms) && p==pk(0x90,60,100) && ms==1000); ble_app_midi_pop();
    CHECK(!ble_app_midi_peek(&p,&ms));
    CHECK(!cf_ble_emit(0x00900104u) && !cf_ble_emit(pk(0xF6,0,0)) && !cf_ble_emit(pk(0x90,128,100)));
    fm1_ms=7000; ble_app_midi_in(pk(0x90,60,100),8190,3); cf_ble_drain();
    CHECK(mi_w==1 && midi_in_ms[0]==6995 && midi_in_src[0]==3 && midi_in_q[0]==pk(0x90,60,100));
    ble_app_midi_in(pk(0x80,60,0),0,3000); cf_ble_drain(); CHECK(midi_in_ms[1]==7000);
    mi_w=mi_r+MQ; ble_app_midi_in(pk(0x90,61,100),0,0); cf_ble_drain();
    CHECK(cfbl.rw-cfbl.rr==1 && !global_overflow);
    mi_r++; cf_ble_drain(); CHECK(cfbl.rw==cfbl.rr && !global_overflow);
    for (i=0;i<CFBL_Q+1;i++) ble_app_midi_in(pk(0x90,62,100),0,0);
    CHECK(cfbl.overflow && !cfbl.ready); cf_ble_drain(); CHECK(ble_midi_lost && cfbl.rw==cfbl.rr);
    cf_ble_poll(); CHECK(!cfbl.overflow); ble_midi_lost=0; cf_ble_drain(); ble_midi_lost=0;
    cfbl.ready=1;
    for (i=0;i<CFBL_Q;i++) CHECK(cf_ble_emit(pk(0x90,60,100)));
    CHECK(!cf_ble_emit(pk(0x80,60,0)) && cfbl.overflow && !cfbl.ready);
    CHECK(!ble_app_midi_peek(&p,&ms)); cf_ble_drain(); CHECK(ble_midi_lost);
    cf_ble_poll(); CHECK(!cfbl.overflow && cfbl.tw==cfbl.tr);
    cfbl.ready=1;
    for (i=0;i<CFBL_RT;i++) CHECK(cf_ble_emit(pk(0xF8,0,0)));
    CHECK(!cf_ble_emit(pk(0xFC,0,0)) && cfbl.overflow);
    cf_ble_poll(); cfbl.ready=cfbl.connected=1; ble_app_state(); cf_ble_drain();
    CHECK(ble_midi_lost && !cfbl.ready && !global_overflow);
    return 0;
}
static void report(uint8_t id,const char *name)
{
    uint8_t p[39]={0}; unsigned n=(unsigned)strlen(name);
    if(n>10)n=10;
    p[0]=0x40; p[1]=(uint8_t)(6+18+n+2); p[2]=id; p[7]=0xC0;
    p[8]=17; p[9]=7; memcpy(p+10,BLE_UUID_MIDI_SVC,16);
    p[26]=(uint8_t)(n+1); p[27]=9; memcpy(p+28,name,n);
    ble_ll_hw_adv_report(p,(uint8_t)(28+n),0,37);
}
static int t_keyboard(void)
{
    char s[40]; uint8_t rand[8]={1},ltk[16]={2};
    fresh(); boot_mode(2);
    CHECK(bll.state==LL_SCAN && !cf_ble_connect() && cf_ble_passkey()==BLE_NO_PASSKEY);
    report(1,"Keys A"); report(2,"Keys B"); cf_ble_poll(); CHECK(cf_ble_device_count()==2);
    cf_ble_select(1); cf_ble_device_name(cf_ble_selected(),s,sizeof s); CHECK(!strcmp(s,"Keys B"));
    CHECK(cf_ble_connect() && ble_central_state()==BLE_CS_CONNECTING && bcen.peer.addr[0]==2);
    CHECK(!cf_ble_connect());
    fm1_ms+=10001; cf_ble_poll(); CHECK(ble_central_state()==BLE_CS_IDLE && bll.state==LL_SCAN);
    report(1,"Keys A"); report(2,"Keys B"); cf_ble_poll(); cf_ble_select(1);
    CHECK(cf_ble_connect());
    struct ble_keys k={0}; k.has=BLE_KEYS_LTK|BLE_KEYS_AUTH; memcpy(k.ltk,ltk,16); memcpy(k.rand,rand,8); k.ediv=9;
    ble_app_central_keys(&k); CHECK(cfbl_rec.device.dev.info&BLE_DEV_BONDED);
    cf_ble_disconnect(); CHECK(ble_central_state()==BLE_CS_IDLE && bll.state==LL_SCAN);
    CHECK(cf_ble_connect() && bcen.peer.bonded && bcen.peer.ediv==9 && (bcen.peer.sec&BLE_PEER_AUTH));
    cf_ble_disconnect(); bcen.fail=BLE_CF_KEY; cf_ble_poll(); CHECK(!(cfbl_rec.device.dev.info&BLE_DEV_BONDED));
    bcen.fail=BLE_CF_NEED_MITM; cf_ble_poll(); CHECK(cfbl_rec.device.dev.sec&BLE_DEV_SEC_MITM);
    CHECK(cf_ble_connect() && (bcen.peer.sec&BLE_PEER_MITM));
    cf_ble_disconnect(); bsmp.init=1; bsmp.st=I_RSP; smp_passkey=12345; CHECK(cf_ble_passkey()==12345);
    cf_ble_forget(); CHECK(!ble_store_has_last(&cfbl_rec.device) && !bhs_key.valid);
    cf_ble_scan(); CHECK(cf_ble_device_count()==0);
    report(1,"Keys A"); report(2,"Keys B"); cf_ble_poll(); cf_ble_select(1);
    fm1_ms+=11000; report(1,"Keys A"); cf_ble_poll();
    CHECK(cf_ble_device_count()==1 && cf_ble_selected()>=cf_ble_device_count() && !cf_ble_connect());
    cf_ble_poll(); CHECK(cf_ble_selected()>=cf_ble_device_count() && !cf_ble_connect());
    cf_ble_select(1); CHECK(cf_ble_selected()==0 && cf_ble_connect());
    return 0;
}
static int t_close_and_save(void)
{
    uint32_t old; uint8_t r[8]={3},k[16]={4};
    fresh(); boot_mode(1);
    bll.state=LL_CONN; bll.enabled=1; cfbl.connected=cfbl.ready=1;
    CHECK(cf_ble_set(2) && cfbl.closing && !cfbl.ready && !bll.enabled);
    old=cfbl.rw; ble_app_midi_in(pk(0x90,60,100),0,0); CHECK(cfbl.rw==old);
    fm1_ms+=1001; cf_ble_poll(); CHECK(!cfbl.closing && bll.state==LL_SCAN);
    cf_ble_set(1); ble_app_bond(r,123,k); CHECK(cfbl_rec.bond[0]==0xB5);
    mutate_save=1; REST(); cf_ble_poll(); CHECK(cfbl.saved_generation!=cfbl.generation);
    REST(); cf_ble_poll(); CHECK(cfbl.saved_generation==cfbl.generation);
    CHECK(((cfbl_rec_t*)st_obj)->reserved==cfbl_rec.reserved);
    cf_ble_forget(); CHECK(cfbl_rec.bond[0]==0 && !bhs_key.valid);
    return 0;
}
/* The main/TIMER5 gates must sleep with Off (the radio started but silent), after a completed turn-off
 * or Forget. A dirty record must keep the save path awake. */
static int t_knob_rest(void)                       /* K2 turned step by step: one save, once the knob rests */
{
    fresh(); cf_ble_boot();
    CHECK(cf_ble_set(CF_BLE_VISIBLE)); cf_ble_poll(); fm1_ms += 200u;
    CHECK(cf_ble_set(CF_BLE_KEYBOARD)); cf_ble_poll(); fm1_ms += 200u;
    CHECK(cf_ble_set(CF_BLE_VISIBLE)); cf_ble_poll(); fm1_ms += 200u;
    cf_ble_poll(); CHECK(st_saves == 0);           /* (still turning: nothing written) */
    REST(); cf_ble_poll(); CHECK(st_saves == 1 && cfbl.generation == cfbl.saved_generation);
    CHECK(((const cfbl_rec_t *)st_obj)->mode == CF_BLE_VISIBLE);
    return 0;
}
static int t_off_idle(void)
{
    fresh(); cf_ble_boot(); cf_ble_supplies(1); cf_ble_start_boot();   /* Off at power-on: started, silent */
    CHECK(cf_ble_running() && bll.state==LL_OFF && !cfbl.drain_work && fk.rf_starts==1 && fk.bb_starts==1);
    CHECK(cfbl.poll_work);                       /* (the new address is still to be saved) */
    REST(); cf_ble_poll(); CHECK(!cfbl.poll_work && !cfbl.drain_work && st_saves==1);
    cf_ble_forget();
    CHECK(cfbl.poll_work && !cfbl.closing && bll.state==LL_OFF);
    cf_ble_drain(); CHECK(ble_midi_lost && !cfbl.drain_work);
    quiet=0; cf_ble_poll(); CHECK(cfbl.poll_work && st_saves==1);
    quiet=1; mutate_save=1; REST(); cf_ble_poll(); CHECK(cfbl.poll_work);
    REST(); cf_ble_poll(); CHECK(!cfbl.poll_work && st_saves==3 && bll.state==LL_OFF);
    CHECK(cf_ble_set(1) && cfbl.poll_work && cfbl.drain_work && bll.state==LL_ADV);   /* K2 on an Off power-on: at once */
    REST(); cf_ble_poll(); CHECK(cfbl_rec.mode==1 && cf_ble_running());
    bll.state=LL_CONN; bll.enabled=1; cfbl.connected=cfbl.ready=1;
    CHECK(cf_ble_set(0) && cfbl.closing && cfbl.poll_work && cfbl.drain_work);
    cf_ble_drain(); CHECK(ble_midi_lost && !cfbl.drain_work);
    fm1_ms+=1501; cf_ble_poll(); CHECK(!cfbl.closing && bll.state==LL_OFF && !cfbl.poll_work);   /* (1 s to close; 1.5 s rest
                                                         * before the Off is saved) */
    CHECK(cf_ble_set(2) && cfbl.poll_work && cfbl.drain_work && bll.state==LL_SCAN);
    CHECK(fk.rf_starts==1 && fk.bb_starts==1); /* live role changes never recalibrate */
    return 0;
}
int main(void)
{
    if(t_boot()||t_midi()||t_keyboard()||t_close_and_save()||t_off_idle()||t_knob_rest())return 1;
    printf("CoralFlower BLE glue: %u checks passed; state=%zu record=%zu, stack globals=%zu bytes (host layout)\n",
           checks,sizeof cfbl,sizeof cfbl_rec,sizeof cfbl+sizeof cfbl_rec+sizeof bb+sizeof bll+sizeof bscan+
           sizeof llc+sizeof bcen+sizeof bgc+sizeof batt+sizeof bsmp+sizeof bhs+sizeof bgap+sizeof bhs_key+sizeof drv+sizeof hwd+sizeof ble_hw_stat);
    return 0;
}
