/* SPDX-License-Identifier: GPL-3.0-only */
/* Real storage_hw.c + storage.c and the production RAM transaction algorithm.
 * NOR/SFC/IRQ are models; this cannot establish physical bus timing or boot ROM behavior.
 * cc -std=c11 -O1 -g -fsanitize=address,undefined tests/cf_flash_test.c -o /tmp/cf_flash_test */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
static unsigned checks, failed;
#define CHECK(c,m) do { checks++; if (!(c)) { failed++; if(failed<20) fprintf(stderr,"FAIL %s:%d %s\n",__FILE__,__LINE__,m); } } while(0)
#include "cf_flash_model.h"
static uint8_t nor[0x100000], snapshot[0x100000];
static uint32_t abuf[256], st_holes, fm1_ms, audio_halves;
static int irq_off;
static uint32_t irq_save(void) { CHECK(!irq_off,"storage starts outside IRQ"); irq_off=1; return 0; }
static void irq_restore(uint32_t f) { (void)f; CHECK(!fnor.busy,"IRQs require readable flash");irq_off=0; }
static uint32_t fm1_ticks(void) { if(!irq_off)audio_halves++; return fls_ticks(); }
static void fm1_wdt_feed(void) {}
static int audio_loud(void) { return 1; }
static int fl_read_slice_ram(uint32_t off,void *dst,uint32_t n) {
    CHECK(!fnor.busy&&!fnor.suspended,"no data reads until full transaction completed");
    if(off>sizeof nor||n>sizeof nor-off)return -8;
    return fls_read_bytes(off,dst,n);
}
#define CF_FLASH_COOP 1
#define FM1_TICKS_PER_US 24u
#define FL_FAR(f) (f)
#define FL_STORE_OK(a,n) (((a)>=0x97000u && (a)<=0xE0000u && (n)<=0xE0000u-(a)) || ((a)>=0xFC000u && (a)<=0xFF000u && (n)<=0xFF000u-(a)))
#ifdef __APPLE__
#define __attribute__(x)
#endif
#define ST_LOG_OBJ (OBJ_PROJECT0+3u)
#define CF_LOOP_STORE 1
#include "../firmware/src/storage_hw.c"
#include "../firmware/src/storage.c"

static void start(unsigned chip,unsigned swap) {
    fnor_reset(nor,chip,swap);memset(&st_flash,0,sizeof st_flash);
    memset(st_blank,0,sizeof st_blank);flash_ok=st_runtime=1;irq_off=0;
#ifdef ST_ASYNC
    memset(&st_async,0,sizeof st_async);memset(&st_io_job,0,sizeof st_io_job);
    st_io_active=st_io_result=0;
#endif
}
static void transactions(unsigned chip,unsigned swap) {
    uint8_t data[256];for(unsigned i=0;i<256;i++)data[i]=(uint8_t)(i^0xA5);
    start(chip,swap);memset(nor,0xFF,sizeof nor);
    CHECK(st_prog(0x9D000,data,sizeof data)==0,"full page write finishes");
    CHECK(!memcmp(nor+0x9D000,data,sizeof data),"program data exact");
    CHECK(fnor.programs==8&&fnor.suspends>0&&fnor.resumes>0,"32-byte commands actually suspend/resume");
    CHECK(st_erase(0x9D000)==0,"sector erase finishes");
    for(unsigned i=0;i<4096;i++)CHECK(nor[0x9D000+i]==255,"erase leaves all bytes erased");
    CHECK(!fnor.bad_progress&&!fnor.bad_read,"datasheet progress/read constraints");
    CHECK(!st_flash.over_budget&&st_flash.max_off_us<=450,"modeled blackout within USB budget");
    CHECK(st_holes==0,"cooperative erase does not silence analogue DMA");
    unsigned commands=fnor.commands;
    CHECK(st_prog(0x5000,data,1)<0&&st_erase(0x5000)<0,"app/loader writes rejected");
    CHECK(commands==fnor.commands,"invalid address does not touch SPI");
    uint8_t readback[33];
    CHECK(st_read(0,readback,32)==0,"updater can read boot header");
    CHECK(st_read(0xE0000,readback,32)==0,"updater can read staging area");
    CHECK(st_read(0xFFFFF,readback,1)==0,"last chip byte remains readable");
    commands=fnor.commands;
    CHECK(st_read(0xFFFFF,readback,2)<0&&st_read(0xFFFFFFFEu,readback,4)<0&&
          st_read(0,readback,0xFFFFFFFFu)<0,"out-of-chip and wrapping reads rejected");
    CHECK(commands==fnor.commands,"invalid full read range touches no SPI or destination");
    flash_ok=0;CHECK(st_prog(0x9D000,data,1)<0&&st_erase(0x9D000)<0,"unknown chip rejected");
    printf("TRANSACTIONS chip=%s sus=%s max_off_us=%u slices=%u\n",chip?"UCUN":"Puya",swap?"swapped":"section9.33",st_flash.max_off_us,st_flash.slices);
}
static void faults(unsigned chip,unsigned swap) {
    uint8_t data=0x42;
    start(chip,swap);fnor.ignore_suspend=1;
    CHECK(st_prog(0x9D000,&data,1)==-11,"ignored suspend reports failure");
    CHECK(!fnor.busy&&!fnor.suspended,"error drains operation before XIP");
    unsigned ops=fnor.commands;CHECK(st_prog(0x9D001,&data,1)<0&&fnor.commands==ops,"failure latches further writes until reboot");
    start(chip,swap);fnor.ignore_resume=1;
    CHECK(setjmp(fnor_jump)==0? (st_prog(0x9D000,&data,1),0) : fnor.stop_count==1,"ignored resume cannot return to XIP with pending write");
    start(chip,swap);fnor.reject_wren=1;
    CHECK(st_prog(0x9D000,&data,1)==-3&&!fnor.busy,"write protection is a safe error");
    start(chip,swap);fnor.stuck_busy=1;fnor.ignore_suspend=1;
    CHECK(setjmp(fnor_jump)==0? (st_erase(0x9D000),0) : fnor.stop_count==1,"stuck busy is fail-stop in RAM");
    start(chip,swap);fnor.spi_fail=1;
    CHECK(setjmp(fnor_jump)==0? (st_prog(0x9D000,&data,1),0) : fnor.stop_count==1,"SPI failure is fail-stop");
    start(chip,swap);fnor.pp_us=1;
    CHECK(st_prog(0x9D000,&data,1)==0&&!fnor.suspends,"fast completion is not mistaken for suspend");
    start(chip,swap);fnor.pp_us=250;
    CHECK(st_prog(0x9D000,&data,1)==0&&!fnor.suspended,"completion races suspend safely");
    start(chip,swap);fnor.ticks=0xFFFFFF00ull;
    CHECK(st_prog(0x9D000,&data,1)==0,"TIMER4 wrap keeps bounded progress");
}
static void save_case(unsigned kind,const uint8_t *data) {
#ifdef ST_ASYNC
    if(kind==2) (void)st_async_tidy(ST_LOG_OBJ,0);
    else (void)st_async_put(ST_LOG_OBJ,data,200,kind==1?ST_NOERASE:ST_ROLL,0);
    st_async_drain();
#else
    if(kind==2) (void)st_tidy(ST_LOG_OBJ);
    else (void)st_put(ST_LOG_OBJ,data,200,kind==1?ST_NOERASE:ST_ROLL);
#endif
}
static void cuts(unsigned chip,unsigned swap,unsigned kind) {
    uint8_t before[200],after[200],got[200];
    memset(before,0x32,sizeof before);memcpy(after,before,sizeof after);after[7]=0x17;after[99]=0x51;
    start(chip,swap);memset(nor,255,sizeof nor);
    CHECK(st_put(ST_LOG_OBJ,before,200,ST_ROLL)==0,"initial valid commit");
    /* Force an erase for the full save; a log delta for the tidy case. */
    if(kind==0)memset(nor+st_sector(ST_LOG_OBJ,1),0x55,4096);
    if(kind==2) { CHECK(st_put(ST_LOG_OBJ,after,200,ST_NOERASE)==0,"delta before tidy");memcpy(before,after,200); }
    memcpy(snapshot,nor,sizeof nor);
    start(chip,swap);save_case(kind,after);unsigned total=fnor.events;
    CHECK(st_load(ST_LOG_OBJ,got,sizeof got)==200&&!memcmp(got,after,200),"completed save/tidy reloads exact value");
    /* Power cut at every command boundary, during active and suspended states. */
    for(unsigned cut=1;cut<=total;cut++) {
        memcpy(nor,snapshot,sizeof nor);start(chip,swap);fnor.cut_at=cut;
        int jump=setjmp(fnor_jump);
        if(!jump)save_case(kind,after);
        else CHECK(jump==2,"expected injected power cut, not driver panic");
        start(chip,swap);
        CHECK(st_load(ST_LOG_OBJ,got,sizeof got)==200,"power cut retains a valid copy");
        CHECK(!memcmp(got,before,200)||!memcmp(got,after,200),"power cut exposes only complete old/new record");
    }
    /* Warm reset with the NOR still suspended: drain, then load. */
    memcpy(nor,snapshot,sizeof nor);start(chip,swap);
    fls_job_t j={0};j.off=st_sector(ST_LOG_OBJ,1);j.src=after;j.n=32;
    CHECK(fl_slice_ram(&j)==1,"warm reset fixture is actually suspended");
    fls_drain();CHECK(!fnor.busy&&!fnor.suspended,"warm reset recovery finishes without resetting QE");
    memset(st_blank,0,sizeof st_blank);
    CHECK(st_load(ST_LOG_OBJ,got,sizeof got)==200,"warm reset retains readable committed record");
    printf("POWER_CUT chip=%s sus=%u kind=%u cut_points=%u\n",chip?"UCUN":"Puya",swap,kind,total);
}
/* M-UPGRADE portable core: a synchronous host and NOR fixture exercise the
 * header/data scratch union, decoder independence, success and failed retry. */
#define FELUCCA_ID "FM-1_930"
#define FELUCCA_OTA_DRYRUN 0
#include "../firmware/src/ota.c"
static uint8_t update_package[0x10000], update_response[640];
static uint32_t update_response_len, update_time, update_commits;
static int update_bad_head;
static uint32_t ota_now_ms(void) { return update_time++; }
static void ota_idle(void) { update_time++; }
static void ota_show(uint32_t step, int32_t code) { (void)step; (void)code; }
static int ota_erase(uint32_t off) {
    if(off<OTA_AREA || off+4096>OTA_AREA+OTA_AREA_LEN || (off&4095)) return -8;
    memset(nor+off,255,4096);return 0;
}
static int ota_prog(uint32_t off, const void *p, uint32_t n) {
    if(off<OTA_AREA || off+n>OTA_AREA+OTA_AREA_LEN) return -8;
    for(uint32_t i=0;i<n;i++)nor[off+i]&=((const uint8_t *)p)[i];
    return 0;
}
static int ota_fread(uint32_t off, void *p, uint32_t n) { return st_read(off,p,n); }
static void ota_commit(const uint8_t *p) {
    CHECK(ota_rd32(p+72)==OTA_AREA && ota_crc16(p+2,78,0)==ota_rd16(p),"update commit record valid");
    update_commits++;
}
static int ota_frame_get(const uint8_t **p, uint32_t *n) {
    *p=update_response; *n=update_response_len; return *n != 0;
}
static void ota_frame_done(void) { update_response_len=0; }
static int ota_wire_send(const uint8_t *p, uint32_t n) {
    uint8_t request[64], response[527];
    uint32_t d=ota_unpack7(p+1,n-2,request,sizeof request), addr, len, sum=0;
    if(d!=15 || request[2]!=0x30) return 0;
    addr=ota_rd32(request+7);len=ota_rd16(request+11);
    CHECK(len<=512,"update read fits response buffer");
    memset(response,0,sizeof response); response[1]=0x59;response[2]=0x30;
    ota_wr32(response+3,len+8); ota_wr32(response+7,addr);ota_wr32(response+11,len);
    if(addr==0xE0000000u) memcpy(response+14,"success",8);
    else {
        CHECK(addr+len<=sizeof update_package,"update request within package");
        memcpy(response+14,update_package+addr,len);
        if(update_bad_head && addr==0) response[14]^=1;
    }
    for(uint32_t i=6;i<len+14;i++)sum+=response[i];
    response[len+14]=(uint8_t)~sum;
    update_response_len=ota_pack7(response,len+15,update_response);
    return 0;
}
static void update_crc_tail(uint8_t *p,uint32_t n,uint32_t want) {
    uint32_t prefix=ota_crc16(p,n-2,0);
    for(uint32_t i=0;i<65536;i++) {
        ota_wr16(p+n-2,i);
        if(ota_crc16(p+n-2,2,prefix)==want)return;
    }
    CHECK(0,"CRC fixture has a matching tail");
}
static void update_scratch(void) {
    const uint32_t off=0x8000,len=600;
    uint8_t *hdr=update_package,*outer=update_package+off,*body=outer+32;
    start(0,0);memset(nor,255,sizeof nor);memset(update_package,0,sizeof update_package);
    ota_wr32(body+4,4096);ota_wr32(body+8,0x01C0A800u);
    ota_wr16(body,ota_crc16(body+2,30,0));memcpy(body+0x28,"FELUCCA-LOADER-1",16);
    ota_wr16(outer+2,ota_crc16(body,len,0));ota_wr32(outer+4,32);ota_wr32(outer+8,len);
    outer[12]=0x41;ota_wr16(outer,ota_crc16(outer+2,30,0));
    ota_wr16(hdr+8,2);
    ota_wr32(hdr+0x40+8,0x4000);ota_wr32(hdr+0x40+12,0x1000);
    ota_wr16(hdr+0x90,100);ota_wr32(hdr+0x90+8,off);ota_wr32(hdr+0x90+12,len+32);
    ota_jl_enc(hdr+0x40,0x50);ota_jl_enc(hdr+0x90,0x50);
    ota_wr16(hdr+2,ota_crc16(hdr+0x40,0xa0,0));ota_wr16(hdr,ota_crc16(hdr+2,0x3e,0));ota_jl_enc(hdr,0x40);
    update_bad_head=1;
    CHECK(ota_session()==-2 && !update_commits,"bad header refuses before staging");
    update_bad_head=0;
    CHECK(ota_session()==0 && update_commits==1,"retry stages and commits own loader with shared scratch");
    CHECK(!memcmp(nor+OTA_AREA+32,body,len),"staged loader equals package after scratch reuse");
    CHECK(ota_crc16(nor+OTA_AREA+2,30,0)==ota_rd16(nor+OTA_AREA),"staged head is valid");
    /* Official loader: b and mine must remain independent during all 32
     * boot-header comparisons, including a rejected head and another retry. */
    ota_wr32(outer+8,OTA_LDR_LEN);
    update_crc_tail(body,OTA_LDR_LEN,OTA_LDR_DCRC);
    ota_wr16(outer+2,OTA_LDR_DCRC);
    update_crc_tail(outer+2,30,OTA_LDR_HCRC);ota_wr16(outer,OTA_LDR_HCRC);
    ota_jl_enc(hdr,0x40);ota_jl_enc(hdr+0x90,0x50);
    ota_wr32(hdr+0x90+12,OTA_LDR_LEN+32);ota_jl_enc(hdr+0x90,0x50);
    ota_wr16(hdr+2,ota_crc16(hdr+0x40,0xa0,0));ota_wr16(hdr,ota_crc16(hdr+2,0x3e,0));ota_jl_enc(hdr,0x40);
    memcpy(nor,update_package+0x4000,0x4000);nor[0x1234]^=1;
    CHECK(ota_session()==-5 && update_commits==1,"official loader rejects mismatching boot head");
    nor[0x1234]^=1;
    CHECK(ota_session()==0 && update_commits==2,"official loader comparison uses independent b and mine");
    CHECK(!memcmp(nor+OTA_AREA+32,body,OTA_LDR_LEN),"official loader staged intact");
    printf("OTA scratch: own/official loaders, failed headers, retries and commits checked\n");
}

static void legacy_sound_migration(unsigned chip) {
    uint8_t old[204], next[252], got[252];
    uint32_t obj=OBJ_CFPSND,base=st_sector(obj,0);
    st_hdr_t h;
    start(chip,0);memset(nor,255,sizeof nor);memset(old,17,sizeof old);
    memset(next,0,sizeof next);memcpy(next,old,sizeof old);next[240]=91;
    memset(&h,255,sizeof h);h.magic=ST_MAGIC;h.type=obj;h.slot=0;h.seq=1;h.len=sizeof old;
    h.crc=st_crc32(old,sizeof old);h.hcrc=st_crc32(&h,sizeof h-4);
    memcpy(nor+base,&h,sizeof h);memcpy(nor+base+256,old,sizeof old);
    memcpy(snapshot,nor,sizeof nor);
#ifdef ST_ASYNC
    CHECK(st_async_put(obj,next,sizeof next,0,0)==0,"queue legacy sound migration");
    /* Force a foreground read of the old copy during the background write. */
    CHECK(st_current(obj,&h)>=0 && st_cfps_legacy,"old geometry remains readable during migration");
    st_async_drain();
#else
    CHECK(st_save(obj,next,sizeof next)==0,"sync legacy sound migration");
#endif
    CHECK(st_load(obj,got,sizeof got)==sizeof next && !memcmp(got,next,sizeof next),"migrated sounds exact");
    unsigned total=fnor.events;
    for(unsigned cut=1;cut<=total;cut++) {
        memcpy(nor,snapshot,sizeof nor);start(chip,0);fnor.cut_at=cut;
        if(!setjmp(fnor_jump)) {
#ifdef ST_ASYNC
            st_async_put(obj,next,sizeof next,0,0);st_async_drain();
#else
            st_save(obj,next,sizeof next);
#endif
        }
        start(chip,0);
        int n=st_load(obj,got,sizeof got);
        CHECK((n==sizeof old&&!memcmp(got,old,sizeof old)) || (n==sizeof next&&!memcmp(got,next,sizeof next)),
              "interrupted sound migration keeps old or new record");
    }
    printf("SOUND MIGRATION chip=%u cut_points=%u\n",chip,total);
}

int main(int argc,char **argv) {
    for(unsigned chip=0;chip<2;chip++)for(unsigned swap=0;swap<2;swap++) {
        transactions(chip,swap);if(argc>1)continue;faults(chip,swap);
        for(unsigned kind=0;kind<3;kind++)cuts(chip,swap,kind);
    }
    update_scratch();
    legacy_sound_migration(0);legacy_sound_migration(1);
    printf("FLASH checks=%u failures=%u\n",checks,failed);return failed?1:0;
}
