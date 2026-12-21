/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) 2026 Kerem Kilic (Ellic Studio)
 * Retains USB host enumeration and input contributed by recursivefieldinstruments (2026). */
/* Receive-only USB MIDI Host on USB0, from ChoralRoot v0.31 (bc459c2), itself
 * adapted from Melodee 3fe570d. CoralFlower changes: no musical MIDI OUT,
 * strict IN selection, immediate loss notification, background discovery.
 *
 * uh_task(now) advances one discovery state or EP0 stage in the main loop.
 * All USB waits have deadlines; music and panel input never cancel discovery.
 * Host Off and fault cleanup stop the PHY before any new enumeration.
 *
 * While uh.run, TIMER5 alone calls uh_poll() at 2 kHz. usb.up stays zero in
 * Host mode, so the device/UAC paths never enter the SIE. Before main changes
 * registers it clears both ownership gates; run is published only after the
 * last endpoint write. Do not hold usb_sie_owner across discovery waits: that
 * would also block the existing TIMER5 UART service.
 *
 * One full-speed MIDI1 controller directly or below up to two hub levels,
 * 15 ports per hub. No VBUS supply, low-speed, MIDI2 or SysEx/OTA input.
 * Control SETUP/status OUT transfers are required USB protocol, not MIDI OUT.
 * Register sequences remain those of the donor/AC79 SDK; models are not a
 * physical keyboard compatibility test. */
#if CR_USB_HOST
#include "usb_host_desc.h"
#include "cf_usb_host.h"
#include "cf_bio_link.h"
enum { UH_AUTO_DEVICE, UH_AUTO_HOST, UH_AUTO_COMPUTER };
#ifndef UH_ABORT
#define UH_ABORT() (!uh.want)
#endif
#ifndef UH_POOL
#define UH_POOL __attribute__((section(".pool")))
#endif

enum { S_DEVCTL = 15, S_TXTYPE = 24, S_TXINTERVAL = 25, S_RXTYPE = 26, S_RXINTERVAL = 27 };
/* Events for main.c to tell the user (main.c UH_TEXT holds their words). ON / OFF are the header's HOST tag only.
 * MIDI / LOST: a device started or stopped; the others say why a search found no MIDI (uh_result picks one). */
enum { UH_MSG_NONE, UH_MSG_ON, UH_MSG_OFF, UH_MSG_MIDI, UH_MSG_NOMIDI, UH_MSG_LOW, UH_MSG_LOST, UH_MSG_NOLINE,
       UH_MSG_NOANSWER, UH_MSG_HUB_EMPTY, UH_MSG_HUB_NOMIDI };
#define UH_FIRST_ADDR 1u
#define UH_MAX_ERRORS 16u
#define UH_HUB_LEVELS 2u                                /* the hub on the port, and one hub on its ports */
#define UH_HUB_PORTS 15u                                 /* ports used per hub */
#define UH_ROOT_TRIES 5u                                /* resets of a device that does not answer at all */
#define UH_LINE_MS 20u
#define UH_PRESENT_SAMPLES (1u + 100u / UH_LINE_MS)      /* five complete intervals, not five samples */
#define UH_FIRST_RECOVERY_MS 20u                        /* USB 2.0 reset recovery >= 10 ms */
#define UH_NORMAL_RECOVERY_MS 100u
#define UH_HOST_WINDOW_MS 3000u
#define UH_REPLUG_MS 500u
#define UH_PORT_TRIES 4u                                /* later rounds for hub ports whose device did not enumerate */
#define UH_PORT_RETRY_MS 1000u
#define UH_NOLINE_MS 3000u                              /* nothing on the line this long after HOST: said once */

static uint8_t uh_rx[64 + 4] UH_POOL __attribute__((aligned(4)));
typedef struct {
    uint8_t addr, mps, ports;                           /* addr 0: no hub at this level */
    uint8_t port;                                       /* level 1: the level-0 port it is on */
    uint16_t retry;                                    /* bit p: this port did not finish enumerating */
    uint8_t scan, mode;                                 /* resumable traversal, including a child hub */
} uh_hub_t;

static struct {
    union {
        struct {
            uint8_t want;                               /* requested role (main loop) */
            uint8_t on;                                 /* the port is a host */
        };
        uint16_t role;                                 /* zero exactly when !on && !want; one idle gate */
    };
    volatile uint8_t run;                               /* TIMER5 owns the active MIDI endpoints */
    volatile uint8_t fault;                             /* TIMER5 -> main loop: reset the bus and look again */
    uint8_t seen, dev, tried;
    uint8_t answered;                                   /* the device on the port answered its first request */
    uh_hub_t hub[UH_HUB_LEVELS];
    uint8_t hub_poll_level, hub_poll_port;
    uint8_t port_rounds;                                /* retry rounds done since the last hub scan or port change */
    uint8_t low;                                        /* an unsupported speed was skipped on a hub port */
    uint8_t stage;                                      /* the step the last probe stopped at (uh_dg letters) */
    uint8_t line_said, dg_n;
    uint8_t dg_fail, dg_nomidi;                         /* the search met a device that did not answer / was not MIDI */
    uint8_t dg_cls[3];                                  /* the last device's bDeviceClass, first interface class / subclass */
    char dg[64];                                        /* what the last search saw, in letters (uh_dg): tests, bench */
    uint8_t in_ep, in_mps, line_idle;
    uint8_t restart;
    uint8_t state, xstate, io_error;
    uint8_t depth, level, addr, mps, cls, cfg, root_try;
    uint8_t clear_bit, after_clear, poll_only, port_changed;
    uint16_t status, changes, good;
    uint16_t xlen, xgot;
    uint8_t xmps, xwalk, xin;
    int16_t xr;
    uint8_t buf[18], product, bio;                                    /* small descriptor / port status, never a config buffer */
    uh_midi_t midi;
    uh_desc_t walk;
    uint32_t deadline, xdeadline, reset_deadline;
    uint32_t searches, answers, lows, timeouts, hubs;
    uint32_t device_windows, host_windows, computers;
    uint32_t window_ms;
    uint16_t window_len, backoff;
    uint8_t mode, auto_state, device_started, computer_before, device_wait;
    uint8_t session_line;
    uint8_t root_progress;                              /* 0 idle, 1 resetting, 2..7 descriptor read count + 1 */
    uint8_t drop_hint;
    uint32_t rise_ms, quiet_ms, drop_ms;
    volatile uint8_t line_lost;                         /* debounced root session, including discovery */
    uint8_t ever_line, ever_midi, last_msg, hub_ports[2];
    char ports_seen[2][UH_HUB_PORTS], previous[64];
    uint8_t msg;                                        /* one UH_MSG_* for main.c to show */
    volatile uint8_t errors;
    uint32_t t_ms, retry_ms;
    uint32_t hub_poll_ms, port_retry_ms, line_ms;
    volatile uint32_t pkts, events;
} uh UH_POOL;

/* ------------------------------------------------ main loop: control --- */
enum {
    UH_IDLE, UH_UP_RESET, UH_UP_ATTACH, UH_ROOT_RESET, UH_ROOT_RECOVER,
    UH_PROBE_D8, UH_PROBE_ADDRESS, UH_PROBE_SETTLE, UH_PROBE_C9,
    UH_PROBE_WALK, UH_PROBE_CFG, UH_PROBE_ALT, UH_BIO_DEV, UH_BIO_LANG, UH_BIO_NAME, UH_HUB_DESC,
    UH_HUB_POWER, UH_HUB_GOOD, UH_SCAN, UH_PORT_STATUS, UH_PORT_CLEAR,
    UH_PORT_DEBOUNCE, UH_PORT_RESET, UH_PORT_RESET_WAIT, UH_PORT_RECOVER,
    UH_PORT_FINISH, UH_SEARCH_FINISH, UH_START_EP
};
enum { UH_SCAN_ALL, UH_SCAN_RETRY, UH_SCAN_PLUG };
enum { UH_X_IDLE, UH_X_SETUP, UH_X_DATA, UH_X_STATUS, UH_X_DONE };
enum { UH_SETUP_NO_REPLY = -4 };

static int uh_due(uint32_t now, uint32_t deadline) { return (int32_t)(now - deadline) >= 0; }

/* At most one failed register wait per main-loop call. A dead SIE cannot
 * multiply its bounded hardware timeout by every register in a sequence. */
static void uh_wr(uint32_t r, uint32_t v)
{
    if (uh.io_error) return;
    if (!fm1_usb_sie_on()) { uh.io_error = 1; return; }
    sie_wr(r, v);
    if (usb.timeouts) uh.io_error = 1;
}
static uint32_t uh_rd(uint32_t r)
{
    uint32_t v;
    if (uh.io_error) return 0;
    if (!fm1_usb_sie_on()) { uh.io_error = 1; return 0; }
    v = sie_rd(r);
    if (usb.timeouts) uh.io_error = 1;
    return v;
}

/* A request only launches SETUP. Each later call handles one EP0 stage or
 * packet. The existing DMA buffer belongs to EP0 until this request ends. */
static void uh_ctl(uint8_t addr, uint8_t rt, uint8_t rq, uint16_t val,
                   uint16_t idx, uint16_t len, uint8_t mps, uint8_t walk)
{
    uh.xlen = len; uh.xgot = 0; uh.xmps = mps;
    uh.xwalk = walk; uh.xin = (uint8_t)(rt & 0x80u);
    uh.xr = 0;
    uh_wr(S_FADDR, addr);
    uh_wr(S_INDEX, 0);
    ep0buf[0] = rt; ep0buf[1] = rq;
    ep0buf[2] = (uint8_t)val; ep0buf[3] = (uint8_t)(val >> 8);
    ep0buf[4] = (uint8_t)idx; ep0buf[5] = (uint8_t)(idx >> 8);
    ep0buf[6] = (uint8_t)len; ep0buf[7] = (uint8_t)(len >> 8);
    fm1_usb_ep0_send(ep0buf, 8);
    uh_wr(S_CSR0, 0x0Au);
    uh.xstate = UH_X_SETUP;
    uh.xdeadline = fm1_ms + 500u;
}

static void uh_xend(int r)
{
    uh.xr = (int16_t)r;
    uh.xstate = UH_X_DONE;
}
static void uh_xstatus(void)
{
    uh_wr(S_CSR0, uh.xlen && uh.xin ? 0x42u : 0x60u);
    uh.xstate = UH_X_STATUS;
    uh.xdeadline = fm1_ms + 500u;
}
static void uh_xstep(uint32_t now)
{
    uint32_t v = uh_rd(S_CSR0), n, k;
    int ready = uh.xstate == UH_X_DATA || (uh.xstate == UH_X_STATUS && !(uh.xlen && uh.xin));
    if (uh.io_error) return;
    if (v & 0x14u) {
        if (v & 0x10u) uh.timeouts++;
        uh_wr(S_CSR0, 0);
        uh_xend(v & 4u ? -2 : (uh.xstate == UH_X_SETUP ? UH_SETUP_NO_REPLY : -1));
        return;
    }
    if (ready ? !(v & 1u) : (v & 2u)) {
        if (uh_due(now, uh.xdeadline)) {
            uh.timeouts++;
            uh_wr(S_CSR0, 0);
            uh_xend(-3);
        }
        return;
    }
    if (uh.xstate == UH_X_SETUP) {
        if (uh.xlen && uh.xin) {
            uh_wr(S_CSR0, 0x20u);
            uh.xstate = UH_X_DATA;
            uh.xdeadline = now + 500u;
        } else uh_xstatus();
    } else if (uh.xstate == UH_X_DATA) {
        n = uh_rd(S_COUNT0);
        if (n > uh.xmps || n > 64u) { uh_xend(-1); return; }
        fm1_usb_rx_sync();
        k = n > (uint32_t)(uh.xlen - uh.xgot) ? uh.xlen - uh.xgot : n;
        if (uh.xwalk) uh_desc_feed(&uh.walk, ep0buf, k);
        else if ((uint32_t)uh.xgot + k <= sizeof uh.buf) memcpy(uh.buf + uh.xgot, ep0buf, k);
        else { uh_xend(-1); return; }
        uh.xgot += (uint16_t)k;
        uh_wr(S_CSR0, 0);
        if (n < uh.xmps || uh.xgot == uh.xlen || (uh.xwalk && uh.walk.done)) uh_xstatus();
        else {
            uh_wr(S_CSR0, 0x20u);
            uh.xdeadline = now + 500u;
        }
    } else {
        if (ready) uh_wr(S_CSR0, 0);
        /* Only the small header length matters to the enumeration caller. */
        uh_xend(uh.xgot > 32767u ? 32767 : (int)uh.xgot);
    }
}

static void uh_dg(char c)
{
    if (uh.dg_n < sizeof uh.dg - 1u) {
        uh.dg[uh.dg_n++] = c;
        uh.dg[uh.dg_n] = 0;
    }
}
static void uh_dg_s(const char *s) { while (*s) uh_dg(*s++); }
static void uh_dg_clear(void)
{
    uh.dg_n = uh.dg_fail = uh.dg_nomidi = 0;
    memset(uh.dg, 0, sizeof uh.dg);
}
static void uh_search(void)
{
    memcpy(uh.previous, uh.dg, sizeof uh.dg);
    uh_dg_clear();
    uh.searches++;
    uh.low = 0;
}
static void uh_message(uint8_t msg)
{
    uh.msg = msg;
    if (msg != UH_MSG_ON && msg != UH_MSG_OFF) uh.last_msg = msg;
}

/* A brief attachment can end before UH_SEARCH_FINISH writes anything.
 * Record what we measured; a missing pull-up cannot prove a loss of power.
 * Stop the timer at the first quiet sample, before removal debounce. */
static void uh_early_drop(uint32_t now)
{
    uint32_t elapsed = uh.quiet_ms - uh.rise_ms;
    if (uh.root_progress == 1u) uh_dg_s("DROP PRE ");
    else {
        uh_dg_s("DROP D");
        uh_dg((char)('0' + uh.root_progress - 1u));
        uh_dg(' ');
    }
    if (elapsed > 9999u) { uh_dg('>'); elapsed = 9999u; }
    if (elapsed >= 1000u) uh_dg((char)('0' + elapsed / 1000u));
    if (elapsed >= 100u) uh_dg((char)('0' + elapsed / 100u % 10u));
    if (elapsed >= 10u) uh_dg((char)('0' + elapsed / 10u % 10u));
    uh_dg((char)('0' + elapsed % 10u)); uh_dg_s("ms");
    uh.root_progress = 0;
    uh.drop_hint = 1; uh.drop_ms = now;
    /* No device was identified. Listen for a returning pull-up. A drop at
     * the boundary can extend this window, never by more than 500 ms total. */
    uh.line_lost = uh.session_line = 0;
    if (uh.mode == CF_USB_AUTO) {
        uint32_t used = now - uh.window_ms;
        if (used > UH_HOST_WINDOW_MS) used = UH_HOST_WINDOW_MS;
        if (used + UH_REPLUG_MS > uh.window_len) uh.window_len = (uint16_t)(used + UH_REPLUG_MS);
    }
}


/* One device's or port's outcome: its letter in uh.dg, and whether it failed to answer or was simply not MIDI,
 * which is what uh_result tells the user. */
static void uh_note(char c)
{
    uh_dg(c);
    if (c == 'N')
        uh.dg_nomidi = 1;
    else if (c != '-' && c != 'L' && c != 'U' && c != 'H' && c != 'K')
        uh.dg_fail = 1;                                 /* D A C W S Q R E X: it did not finish answering */
}

/* The search that found no MIDI, as one plain message. Most useful first: a device that does not answer can be
 * replugged; a low-speed one cannot be used at all; then what the hub (if any) had on it. */
static uint8_t uh_result(void)
{
    if (uh.dg_fail)
        return UH_MSG_NOANSWER;
    if (uh.low)
        return UH_MSG_LOW;
    if (uh.hub[0].addr)
        return uh.dg_nomidi ? UH_MSG_HUB_NOMIDI : UH_MSG_HUB_EMPTY;
    return UH_MSG_NOMIDI;
}



/* Addresses 2..16 and 17..31 never collide with a hub or another level. */
static uint8_t uh_port_addr(uint8_t level, uint8_t p)
{
    return (uint8_t)(UH_FIRST_ADDR + level * UH_HUB_PORTS + p);
}

static void uh_start_ep(const uh_midi_t *m)
{
    uh_wr(S_FADDR, uh.dev);
    uh_wr(S_INDEX, 1);
    uh.in_ep = m->in_ep;
    uh.in_mps = (uint8_t)m->in_mps;
    uh.line_idle = 0;
    fm1_usb_ep_rxbuf(1, uh_rx);
    uh_wr(S_RXMAXP, 0xFF);
    uh_wr(S_RXCSR1, 0x90);                             /* clear data toggle, flush */
    uh_wr(S_RXCSR2, 0);
    uh_wr(S_RXTYPE, (uint32_t)(m->in_type << 4 | m->in_ep));
    uh_wr(S_RXINTERVAL, m->in_type == 3u ? m->in_interval : 0u);
    uh_wr(S_RXCSR1, 0x20u);                            /* ReqPkt */
    fm1_usb_ep_enable(1u << 1);
    uh.errors = 0;
    uh.fault = 0;
    RING_PUBLISH();
    if (!uh.io_error) {
        if (uh.bio) {
            cf_bio_received = 0;
            cf_bio_stats.start = cf_bio_stats.end = cf_bio_stats.last_note = fm1_ms;
            cf_bio_stats.notes = cf_bio_stats.controls = 0;
            cf_bio_stats.roots = cf_bio_stats.attacks = 0;
            cf_bio_stats.guide = 0;
            cf_bio_session++;
        }
        cf_bio_link = uh.bio;
        uh.run = 1;
    }                                        /* last: TIMER5 may now use these registers */
}

/* Stop the ISR before main changes the SIE. The audio ISR releases only USB
 * source notes and stale USB input, preserving local, sequencer and TRS notes. */
static void uh_stop_input(void)
{
    uh.run = 0;
    if (cf_bio_link) cf_bio_stats.end = fm1_ms;
    cf_bio_link = 0;
    RING_PUBLISH();
}
static void uh_session_end(void)
{
    uh_stop_input();
    mo_r = mo_w;                                       /* no old device output after Host Off */
    if (uh.on)
        usb_midi_lost = 1;
}

static void uh_host_down(void)
{
    uh_wr(S_DEVCTL, 0);
    uh_wr(S_INDEX, 1);
    uh_wr(S_TXTYPE, 0);
    uh_wr(S_TXINTERVAL, 0);
    uh_wr(S_RXTYPE, 0);
    uh_wr(S_RXINTERVAL, 0);
    uh_wr(S_TXCSR2, 0);
    uh_wr(S_RXCSR1, 0x10u);                            /* (flush: no packet of the device's left in the FIFO) */
    uh_wr(S_INDEX, 0);
    uh_wr(S_FADDR, 0);
    uh_wr(S_POWER, 0);
}



static void uh_delay(uint8_t state, uint32_t ms)
{
    uh.deadline = fm1_ms + ms;
    uh.state = state;
}
static void uh_up(void)
{
    usb.timeouts = 0;
    fm1_usb_reset();
    uh.xstate = UH_X_IDLE;
    uh.seen = uh.line_idle = uh.root_progress = 0;
    /* Only Auto can pin the role across an endpoint fault. A new probe
     * always needs a full debounce, independent of that role lock. */
    if (uh.mode == CF_USB_KEYBOARD) uh.session_line = uh.line_lost = 0;
    memset(uh.hub, 0, sizeof uh.hub);
    uh_delay(UH_UP_RESET, 25);
}
static void uh_probe(uint8_t depth, uint8_t addr)
{
    uh.bio = 0; uh.depth = depth; uh.addr = addr; uh.stage = 'D';
    uh_ctl(0, 0x80, 6, 0x0100, 0, 8, 8, 0);
    uh.state = UH_PROBE_D8;
}
static void uh_probe_done(char stage)
{
    uh.stage = (uint8_t)stage;
    uh.state = uh.depth ? UH_PORT_FINISH : UH_SEARCH_FINISH;
}
static void uh_status(uint8_t after)
{
    uh_hub_t *h = &uh.hub[uh.level];
    uh_ctl(h->addr, 0xA3, 0, 0, h->scan, 4, h->mps, 0);
    uh.after_clear = after;
    uh.state = UH_PORT_STATUS;
}
static void uh_hub_poll_next(void)
{
    uint8_t l = uh.hub_poll_level;
    if (uh.hub[l].addr && uh.hub_poll_port < uh.hub[l].ports) uh.hub_poll_port++;
    else {
        uh.hub_poll_level = !l && uh.hub[1].addr ? 1u : 0u;
        uh.hub_poll_port = 1;
    }
}
static int uh_hub_retry_due(uint32_t now)
{
    return (uh.hub[0].retry || uh.hub[1].retry) && uh.port_rounds < UH_PORT_TRIES &&
           (uint32_t)(now - uh.port_retry_ms) >= UH_PORT_RETRY_MS;
}
static void uh_port_done(char c)
{
    uh_hub_t *h = &uh.hub[uh.level];
    uh_note(c);
    if (h->scan && h->scan <= UH_HUB_PORTS) uh.ports_seen[uh.level][h->scan - 1u] = c;
    if (c != '-' && c != 'L' && c != 'U' && c != 'N' && c != 'H' && c != 'K')
        h->retry |= (uint16_t)(1u << h->scan);
    if (c == 'K') {
        if (uh.level) {
            uh_dg(')');
            uh.ports_seen[0][uh.hub[1].port - 1u] = 'H';
        }
        uh.state = UH_START_EP;
    } else if (h->mode == UH_SCAN_PLUG) {
        uh.port_rounds = 0; uh.port_retry_ms = fm1_ms;
        uh.state = UH_SEARCH_FINISH;
    } else { h->scan++; uh.state = UH_SCAN; }
}
static void uh_port_check(void)
{
    uh_hub_t *h = &uh.hub[uh.level];
    h->retry &= (uint16_t)~(1u << h->scan);
    if (!(uh.status & 1u)) { uh_port_done('-'); return; }
    if (uh.status & 0x0600u) {
        uh.low = 1;
        if (uh.status & 0x0200u) uh.lows++;
        uh_port_done(uh.status & 0x0200u ? 'L' : 'U'); return;
    }
    if ((uh.status & 8u) || !(uh.status & 0x100u)) { uh_port_done('E'); return; }
    if (!uh.level && uh.hub[1].addr && uh.hub[1].port == h->scan) uh.hub[1].addr = 0;
    uh_ctl(h->addr, 0x23, 3, 4, h->scan, 0, h->mps, 0);
    uh.state = UH_PORT_RESET;
}

/* One enumeration state. No loops over devices or waiting on the clock. */
static void uh_discover(uint32_t now)
{
    uh_hub_t *h = &uh.hub[uh.level];
    uint32_t total;
    int r = uh.xr;
    switch (uh.state) {
    case UH_UP_RESET:
        if (!uh_due(now, uh.deadline)) return;
        fm1_usb_host_attach(ep0buf);
        uh_delay(UH_UP_ATTACH, 25);
        break;
    case UH_UP_ATTACH:
        if (!uh_due(now, uh.deadline)) return;
        uh_wr(S_INTRUSBE, 0); uh_wr(S_INTRTX1E, 0); uh_wr(S_INTRTX2E, 0);
        uh_wr(S_INTRRX1E, 0); uh_wr(S_INTRRX2E, 0);
        fm1_usb_ep_enable(0x1Fu);
        uh_wr(S_FADDR, 0); uh_wr(S_DEVCTL, 3);
        uh.state = UH_IDLE; uh.restart = 0;
        break;
    case UH_ROOT_RESET:
        if (!uh_due(now, uh.deadline)) return;
        uh_wr(S_POWER, 0);
        uh_delay(UH_ROOT_RECOVER, uh.root_try ? (UH_NORMAL_RECOVERY_MS << uh.root_try) : UH_FIRST_RECOVERY_MS);
        break;
    case UH_ROOT_RECOVER:
        if (!uh_due(now, uh.deadline) || uh.line_idle || !fm1_usb_line()) return;
        uh.root_progress++;
        uh.answered = 0;
        uh_probe(0, UH_FIRST_ADDR);
        break;
    case UH_PROBE_D8:
        /* A fast unanswered SETUP must not cost a slowly waking hub
         * another reset. Keep its original 100 ms opportunity as well.
         * deadline is the recovery deadline, xdeadline belongs to EP0. */
        if (r == UH_SETUP_NO_REPLY && !uh.depth && uh.root_progress == 2u &&
            !uh_due(now, uh.deadline + (UH_NORMAL_RECOVERY_MS - UH_FIRST_RECOVERY_MS))) {
            uh.deadline += UH_NORMAL_RECOVERY_MS - UH_FIRST_RECOVERY_MS;
            uh.state = UH_ROOT_RECOVER;
            break;
        }
        if (r < 8 || uh.buf[0] != 18u || uh.buf[1] != 1u ||
            (uh.buf[7] != 8u && uh.buf[7] != 16u && uh.buf[7] != 32u && uh.buf[7] != 64u)) {
            uh_probe_done('D'); break;
        }
        uh.answers++;
        if (!uh.depth) { uh.answered = 1; uh.root_progress = uh.drop_hint = 0; }
        uh.mps = uh.buf[7]; uh.cls = uh.buf[4];
        uh.dg_cls[0] = uh.cls; uh.dg_cls[1] = uh.dg_cls[2] = 0;
        uh.stage = 'A';
        uh_ctl(0, 0, 5, uh.addr, 0, 0, uh.mps, 0);
        uh.state = UH_PROBE_ADDRESS;
        break;
    case UH_PROBE_ADDRESS:
        if (r < 0) { uh_probe_done('A'); break; }
        uh_delay(UH_PROBE_SETTLE, 10);
        break;
    case UH_PROBE_SETTLE:
        if (!uh_due(now, uh.deadline)) return;
        uh.stage = 'C';
        uh_ctl(uh.addr, 0x80, 6, 0x0200, 0, 9, uh.mps, 0);
        uh.state = UH_PROBE_C9;
        break;
    case UH_PROBE_C9:
        total = (uint32_t)(uh.buf[2] | uh.buf[3] << 8);
        if (r < 9 || uh.buf[0] != 9u || uh.buf[1] != 2u || !uh.buf[5] || total < 9u) {
            uh_probe_done('C'); break;
        }
        uh.cfg = uh.buf[5];
        uh_desc_start(&uh.walk, &uh.midi);
        uh.stage = 'W';
        if (total == 9u) uh_desc_feed(&uh.walk, uh.buf, 9);
        else uh_ctl(uh.addr, 0x80, 6, 0x0200, 0, (uint16_t)total, uh.mps, 1);
        uh.state = UH_PROBE_WALK;
        break;
    case UH_PROBE_WALK:
        if (r < 9 || uh.walk.invalid || !uh.walk.done) { uh_probe_done('W'); break; }
        uh.dg_cls[1] = uh.walk.if_cls; uh.dg_cls[2] = uh.walk.if_sub;
        if (uh.cls == 9u || uh.walk.hub) {
            if (uh.depth >= UH_HUB_LEVELS || (uh.depth == 1u && uh.hub[1].addr &&
                uh.hub[1].port != uh.hub[0].scan)) { uh_probe_done('N'); break; }
            uh.midi.found = 0;
        } else if (!uh.midi.found) { uh_probe_done('N'); break; }
        uh.stage = 'S';
        uh_ctl(uh.addr, 0, 9, uh.cfg, 0, 0, uh.mps, 0);
        uh.state = UH_PROBE_CFG;
        break;
    case UH_PROBE_CFG:
        if (r < 0) { uh_probe_done('S'); break; }
        if (uh.cls == 9u || uh.walk.hub) {
            uh_ctl(uh.addr, 0xA0, 6, 0x2900, 0, 7, uh.mps, 0);
            uh.state = UH_HUB_DESC;
        } else if (uh.midi.alt) {
            uh_ctl(uh.addr, 1, 11, uh.midi.alt, uh.midi.iface, 0, uh.mps, 0);
            uh.state = UH_PROBE_ALT;
        } else goto midi_ready;
        break;
    case UH_PROBE_ALT:
        if (r < 0) { uh_probe_done('S'); break; }
    midi_ready:
        uh.dev = uh.addr;
        /* TinyUSB's VID/PID is shared. Confirm the product string too.
         * Failure of optional identification keeps ordinary MIDI usable. */
        uh_ctl(uh.addr, 0x80, 6, 0x0100, 0, 18, uh.mps, 0);
        uh.state = UH_BIO_DEV;
        break;
    case UH_BIO_DEV:
        if (r != 18 || uh.buf[0] != 18 || uh.buf[1] != 1 ||
            uh.buf[8] != 0xfe || uh.buf[9] != 0xca || uh.buf[10] != 0x11 ||
            uh.buf[11] != 0x30 || !uh.buf[15]) { uh_probe_done('K'); break; }
        uh.product = uh.buf[15];
        uh_ctl(uh.addr, 0x80, 6, 0x0300, 0, 4, uh.mps, 0);
        uh.state = UH_BIO_LANG;
        break;
    case UH_BIO_LANG:
        uh_ctl(uh.addr, 0x80, 6, 0x0300 | uh.product,
               r == 4 && uh.buf[1] == 3 ? (uint16_t)(uh.buf[2] | uh.buf[3] << 8) : 0x0409,
               16, uh.mps, 0);
        uh.state = UH_BIO_NAME;
        break;
    case UH_BIO_NAME:
        if (r == 16 && uh.buf[0] == 16 && uh.buf[1] == 3) {
            uh.bio = 1;
            for (unsigned i = 0; i < 7; ++i)
                if (uh.buf[2+i*2] != "Biotron"[i] || uh.buf[3+i*2]) uh.bio = 0;
        }
        uh_probe_done('K');
        break;
    case UH_HUB_DESC:
        if (r < 7 || uh.buf[0] < 7u || uh.buf[1] != 0x29u || !uh.buf[2]) {
            uh_probe_done('Q'); break;
        }
        uh.level = uh.depth;
        h = &uh.hub[uh.level];
        *h = (uh_hub_t){.addr = uh.addr, .mps = uh.mps,
                        .ports = uh.buf[2] > UH_HUB_PORTS ? UH_HUB_PORTS : uh.buf[2],
                        .port = uh.level ? uh.hub[0].scan : 0, .scan = 1};
        uh.hubs++; uh.hub_ports[uh.level] = uh.buf[2];
        memset(uh.ports_seen[uh.level], 0, UH_HUB_PORTS);
        uh_dg_s(uh.level ? "(" : "HUB");
        if (!uh.level) {
            if (uh.buf[2] >= 100u) uh_dg((char)('0' + uh.buf[2] / 100u));
            if (uh.buf[2] >= 10u) uh_dg((char)('0' + uh.buf[2] / 10u % 10u));
            uh_dg((char)('0' + uh.buf[2] % 10u)); uh_dg(' ');
            uh.hub[1].addr = 0;
            uh.hub_poll_level = 0; uh.hub_poll_port = 1; uh.port_rounds = 0;
        }
        /* USB 2.0 11.11: every port needs PORT_POWER, even in a gang.
         * The fixed header suffices; removable masks are not used. */
        uh.good = (uint16_t)(uh.buf[5] * 2u);
        uh_ctl(h->addr, 0x23, 3, 8, h->scan, 0, h->mps, 0);
        uh.state = UH_HUB_POWER;
        break;
    case UH_HUB_POWER:
        if (r < 0) {
            h->addr = 0;
            if (uh.level) uh_dg(')'); else uh_note('Q');
            uh.depth = uh.level; uh_probe_done('Q'); break;
        }
        if (++h->scan <= h->ports) uh_ctl(h->addr, 0x23, 3, 8, h->scan, 0, h->mps, 0);
        else uh_delay(UH_HUB_GOOD, (uh.good < 100u ? 100u : uh.good) + 100u);
        break;
    case UH_HUB_GOOD:
        if (!uh_due(now, uh.deadline)) return;
        h->scan = 1;
        uh.port_retry_ms = uh.hub_poll_ms = now;
        uh.state = UH_SCAN;
        break;
    case UH_SCAN:
        if (!h->addr || h->scan > h->ports) {
            if (uh.level && h->mode == UH_SCAN_ALL) {
                uh_dg(')'); uh.level = 0; uh_port_done('H');
            } else if (!uh.level && h->mode == UH_SCAN_RETRY && uh.hub[1].addr) {
                uh.level = 1; uh.hub[1].mode = UH_SCAN_RETRY; uh.hub[1].scan = 1;
            } else uh.state = UH_SEARCH_FINISH;
            break;
        }
        if (h->mode == UH_SCAN_RETRY && !(h->retry & (1u << h->scan))) { h->scan++; break; }
        uh.poll_only = 0;
        uh_status(UH_PORT_DEBOUNCE);
        break;
    case UH_PORT_STATUS:
        if (r < 4) {
            uh_note('X');
            uh.ports_seen[uh.level][h->scan - 1u] = 'X';
            h->addr = 0; if (!uh.level) uh.hub[1].addr = 0;
            uh.state = UH_SEARCH_FINISH;
            break;
        }
        uh.status = (uint16_t)(uh.buf[0] | uh.buf[1] << 8);
        uh.changes = (uint16_t)(uh.buf[2] | uh.buf[3] << 8);
        uh.port_changed = (uint8_t)(uh.changes & 0x0Bu);
        uh.clear_bit = 0; uh.state = UH_PORT_CLEAR;
        break;
    case UH_PORT_CLEAR:
        if (r < 0) {
            uh.ports_seen[uh.level][h->scan - 1u] = 'X';
            h->addr = 0; if (!uh.level) uh.hub[1].addr = 0;
            uh_note('X'); uh.state = UH_SEARCH_FINISH; break;
        }
        /* All five USB 2.0 C_PORT_* flags are W1C through CLEAR_FEATURE. */
        if (uh.clear_bit < 5u) {
            uint8_t bit = uh.clear_bit++;
            if (uh.changes & (1u << bit)) uh_ctl(h->addr, 0x23, 1, (uint16_t)(16u + bit), h->scan, 0, h->mps, 0);
            break;
        }
        if (uh.after_clear == UH_PORT_RESET_WAIT) {
            if (!(uh.status & 1u)) { uh_port_done('-'); break; }
            if (uh.changes & 1u) { uh_delay(UH_PORT_DEBOUNCE, 100); break; }
            if ((uh.changes & 0x10u) && !(uh.status & 0x10u)) {
                if (!(uh.status & 1u)) { uh_port_done('-'); break; }
                if (uh.status & 0x0600u) {
                    uh.low = 1;
                    if (uh.status & 0x0200u) uh.lows++;
                    uh_port_done(uh.status & 0x0200u ? 'L' : 'U'); break;
                }
                if (!(uh.status & 2u) || !(uh.status & 0x100u) || (uh.status & 8u)) { uh_port_done('E'); break; }
                uh_delay(UH_PORT_RECOVER, 20);
            } else if (uh_due(now, uh.reset_deadline)) { uh.timeouts++; uh_port_done('R'); }
            else uh_delay(UH_PORT_RESET_WAIT, 10);
        } else if (uh.poll_only) {
            uh.poll_only = 0;
            if (!uh.port_changed) { uh.state = UH_IDLE; break; }
            if (!uh.level && uh.hub[1].port == h->scan) uh.hub[1].addr = 0;
            h->retry &= (uint16_t)~(1u << h->scan);
            if (!(uh.status & 1u)) {
                uh.ports_seen[uh.level][h->scan - 1u] = '-'; uh.state = UH_IDLE; break;
            }
            uh_search(); uh_dg_s("PLUG ");
            uh_delay(UH_PORT_DEBOUNCE, 100);
        } else if ((uh.changes & 1u) && (uh.status & 1u)) {
            uh_delay(UH_PORT_DEBOUNCE, 100);              /* restart debounce if the connection changed again */
        } else uh_port_check();
        break;
    case UH_PORT_DEBOUNCE:
        if (!uh_due(now, uh.deadline)) return;
        uh_status(UH_PORT_DEBOUNCE);
        break;
    case UH_PORT_RESET:
        if (r < 0) { uh_port_done('R'); break; }
        uh.reset_deadline = now + 500u;
        uh_delay(UH_PORT_RESET_WAIT, 10);
        break;
    case UH_PORT_RESET_WAIT:
        if (!uh_due(now, uh.deadline)) return;
        if (uh_due(now, uh.reset_deadline)) { uh.timeouts++; uh_port_done('R'); break; }
        uh_status(UH_PORT_RESET_WAIT);
        break;
    case UH_PORT_RECOVER:
        if (!uh_due(now, uh.deadline)) return;
        uh_probe((uint8_t)(uh.level + 1u), uh_port_addr(uh.level, h->scan));
        break;
    case UH_PORT_FINISH:
        uh.level = (uint8_t)(uh.depth - 1u);
        uh_port_done((char)uh.stage);
        break;
    case UH_SEARCH_FINISH:
        /* Do not reset a disappearing device again during unplug debounce. */
        if (uh.root_progress && (uh.line_idle || !fm1_usb_line())) return;
        if (!uh.hub[0].addr && !uh.depth && !uh.answered && uh.root_try + 1u < UH_ROOT_TRIES) {
            uh.root_try++;
            uh_wr(S_POWER, 8);
            uh_delay(UH_ROOT_RESET, 50);
            break;
        }
        uh.root_progress = uh.drop_hint = 0;
        if (uh.stage == 'K' && !uh.hub[0].addr) { uh.state = UH_START_EP; break; }
        if (!uh.dg_n) {
            static const char hex[] = "0123456789ABCDEF";
            uh_dg_s("DEV "); uh_note((char)uh.stage); uh_dg((char)('1' + uh.root_try));
            if (uh.stage == 'N') {
                uh_dg(' ');
                for (uint32_t i = 0; i < 3u; i++) { uh_dg(hex[uh.dg_cls[i] >> 4]); uh_dg(hex[uh.dg_cls[i] & 15u]); }
            }
        }
        if (h->mode != UH_SCAN_RETRY || !(uh.hub[0].retry || uh.hub[1].retry) || uh.port_rounds == UH_PORT_TRIES)
            uh_message(uh_result());
        uh.tried = 1; uh.state = UH_IDLE; uh.port_retry_ms = now;
        break;
    case UH_START_EP:
        uh_start_ep(&uh.midi);
        if (!uh.io_error) {
            uh.ever_midi = 1;
            uh.backoff = 3u; uh.computer_before = 0;
            if (!uh.dg_n) uh_dg_s("DEV K1");
            uh_message(UH_MSG_MIDI); uh.tried = 0; uh.state = UH_IDLE;
        }
        break;
    default: break;
    }
}

/* An attachment can start between the last periodic sample and the
 * handoff. Check the pins once at the boundary instead of dropping it.
 * A noisy line gets the same bounded allowance as an early disconnect. */
static int uh_host_window_done(uint32_t now)
{
    uint32_t elapsed = now - uh.window_ms;
    if (uh.line_lost) return 1;
    if (uh.session_line || elapsed < uh.window_len) return 0;
    if (elapsed >= UH_HOST_WINDOW_MS + UH_REPLUG_MS || uh.restart || uh.fault || uh.state != UH_IDLE)
        return 1;
    return !fm1_usb_line();
}

/* Used both when requesting a host window and at the final handoff with
 * device polling stopped. A resume restarts the whole suspend interval. */
static int uh_computer_quiet(uint32_t now)
{
    return uh.auto_state == UH_AUTO_COMPUTER && usb.suspended &&
           (uint32_t)(now-usb.suspend_ms) >= (uint32_t)uh.backoff*1000u;
}

/* Shared with Auto policy; an update session never returns to this task. */
static int uh_device_busy(uint32_t now)
{
    if (usb.config && !usb.suspended) return 1;
    if (usb.sx_seen && (uint32_t)(now - usb.sx_ms) < UA_REPLUG_QUIET) return 1;
    if (usb.ota_req || usb.uboot_req) return 1;
#if FELUCCA_OTA
    if (sx_ready || sx_busy) return 1;
    /* A cable pulled during a read can leave a partial reply queued
     * forever: only the old computer can fetch it. Keep it intact until
     * the normal continuous-suspend deadline. The existing role handoff
     * discards it only after the IRQ guard passes. */
    if (so_r != so_w && !uh_computer_quiet(now)) return 1;
#endif
    return 0;
}

/* Off and faults are handled before any deadline or pending EP0 transfer. */
static void uh_task_step(uint32_t now)
{
    if (uh.want != uh.on) {
        uint8_t up = usb.up;
        usb.up = 0; RING_PUBLISH();
        /* Stop device polling before the final guard: an IRQ may have seen a
         * computer or installer since main chose the next host window. */
        now = fm1_ms;
        if (uh.mode == CF_USB_AUTO && uh.want &&
            (uh_device_busy(now) || (uh.auto_state == UH_AUTO_DEVICE &&
                                    (usb.computer_seen || usb.config)) ||
             (uh.auto_state == UH_AUTO_COMPUTER && !uh_computer_quiet(now)))) {
            uh.want = 0;
            usb.up = up;
            return;
        }
        if (usb.config) usb_midi_lost = 1;
        usb.config = usb.suspended = 0;
        uh_session_end();
        uh.fault = uh.tried = uh.restart = uh.root_progress = 0;
        uh.state = UH_IDLE; uh.xstate = UH_X_IDLE;
        if (uh.want) {
#if FELUCCA_UAC
            ua_hw_stop();
#endif
            usb.sx_on = 0;
#if FELUCCA_OTA
            sx_collect = 0; so_r = so_w; SX_TAKEN();
#endif
#if FELUCCA_CDC
            cdc.dtr = cdc.rx_pend = cdc.e0_rx = 0;
#endif
            fm1_usb_off(); uh.on = 1;
            uh.session_line = uh.line_lost = 0;
            if (uh.mode == CF_USB_AUTO) {
                uh.auto_state = UH_AUTO_HOST;
                uh.host_windows++; uh.window_ms = now; uh.window_len = UH_HOST_WINDOW_MS;
            }
            uh.line_ms = now; uh.line_said = 0;
            uh.retry_ms = now;
            uh_up(); uh_message(UH_MSG_ON);
        } else {
            uh.on = 0;
            uh.device_started = 0;
            uh_host_down(); fm1_usb_off();
            usb.retry_ms = now;
            uh_message(UH_MSG_OFF);
        }
        return;
    }
    if (!uh.on) return;
    if (uh.fault) {
        uh_session_end(); uh.fault = 0;
        uh_host_down(); fm1_usb_off();
        uh.state = UH_IDLE; uh.xstate = UH_X_IDLE;
        memset(uh.hub, 0, sizeof uh.hub);
        uh.restart = 1; uh.tried = uh.seen = 0;
        uh.retry_ms = now + 500u;
        uh_message(UH_MSG_LOST);
        return;
    }
    if (uh.run) return;
    if (uh.restart) {
        if (uh_due(now, uh.retry_ms) && uh.state == UH_IDLE) uh_up();
        if (uh.state == UH_IDLE) return;
    }
    /* Reset drives SE0 itself. Outside that interval debounce unplug at
     * 20 ms intervals, even during a stalled control transfer. */
    if (uh.state != UH_UP_RESET && uh.state != UH_UP_ATTACH && uh.state != UH_ROOT_RESET &&
        (uint32_t)(now - uh.t_ms) >= UH_LINE_MS) {
        uh.t_ms = now;
        if (!fm1_usb_line()) {
            uh.seen = 0;
            if (!uh.line_idle) uh.quiet_ms = now;
            if (uh.line_idle < 5u) uh.line_idle++;
            if (uh.line_idle == 5u && uh.session_line) { uh.line_lost = 1; uh.session_line = 0; }
            if (uh.line_idle == 5u && (uh.tried || uh.state != UH_IDLE || uh.hub[0].addr)) {
                int early = uh.root_progress != 0;
                if (early) uh_early_drop(now);
                uh_session_end(); uh_host_down(); fm1_usb_off();
                uh.state = UH_IDLE; uh.xstate = UH_X_IDLE;
                uh.restart = 1; uh.tried = 0;
                memset(uh.hub, 0, sizeof uh.hub);
                uh.retry_ms = early ? now : now + 500u;
                uh_message(UH_MSG_LOST);
                return;
            }
            if (!uh.line_said && (uint32_t)(now - uh.line_ms) >= UH_NOLINE_MS) {
                uh.line_said = 1; uh_message(UH_MSG_NOLINE);
            }
        } else {
            uh.ever_line = 1; uh.line_idle = 0; uh.line_said = 1;
            if (!uh.seen && !uh.root_progress) uh.rise_ms = now;
            if (uh.seen < UH_PRESENT_SAMPLES) uh.seen++;
            if (uh.seen == UH_PRESENT_SAMPLES) uh.session_line = 1;
        }
    }
    if (uh.xstate && uh.xstate != UH_X_DONE) { uh_xstep(now); return; }
    if (uh.xstate == UH_X_DONE) uh.xstate = UH_X_IDLE;
    if (uh.state != UH_IDLE) { uh_discover(now); return; }
    if (uh.line_idle || !fm1_usb_line()) return;
    if (!uh.tried) {
        if (uh.seen < UH_PRESENT_SAMPLES) return;
        uh_search(); uh.root_try = uh.depth = uh.level = 0;
        if (uh_rd(S_DEVCTL) & 0x20u) {
            uh.lows++; uh.low = 1; uh.drop_hint = 0; uh_dg_s("DEV L");
            uh_message(UH_MSG_LOW); uh.tried = 1; return;
        }
        uh.root_progress = 1;
        uh_wr(S_POWER, 8); uh_delay(UH_ROOT_RESET, 50);
    } else if (uh.hub[0].addr && uh_hub_retry_due(now)) {
        uh_search(); uh.port_rounds++;
        uh_dg_s("RETRY"); uh_dg((char)('0' + uh.port_rounds)); uh_dg(' ');
        uh.level = 0; uh.hub[0].mode = UH_SCAN_RETRY; uh.hub[0].scan = 1;
        uh.state = UH_SCAN;
    } else if (uh.hub[0].addr && (uint32_t)(now - uh.hub_poll_ms) >= 100u) {
        uh.level = uh.hub_poll_level;
        uh.hub[uh.level].scan = uh.hub_poll_port;
        uh.hub[uh.level].mode = UH_SCAN_PLUG;
        uh_hub_poll_next(); uh.hub_poll_ms = now;
        if (uh.hub[uh.level].addr) { uh.poll_only = 1; uh_status(UH_PORT_DEBOUNCE); }
    }
}

static void uh_task(uint32_t now)
{
    if (usb.detached) uh.want = 0;
    if (!uh.role && !uh.fault) return;
#if FELUCCA_UAC
    if (usb_sie_owner) return;
    usb_sie_owner = 1;
#endif
    uh.io_error = 0;
    uh_task_step(now);
    if (uh.io_error) {
        if (uh.root_progress) { uh_dg_s("CTRL ERROR"); uh.root_progress = 0; }
        uh.timeouts++;
        uh_stop_input();
        if (uh.on) { uh.fault = 1; usb_midi_lost = 1; }
    }
#if FELUCCA_UAC
    usb_sie_owner = 0;
#endif
}

/* RAM only; role changes and unplug never erase the search history. */
static uint32_t uh_report(uint8_t *out)
{
    uint32_t counters[5] = {uh.searches, uh.answers, uh.lows, uh.timeouts, uh.hubs};
    memset(out, 0, 202);
    out[0] = 2; out[1] = (uint8_t)(uh.ever_line | uh.ever_midi << 1);
    out[2] = uh.last_msg;
    memcpy(out + 3, uh.dg_cls, 3);
    for (uint32_t i = 0; i < 5u; i++)
        for (uint32_t j = 0; j < 4u; j++) out[6u + i * 4u + j] = (uint8_t)(counters[i] >> (j * 8u));
    memcpy(out + 26, uh.hub_ports, 2);
    memcpy(out + 28, uh.ports_seen, 30);
    memcpy(out + 58, uh.dg, 64);
    memcpy(out + 122, uh.previous, 64);
    /* A cable swap is necessary to read the report. Keep the evidence of
     * the plant link across that swap without changing the v2 wire shape. */
    if (cf_bio_session) {
        unsigned n=0;
        while (n<64 && out[58+n]) n++;
        if (n+18<64) {
            uint8_t *p=out+58+n;
            memcpy(p," BIO NOTE- CC90-",16);
            if (cf_bio_received & 1u) p[9]='+';
            if (cf_bio_received & 2u) p[15]='+';
            p+=16;
            /* Notes, root presses, live ARP attacks, CC90, duration
             * and final gap in seconds. Keep room for the terminator. */
            uint32_t end = cf_bio_link ? fm1_ms : cf_bio_stats.end;
            uint32_t value[] = {cf_bio_stats.notes, cf_bio_stats.roots, cf_bio_stats.attacks,
                cf_bio_stats.controls, (end-cf_bio_stats.start)/1000u, (end-cf_bio_stats.last_note)/1000u};
            for (unsigned j=0; j<6 && n+16+6*(j+1)<64; ++j) {
                uint32_t v = value[j] > 9999 ? 9999 : value[j];
                *p++=' '; *p++="NKACTD"[j];
                for (int k=3; k>=0; --k) { p[k]=(uint8_t)('0'+v%10u); v/=10u; }
                p+=4;
            }
            if (cf_bio_stats.guide && p + 3 < out + 58 + 64) {
                *p++=' '; *p++='G'; *p++=cf_bio_stats.guide;
            }
            *p=0;
        }
    }
    uint32_t windows[3] = {uh.device_windows, uh.host_windows, uh.computers};
    for (uint32_t i = 0; i < 3u; i++)
        for (uint32_t j = 0; j < 4u; j++) out[186u + i * 4u + j] = (uint8_t)(windows[i] >> (j * 8u));
    uint16_t backoff = uh.backoff ? uh.backoff : 3u;
    out[198] = (uint8_t)backoff; out[199] = (uint8_t)(backoff >> 8);
    out[200] = uh.mode; out[201] = uh.on;
    return 202;
}

/* ------------------------------------------------------ TIMER5 ISR --- */
static void uh_fail(void)
{
    uh_stop_input();
    usb_midi_lost = 1;                                  /* immediate: held notes must not delay main's safe-idle gate */
    uh.fault = 1;
}

static USB_OUTLINE void uh_poll(void)                   /* (out of line: tests/target_budget.py watches usb_poll) */
{
    uint32_t csr, n, i;
    if (!fm1_usb_sie_on()) {
        uh_fail();
        return;
    }
    if (!fm1_usb_line()) {
        /* EOP also drives SE0 briefly. Require 8 ms of idle samples, not one sample during a packet. */
        if (++uh.line_idle >= 16u) { uh.line_lost = 1; uh_fail(); }
        return;
    }
    uh.line_idle = 0;
    sie_wr(S_INDEX, 1);
    if (!uh.in_ep) return;
    csr = sie_rd(S_RXCSR1);
    if (usb.timeouts) {
        uh_fail();
        return;
    }
    if (csr & 0x40u) {                                  /* RxStall: the endpoint is gone */
        uh_fail();
        return;
    }
    if (csr & 0x0Cu) {                                  /* Error / DataError: no usable answer */
        if (++uh.errors >= UH_MAX_ERRORS) {
            uh_fail();
            return;
        }
        sie_wr(S_RXCSR1, 0x20u);                        /* the flags clear (written 0) and the request goes again; the
                                                         * data toggle stays: it is reset when the endpoint starts only */
        return;
    }
    if (csr & 0x01u) {                                  /* a packet is in uh_rx */
        n = sie_rd(S_RXCOUNT1) | (sie_rd(S_RXCOUNT2) << 8);
        if (usb.timeouts || n > uh.in_mps || (n & 3u)) {  /* malformed transfer: do not enqueue a partial event */
            uh_fail();
            return;
        }
        fm1_usb_rx_sync();
#ifndef FELUCCA_LOADER
        if (MQ - (mi_w - mi_r) < EP1_ROOM)
            return;                                     /* ring too full: the packet stays, retried next poll */
#endif
        for (i = 0; i + 3u < n; i += 4u) {
            uint32_t p = uh_midi_ok((uint32_t)uh_rx[i] | (uint32_t)uh_rx[i + 1] << 8 |
                                    (uint32_t)uh_rx[i + 2] << 16 | (uint32_t)uh_rx[i + 3] << 24);
            if (p) {
                if (midi_enqueue(p, 1u))
                    uh.events++;
            }
        }
        uh.pkts++;
        uh.errors = 0;
        sie_wr(S_RXCSR1, 0x10u);                        /* release the packet */
        sie_wr(S_RXCSR1, 0x20u);                        /* and ask for the next */
        return;
    }
    if (!(csr & 0x20u))                                 /* nothing pending: ask */
        sie_wr(S_RXCSR1, 0x20u);
}
#endif /* CR_USB_HOST */
