/* SPDX-License-Identifier: GPL-3.0-only */
/* Compare the actual 48 kHz USB packets against a serial render in a fresh
 * process. Delaying the host worker until its join exercises the lifetime of
 * its input after the remaining effects and DAC publication. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int submit(void (*fn)(uint32_t), uint32_t frames);
static int finish(void);
#define CR_C1_HOST_RUN submit
#define CR_C1_HOST_WAIT finish
#define CF_USB_MOCK_CHECK(c, m) assert(c)
#include "cf_usb_mock.h"
#define FELUCCA_UAC 1
#define FELUCCA_CDC 1
#define FM1_TICKS_PER_US 1u
#include "../tools/emu/web/emu_web.c"

enum test_mode { REFERENCE, NORMAL, REFUSED, PARTIAL_SNAPSHOT, PARTIAL_WRITE };
static enum test_mode mode;
static void (*pending_job)(uint32_t);
static uint32_t job_frames, tank_posts, completed, refused, injected;
static int recording;

/* The host endpoint is polled at the simulated USB start of frame. */
static void ua_service_paced(uint32_t ticks, int isr) { (void)ticks; (void)isr; }

static int submit(void (*fn)(uint32_t), uint32_t n)
{
    assert(!pending_job);
    if (fn == cf_reverb_job && recording) {
        tank_posts++;
        if (mode == REFUSED) {
            refused++;
            return 0;
        }
    }
    pending_job = fn;
    job_frames = n;
    return 1;
}

static int finish(void)
{
    void (*fn)(uint32_t) = pending_job;
    uint32_t n = job_frames;
    assert(fn);
    pending_job = NULL;
    if (fn == cf_reverb_job && recording) {
        /* Give the tank live audio and a completed previous checkpoint. */
        if (tank_posts == 1000 && (mode == PARTIAL_SNAPSHOT || mode == PARTIAL_WRITE)) {
            assert(!cv_job.saved && n == CTL / 2u);
            if (mode == PARTIAL_SNAPSHOT) {
                memcpy(cf_part_mix.reverb.before, &cv, sizeof cv / 2);
            } else {
                cv_checkpoint(n);
                assert(cv_job.saved);
                cv_advance(cf_part_mix.reverb.input, n / 2u, cf_part_mix.reverb.decay);
            }
            injected++;
            return -2;
        }
        completed++;
    }
    fn(n);
    return 0;
}

int main(int argc, char **argv)
{
    static const char *const names[] = {"reference", "normal", "refused", "partial-snapshot", "partial-write"};
    if (argc != 3) return 2;
    unsigned choice = 0;
    while (choice < NELEM(names) && strcmp(argv[1], names[choice])) choice++;
    if (choice == NELEM(names)) return 2;
    mode = (enum test_mode)choice;
    cr_c1_off = mode == REFERENCE;
    web_boot();
    web_step(1800);
    while (web_avail() >= 128) web_render(128);
    cs.fx.on = 1u << CFX_REVERB;
    cs.fx.v[CFX_REVERB][0] = 1;   /* Hall runs the short input rings near their full length. */
    cs.fx.v[CFX_REVERB][1] = 75;
    cs.fx.v[CFX_REVERB][2] = 90;
    cf_fx_apply(&cs.fx);
    cf_usb_mock_attach(ep0buf);
    usb.up = usb.config = 1;
    ua_reset();
    ua_cfg_build();
    ua_rate_set(48000);
    ua_set_interface(UA_IF_CAP, 1);

    FILE *reference = fopen(argv[2], mode == REFERENCE ? "wb" : "rb");
    assert(reference);
    unsigned stream_bytes = 0, signal_bytes = 0;
    uint8_t expected[UA_EP_MAXP];
    recording = 1;
    for (unsigned ms = 0; ms < 2400; ms++) {
        unsigned note = 48u + ms / 220u % 8u;
        if (ms % 220u == 0) trk_note_on(&trk[0], note, 110);
        if (ms % 220u == 150) trk_note_off(&trk[0], note);
        web_step(1);
        while (web_avail() >= 128) web_render(128);
        assert(!pending_job && !cv_job.pending && !cv_job.can_defer);
        assert(cf_usb_mock_reg_ep[2][1] & 1u);
        unsigned bytes = cf_usb_mock_dma_size[2];
        assert(bytes && bytes <= sizeof expected);
        const uint8_t *packet = cf_usb_mock_dma_capture;
        if (mode == REFERENCE) {
            assert(fwrite(packet, 1, bytes, reference) == bytes);
        } else {
            assert(fread(expected, 1, bytes, reference) == bytes);
        }
        for (unsigned i = 0; i < bytes; i++) {
            signal_bytes += packet[i] != 0;
            if (mode != REFERENCE && packet[i] != expected[i]) {
                fprintf(stderr, "%s USB frame %u differs (expected %02x, got %02x)\n",
                        names[mode], (stream_bytes + i) / 4u, expected[i], packet[i]);
                return 1;
            }
        }
        stream_bytes += bytes;
        unsigned frame = web_ms() & 2047u;
        cf_usb_mock_reg_global[S_FRAME1] = frame & 255u;
        cf_usb_mock_reg_global[S_FRAME2] = frame >> 8;
        cf_usb_mock_reg_ep[2][1] &= ~1u;
        ua_service();
    }
    if (mode != REFERENCE) assert(fgetc(reference) == EOF && !ferror(reference));
    assert(!fclose(reference));
    assert(signal_bytes > 1000 && !ua.cap_overruns && !ua.cap_underruns);
    assert(tank_posts == completed + refused + injected);
    if (mode == REFERENCE) assert(tank_posts == 0);
    if (mode == NORMAL) assert(completed >= 1000);
    if (mode == REFUSED) assert(refused >= 1000);
    if (mode == PARTIAL_SNAPSHOT || mode == PARTIAL_WRITE)
        assert(injected == 1 && completed == 999 && cr_dbg.c1 == C1_GAVE_UP);
    printf("%s USB bytes=%u jobs=%u refused=%u faults=%u\n",
           names[mode], stream_bytes, completed, refused, injected);
    return 0;
}
