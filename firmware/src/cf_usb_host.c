/* SPDX-License-Identifier: GPL-3.0-only */
/* Main-loop USB role policy. Enumeration uses EP0 waits; it must never delay
 * musical UI events. The active receive endpoint is serviced by TIMER5. */
static uint32_t cf_uh_buttons;
#if !CR_USB_HOST
static uint8_t cf_uh_want;       /* UI preview only; no USB Host in the emulator */
#endif

static uint32_t cf_usb_host_wanted(void)
{
#if CR_USB_HOST
    return uh.want;
#else
    return cf_uh_want;
#endif
}

static void cf_usb_host_set(uint32_t want)
{
#if CR_USB_HOST
    uh.want = (uint8_t)(want != 0u);
#else
    cf_uh_want = (uint8_t)(want != 0u);
#endif
}

static uint32_t cf_usb_host_connected(void)
{
#if CR_USB_HOST
    return uh.want ? uh.run : usb.config;
#else
    return cf_uh_want ? 0u : usb.config;
#endif
}

static uint32_t cf_usb_host_events(void)
{
#if CR_USB_HOST
    return uh.events;
#else
    return 0u;
#endif
}

static int cf_usb_host_controls_pending(void)
{
#ifdef CF_EMU
    if (host_pressed || host_notes) return 1;
    for (uint32_t i = 0; i < 7u; i++)
        if (host_enc[i]) return 1;
#else
    if (fm1_in.pressed || fm1_in.released || fm1_in.notes_pressed) return 1;
    for (uint32_t i = 0; i < FM1_NENC; i++)
        if (fm1_in.enc_steps[i]) return 1;
#endif
    return 0;                      /* observe, never consume the UI's pending input */
}

static int cf_usb_host_busy(void)
{
    /* Live audio state: MIDI Start/TRS notes may arrive during an EP0 wait. */
    return !cu.booted || sqp.on || dmp.on || cfm.running || cfc.out.sounding ||
           cr_mheld[0] || cr_mheld[1] || fm1_in.notes || mi_r != mi_w ||
           cf_xq_r != cf_xq_w || cf_evq_r != cf_evq_w || cf_usb_host_controls_pending();
}

static int cf_usb_host_abort(void)
{
    return !cf_usb_host_wanted() || cf_usb_host_busy() || fm1_in.buttons != cf_uh_buttons;
}

static void cf_usb_host_task(uint32_t now)
{
#if CR_USB_HOST
    if (!uh.role) return; /* Host Off: no musical-state scan. */
    /* Off and fault cleanup never enumerate. Only discovery needs silence.
     * A new physical press cancels a wait, letting main process PLAY/HOME. */
    if ((!uh.want && uh.on) || uh.fault || !cf_usb_host_busy()) {
        cf_uh_buttons = fm1_in.buttons;
        uh_task(now);
    }
#else
    (void)now;
#endif
}

static const char *cf_usb_host_status(void)
{
    if (!cf_usb_host_wanted()) return "Computer USB";
#if CR_USB_HOST
    if (uh.run) return "Keyboard connected";
    if (cf_usb_host_busy()) return "Stop to connect";
    switch (uh.msg) {
    case UH_MSG_LOW: return "Unsupported speed";
    case UH_MSG_NOMIDI: case UH_MSG_HUB_NOMIDI: return "No MIDI input";
    case UH_MSG_NOANSWER: return "No USB response";
    case UH_MSG_LOST: return "Keyboard unplugged";
    default: return "Connect keyboard";
    }
#else
    return "Connect on FM-1";
#endif
}
