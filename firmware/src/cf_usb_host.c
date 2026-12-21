/* SPDX-License-Identifier: GPL-3.0-only */
/* Main-loop USB role policy. Discovery advances without waiting for music or
 * panel input. The active receive endpoint is serviced by TIMER5. */
#if !CR_USB_HOST
static uint8_t cf_uh_mode, cf_uh_drop_hint;  /* UI preview only; no USB Host in the emulator */
#endif

static uint32_t cf_usb_host_mode(void)
{
#if CR_USB_HOST
    return uh.mode;
#else
    return cf_uh_mode;
#endif
}

/* The picture follows the port, not Auto's next requested role. */
static uint32_t cf_usb_host_wanted(void)
{
#if CR_USB_HOST
    return uh.on;
#else
    return cf_uh_mode == CF_USB_KEYBOARD;
#endif
}

static void cf_usb_host_set(uint32_t mode)
{
    if (mode > CF_USB_COMPUTER || mode == cf_usb_host_mode()) return;
#if CR_USB_HOST
    uh.mode = (uint8_t)mode;
    uh.want = (uint8_t)(mode == CF_USB_KEYBOARD);
    if (mode == CF_USB_AUTO) {
        uh.auto_state = UH_AUTO_DEVICE;
        uh.window_len = 1500u;
        uh.device_started = usb.up;
        uh.device_wait = 0;
        usb.computer_seen = usb.frame_valid = usb.frame_tick = 0;
        usb.frame_same = 0;
        if (usb.up) { uh.window_ms = fm1_ms; uh.device_windows++; }
    }
#else
    cf_uh_mode = (uint8_t)mode;
#endif
}

static uint32_t cf_usb_host_connected(void)
{
#if CR_USB_HOST
    return uh.on ? uh.run : usb.config;
#else
    return cf_uh_mode == CF_USB_KEYBOARD ? 0u : usb.config;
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
    /* Storage idle policy also uses this observation; discovery does not. */
    return !cu.booted || sqp.on || dmp.on || cfm.running || cfc.out.sounding ||
           cr_mheld[0] || cr_mheld[1] || fm1_in.notes || mi_r != mi_w ||
           cf_xq_r != cf_xq_w || cf_evq_r != cf_evq_w || cf_usb_host_controls_pending();
}

static int cf_usb_host_abort(void)
{
#if CR_USB_HOST
    return !uh.want;
#else
    return !cf_usb_host_wanted();
#endif
}

static void cf_usb_host_task(uint32_t now)
{
#if CR_USB_HOST
    if (uh.drop_hint && (usb.config || uh.mode == CF_USB_COMPUTER ||
                         (uint32_t)(now - uh.drop_ms) >= 8000u)) uh.drop_hint = 0;
    if (!usb.detached && uh.mode == CF_USB_AUTO) {
        if (!uh.backoff) uh.backoff = 3u;
        if (uh.on) {
            if (uh_host_window_done(now)) {
                uh.want = 0;
                uh.auto_state = UH_AUTO_DEVICE;
                uh.window_len = 1500u;
                uh.device_started = uh.device_wait = 0;
            }
        } else if (!uh.want) {
            if (usb.computer_seen || usb.config) {
                if (uh.auto_state != UH_AUTO_COMPUTER) {
                    uh.computers++;
                    if (uh.computer_before) {
                        uh.backoff = (uint16_t)(uh.backoff < 300u ? uh.backoff * 2u : 600u);
                    }
                    uh.computer_before = 1;
                    uh.auto_state = UH_AUTO_COMPUTER;
                }
            }
            if (!uh_device_busy(now)) {
                if (uh.auto_state == UH_AUTO_COMPUTER) {
                    if (uh_computer_quiet(now))
                        uh.want = 1;
                } else if (uh.device_started && (uint32_t)(now - uh.window_ms) >= uh.window_len) {
                    uh.want = 1;
                }
            }
        }
    }
    /* Manual choices and Auto share the existing port ownership handoff. */
    uh_task(now);
#else
    (void)now;
#endif
}

static const char *cf_usb_host_alert(void)
{
#if CR_USB_HOST
    int dropped = uh.drop_hint;
#else
    int dropped = cf_uh_drop_hint;
#endif
    return dropped && cf_usb_host_mode() != CF_USB_COMPUTER && !cf_usb_host_connected() ? "USB link lost" : 0;
}

static const char *cf_usb_host_status(void)
{
    const char *alert = cf_usb_host_alert();
    if (alert) return alert;
    if (cf_usb_host_mode() == CF_USB_COMPUTER) return "Computer USB";
#if CR_USB_HOST
    if (!uh.on) return usb.config ? "Computer connected" : "Looking for keyboard";
    if (uh.run) return cf_bio_link ? "Biotron connected" : "Keyboard connected";
    switch (uh.msg) {
    case UH_MSG_LOW: return "Unsupported speed";
    case UH_MSG_NOMIDI: case UH_MSG_HUB_NOMIDI: return "No MIDI input";
    case UH_MSG_NOANSWER: return "No USB response";
    case UH_MSG_LOST: return uh.mode == CF_USB_AUTO ? "Looking for keyboard" : "Keyboard unplugged";
    default: return uh.mode == CF_USB_AUTO ? "Looking for keyboard" : "Connect keyboard";
    }
#else
    if (cf_uh_mode == CF_USB_AUTO) return usb.config ? "Computer connected" : "Looking for keyboard";
    return "Connect on FM-1";
#endif
}
