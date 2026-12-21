/* SPDX-License-Identifier: GPL-3.0-only
 * Same panel, USB queue, display and audio path as cf_biotron_ui_test.
 * Verify both mappings and the previous three-mode wire format. */
#define CF_ARP_PAUSE_FIXTURE
#include "cf_arp_pause_test.c"

static void packet(unsigned s,unsigned k,unsigned v)
{
    CHECK(midi_enqueue(s>>4 | s<<8 | k<<16 | v<<24,1),"plant input");
}
static void sample_window(unsigned ms,int sound)
{
    energy=0;
    pump(ms);
    CHECK(sound ? energy>0.0001*ms : energy==0,"audio gate");
}
static void plant(int on)
{
    if(on) ++cf_bio_session;
    else usb_midi_lost=1;
    cf_bio_link=on;
    pump(100);
}
int main(void)
{
    web_boot();pump(2100);
    wav=tmpfile();if (!wav) return 2;
    tap(EMU_B_HOME);
    CHECK(!bio_pref.unlocked && bio_pref.mode==BIO_ROOTS,"unconnected HOME");
    plant(1);pump(5500);tap(EMU_B_HOME);
    CHECK(cu.scr==SCR_HOME && bio_pref.mode==BIO_ROOTS && cfc.hold,"guide exit");
    tap(EMU_B_HOME);
    CHECK(bio_pref.mode==BIO_KEYS && !strcmp(bio_modes[bio_pref.mode],"CHORDS"),"CHORDS");
    packet(0x91,62,88);pump(160);
    tap(EMU_B_HOME);
    CHECK(bio_pref.mode==BIO_ROOTS && !cu.xkeys && !cu.xroots && !cfc.nroots,"no held key leaks");
    CHECK(bio.switched && cu.now-bio.switched>=BIO_MODE_IN,"second press keeps the card up");
    packet(0x81,62,0);pump(100);
    packet(0x92,64,80);pump(100);
    CHECK(bio_note[64]==255 && cu.xroots && cfc.nroots,"notes play during the card");
    packet(0x82,64,0);pump(100);
    tap(EMU_B_GLO);web_enc(EMU_E_SELECT,-1);pump(100);
    CHECK(cu.page[SCR_GLO]==GLO_BIOTRON && !bio.switched,"leaving HOME cancels the card");
    web_enc(EMU_E_K1,12);pump(180);
    CHECK(bio_pref.mode==BIO_KEYS && !bio.switched,"GLO stops at CHORDS");
    web_enc(EMU_E_K1,-12);pump(90);
    CHECK(bio_pref.mode==BIO_ROOTS,"GLO stops at ROOTS");
    web_enc(EMU_E_K1,1);pump(90);tap(EMU_B_HOME);
    CHECK(bio_pref.mode==BIO_KEYS && !bio.switched,"return from GLO keeps the mode");
    pump(1700);
    CHECK(cfs_saved==cfs_current_hash(),"selection is saved");
    bio_pref.mode=BIO_ROOTS;cf_settings_load();
    CHECK(bio_pref.mode==BIO_KEYS,"CHORDS restored");
    for(int i=0;i<11;++i)tap(EMU_B_HOME);
    CHECK(bio_pref.mode==BIO_ROOTS && bio.switched && !cf_evq_lost,"rapid switches");
    packet(0xb1,90,81);pump(100);
    CHECK(bio_cc_seen && bio.level,"sensor active under the overlay");
    plant(0);
    CHECK(!bio.switched && !bio.level && !bio_cc_seen,"unplug cancels the overlay and sensor");
    pump(1900);sample_window(180,0);

    /* Simulate the previous extended save in the existing .s wire image.
     * No chord fields should change when it is read and saved again. */
    bio_pref.mode=BIO_ROOTS;bio_pref.style=14;bio_pref.seed=93;
    cs.arp.mode=CF_ARP_BIOTRON;
    cfs_snapshot();
    cs=cf_rec.s;
    for(unsigned i=0;i<3;i++) ((uint8_t *)&cs.chord.side[i])[1]="THR"[i];
    bio_pref.mode=BIO_KEYS;bio_pref.unlocked=0;bio_pref.seed=1;
    cfs_read_bio();
    CHECK(bio_pref.unlocked && bio_pref.mode==BIO_ROOTS && bio_pref.style==14 &&
          bio_pref.seed==93 && cs.arp.mode==CF_ARP_BIOTRON,"legacy save uses ROOTS without losing ARP");
    cfs_snapshot();
    for(unsigned i=0;i<3;i++)
        CHECK(!((uint8_t *)&cf_rec.s.chord.side[i])[1],"retired marker not written back");
    bio_pref.mute=1;
    plant(1);pump(5500);
    CHECK(bio.guide==1 && !bio.intro,"guide reopens after reconnect");
    tap(EMU_B_HOME);tap(EMU_B_HOME);pump(1750);
    CHECK(bio_pref.mode==BIO_KEYS && !bio.switched,"card times out");
    packet(0xb1,90,124);pump(50);sample_window(200,0);
    fclose(wav);
    printf("Biotron modes: %u checks, peak %u, %u failures\n",checks,peak,failed);
    return !!failed;
}
