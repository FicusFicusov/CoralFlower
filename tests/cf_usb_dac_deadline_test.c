/* SPDX-License-Identifier: GPL-3.0-only */
/* Observe the actual DMA words at the FIR's finishing clock read. Inject a
 * long first USB block, so a timestamp taken after capture crosses the
 * first DAC deadline even when the words themselves are already available. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define CF_USB_MOCK_CHECK(condition, message) assert(condition)
#include "cf_usb_mock.h"
#define FELUCCA_UAC 1
#define FELUCCA_CDC 1
#define FM1_TICKS_PER_US 1u
#include "../tools/emu/web/emu_web.c"

static void ua_service_paced(uint32_t ticks, int isr) { (void)ticks; (void)isr; }
static uint32_t elapsed, observed, unavailable;
static const int32_t sentinel = INT32_MIN;

static uint64_t cost(void)
{
    if (!observed && ua.rs_on && !ua.rs_blocks) {
        observed = 1;
        const int32_t *words = abuf + HALF_WORDS * fm1_audio_free_half();
        for (unsigned i = 0; i < 2u * CTL; i++)
            unavailable += words[i] == sentinel;
        elapsed = 3100; /* Between the first and second block's DAC deadlines. */
    }
    return elapsed;
}

int main(void)
{
    web_boot();
    web_step(1800);
    cf_usb_mock_attach(ep0buf);
    usb.up = usb.config = 1;
    usb_cdc_on = 0;
    ua_reset();
    ua_cfg_build();
    ua_rate_set(48000);
    ua_set_interface(UA_IF_CAP, 1);
    cf_usb_mock_reg_ep[2][1] &= ~1u;
    ua_service();
    assert(!ua.cap_hold && !ua.rs_blocks);
    for (unsigned i = 0; i < 2u * HALF_WORDS; i++) abuf[i] = sentinel;
    cr_dbg.lat_on = 0;
    unsigned stale = cr_dbg.stale;
    emu_model_ovh = emu_model_i0 = 0;
    emu_model_t0 = emu_sim_us;
    emu_model_milli = 259400u;
    emu_model_instr = cost;
    int16_t stereo[HALF_WORDS];
    emu_fw_audio(stereo, HALF_FRAMES);
    printf("FIR finished: pending DAC words %u, stale %u, occupied %u us\n",
           unavailable, cr_dbg.stale - stale, felucca_dbg.last_us);
    assert(observed && ua.rs_blocks == HALF_FRAMES / CTL);
    assert(!unavailable && cr_dbg.stale == stale && felucca_dbg.last_us == 3100);
    return 0;
}
