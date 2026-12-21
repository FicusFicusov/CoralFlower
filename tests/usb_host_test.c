/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) 2026 Kerem Kilic (Ellic Studio)
 * Retains the USB host SIE/bus fixture contributed by recursivefieldinstruments (2026).
 * Adapted for ChoralRoot (HISTORY 3y260), then CoralFlower: receive-only MIDI, background discovery,
 * stricter descriptors and device/UAC role isolation. Pinned donor: ChoralRoot v0.31, bc459c2. */
/* USB MIDI host (firmware/src/usb_host.c, usb_host_desc.h): the production code against a model of the SIE and of
 * what hangs on the cable. The model answers EP0 requests the way a keyboard, a hub and a mass-storage stick do,
 * so this tests the enumeration order, the hub handling, the packet filter and the fault paths. It does not test
 * the controller: the register sequences come from the AC79 SDK's USB0 host code and need a bench.
 * CoralFlower: production usb.c with CR_USB_HOST 1, stereo UAC 1; no peripheral MIDI OUT.
 * Also build FELUCCA_OTA=1 to verify that keyboard SysEx cannot request updates and
 * that normal computer-facing SysEx output still works after Host Off.
 *   cc -std=gnu11 -O1 -fsanitize=address,undefined -o build/host/usb_host_test tests/usb_host_test.c
 *   build/host/usb_host_test
 * Use -fsanitize=undefined on macOS versions whose Apple ASan runtime cannot start. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wint-to-pointer-cast"
#include "../firmware/hal/fm1_usb.h"
#pragma GCC diagnostic pop

/* ------------------------------------------------------- the devices --- */
enum { KBD, HUB, STICK, HUB2, HUB3, NDEV };
typedef struct {
    uint8_t addr, cfg, alt, present, in_default;
    uint8_t cls, mps0;
    const uint8_t *cfgd;
    uint16_t cfglen;
    uint8_t ports;                      /* hub: downstream devices by port (1-based), 0 = empty */
    uint8_t port_dev[16], port_pow[16], port_en[16], port_chg[16], port_ls[16];
    uint8_t fail_power_port, reset_stuck_port, ls_after_reset;
    uint8_t port_hs[16], port_overcurrent[16];
    uint8_t power_good;                 /* hub power-good time, in 2 ms units */
    uint32_t power_at[16];
    uint8_t fail_probes;                /* the next GET_DESCRIPTOR(device) requests go unanswered (still booting) */
    uint32_t seen_set_cfg, seen_set_if, seen_probe;
} dev_t_;
static dev_t_ dev[NDEV];
static uint8_t kbd_cfg[128], stick_cfg[64], hub_cfg[32];
static uint16_t kbd_cfg_len;
static int root;                        /* the device on the root port, -1 none */
static dev_t_ *dflt;                    /* the device answering at address 0 */

static uint16_t build_kbd_cfg(uint8_t *d, int with_out)
{
    static const uint8_t body[] = {
        9, 4, 0, 0, 0, 1, 1, 0, 0,                      /* IF0 audio control */
        9, 0x24, 1, 0, 1, 9, 0, 1, 1,
        9, 4, 1, 0, 2, 1, 3, 0, 0,                      /* IF1 MIDI streaming, two endpoints */
        7, 0x24, 1, 0, 1, 0x41, 0,
        6, 0x24, 2, 1, 1, 0,
        9, 0x24, 3, 1, 3, 1, 2, 1, 0,
        9, 5, 0x02, 2, 64, 0, 0, 0, 0,                  /* OUT first, as many devices list it */
        5, 0x25, 1, 1, 1,
        9, 5, 0x81, 2, 64, 0, 0, 0, 0,                  /* EP1 IN bulk */
        5, 0x25, 1, 1, 3,
    };
    uint16_t n = 9u + sizeof body;
    static const uint8_t head[9] = {9, 2, 0, 0, 2, 1, 0, 0x80, 50};
    memcpy(d, head, 9);
    memcpy(d + 9, body, sizeof body);
    if (!with_out) {
        memmove(d + 58, d + 72, n - 72u);              /* remove OUT and its class-specific descriptor */
        n -= 14;
        d[31] = 1;
    }
    d[2] = (uint8_t)n;
    d[3] = (uint8_t)(n >> 8);
    return n;
}

static void devices_init(void)
{
    static const uint8_t stick[] = {9, 2, 32, 0, 1, 1, 0, 0x80, 50, 9, 4, 0, 0, 2, 8, 6, 0x50, 0,
                                    7, 5, 0x81, 2, 64, 0, 0, 7, 5, 0x02, 2, 64, 0, 0};
    static const uint8_t hub[] = {9, 2, 25, 0, 1, 1, 0, 0xE0, 50, 9, 4, 0, 0, 1, 9, 0, 0, 0,
                                  7, 5, 0x81, 3, 1, 0, 12};
    memset(dev, 0, sizeof dev);
    kbd_cfg_len = build_kbd_cfg(kbd_cfg, 1);
    memcpy(stick_cfg, stick, sizeof stick);
    memcpy(hub_cfg, hub, sizeof hub);
    dev[KBD] = (dev_t_){.present = 1, .cls = 0, .mps0 = 64, .cfgd = kbd_cfg, .cfglen = kbd_cfg_len};
    dev[HUB] = (dev_t_){.present = 1, .cls = 9, .mps0 = 64, .cfgd = hub_cfg, .cfglen = 25, .ports = 4};
    dev[STICK] = (dev_t_){.present = 1, .cls = 0, .mps0 = 8, .cfgd = stick_cfg, .cfglen = 32};
    dev[HUB2] = (dev_t_){.present = 1, .cls = 9, .mps0 = 64, .cfgd = hub_cfg, .cfglen = 25, .ports = 4};
    dev[HUB3] = (dev_t_){.present = 1, .cls = 9, .mps0 = 64, .cfgd = hub_cfg, .cfglen = 25, .ports = 4};
    root = -1;
    dflt = 0;
}

/* --------------------------------------------------- the SIE and bus --- */
static uint8_t regs[4][32], common[16], index_reg, rsp[2048];
static uint32_t rsp_len, rsp_pos, ep_cnt[4];
static void *ep_radr[4];
static void *ep_tadr[4];
static uint32_t USB_CON0, line_state;
static uint8_t sie_dead;
static uint32_t sie_polls, change_clears[5];
static uint8_t bus_dead;                /* nothing answers (cable pulled) */
static uint8_t ep0_timeout;             /* SETUP stays busy until the driver's deadline */
static uint8_t devctl_ls;               /* the device is low speed */
static uint32_t model_now(void);
static uint32_t model_us, root_reset_end, recovery_ms;
static uint32_t slow_until;             /* nothing answers before this many bus resets (a hub still starting) */
static uint32_t ctl_requests, setup_requests, rx_toggle_clears;
static uint32_t tx_toggle_clears, off_count;
static uint32_t root_resets, host_attaches, port_resets[16];
static uint32_t wire[512], wire_n;
static dev_t_ *pend_dev;
static uint8_t pend_addr;
static uint8_t rx_q[8][64];
static uint8_t rx_n[8];
static uint32_t rx_head, rx_tail;

static dev_t_ *by_addr(uint8_t a)
{
    int i;
    if (a == 0)
        return dflt;
    for (i = 0; i < NDEV; i++)
        if (dev[i].present && dev[i].addr == a && !dev[i].in_default)
            return &dev[i];
    return 0;
}

static void bus_reset(void)
{
    int i;
    root_resets++;
    pend_dev = 0;
    for (i = 0; i < NDEV; i++) {
        dev[i].addr = 0;
        dev[i].cfg = 0;
        memset(dev[i].port_pow, 0, sizeof dev[i].port_pow);
        memset(dev[i].port_en, 0, sizeof dev[i].port_en);
        memset(dev[i].port_chg, 0, sizeof dev[i].port_chg);
    }
    dflt = root >= 0 ? &dev[root] : 0;
}

static int hub_port_dev(dev_t_ *h, uint32_t port)
{
    return port >= 1 && port <= h->ports ? (int)h->port_dev[port] - 1 : -1;
}

/* a SETUP packet to `d`: fill rsp, return 1 if answered, 0 if stalled */
static int mock_biotron;
static int biotron_rev2;
static int answer(dev_t_ *d, const uint8_t *s)
{
    uint8_t rt = s[0], rq = s[1];
    uint16_t val = (uint16_t)(s[2] | s[3] << 8), idx = (uint16_t)(s[4] | s[5] << 8), len = (uint16_t)(s[6] | s[7] << 8);
    uint32_t n = 0;
    rsp_len = rsp_pos = 0;
    ctl_requests++;
    if (rt == 0x80 && rq == 6 && (val >> 8) == 1) {
        if (len == 8) d->seen_probe++;
        if (d->fail_probes) {
            d->fail_probes--;
            return 0;
        }
        uint8_t dd[18] = {18, 1, 0x00, 0x02, d->cls, 0, 0, d->mps0, 0x09, 0x12, 1, 0, 0, 1, 1, 2, 0, 1};
        if (mock_biotron && d == &dev[KBD]) {
            dd[8]=0xfe; dd[9]=0xca; dd[10]=0x11; dd[11]=0x30;
            if (biotron_rev2) { dd[13] = 2; dd[16] = 3; }
        }
        memcpy(rsp, dd, 18);
        n = 18;
    } else if (rt == 0x80 && rq == 6 && val == 0x300 && mock_biotron) {
        uint8_t lang[] = {4,3,9,4};
        n=4; memcpy(rsp, lang, n);
    } else if (rt == 0x80 && rq == 6 && val == 0x302 && idx == 0x409 && mock_biotron) {
        if (mock_biotron == 3) return 0;
        uint8_t product[] = {16,3,'B',0,'i',0,'o',0,'t',0,'r',0,'o',0,'n',0};
        if (mock_biotron == 2) product[2]='X';
        n=16; memcpy(rsp, product, n);
    } else if (rt == 0x80 && rq == 6 && (val >> 8) == 2) {
        memcpy(rsp, d->cfgd, d->cfglen);
        n = d->cfglen;
    } else if (rt == 0xA0 && rq == 6 && val == 0x2900 && d->ports) {
        uint8_t hd[15] = {0, 0x29, d->ports, 1, 0, d->power_good, 0};
        hd[0] = (uint8_t)(7u + 2u * ((d->ports + 8u) / 8u));
        assert(hd[0] <= sizeof hd);
        memset(hd + 7u + (d->ports + 8u) / 8u, 0xFF, (d->ports + 8u) / 8u);
        if (d->ports <= 7) hd[8] = 0xFF;
        memcpy(rsp, hd, hd[0]);
        n = hd[0];
    } else if (rt == 0x00 && rq == 5) {
        pend_dev = d;                                   /* takes effect after the status stage */
        pend_addr = (uint8_t)val;
    } else if (rt == 0x00 && rq == 9) {
        d->cfg = (uint8_t)val;
        d->seen_set_cfg++;
    } else if (rt == 0x01 && rq == 11) {
        d->alt = (uint8_t)val;
        d->seen_set_if++;
    } else if (rt == 0x23 && rq == 3 && d->ports) {
        int c = hub_port_dev(d, idx);
        if (val == 8) {
            if (idx == d->fail_power_port) return 0;
            d->port_pow[idx] = 1;
            d->power_at[idx] = model_now();
        }
        if (val == 4 && d->port_pow[idx]) {
            assert(model_now() - d->power_at[idx] >= (uint32_t)d->power_good * 2u);
            port_resets[idx]++;
            if (idx == d->reset_stuck_port) return 1;
            if (idx == d->ls_after_reset) d->port_ls[idx] = 1;
            d->port_en[idx] = 1;
            d->port_chg[idx] |= 0x10;
            if (c >= 0) {
                dev[c].addr = 0;
                dev[c].in_default = 1;
                dflt = &dev[c];
            }
        }
    } else if (rt == 0x23 && rq == 1 && d->ports) {
        if (val >= 16 && val <= 20) {
            d->port_chg[idx] &= (uint8_t)~(1u << (val - 16u));
            change_clears[val - 16u]++;
        }
    } else if (rt == 0xA3 && rq == 0 && d->ports) {
        int c = hub_port_dev(d, idx);
        uint32_t st = (c >= 0 && d->port_pow[idx] ? 1u : 0u) | (d->port_en[idx] ? 2u : 0u) | 0x100u |
                      (d->port_ls[idx] ? 0x200u : 0u) | (d->port_hs[idx] ? 0x400u : 0u) |
                      (d->port_overcurrent[idx] ? 8u : 0u) |
                      (idx == d->reset_stuck_port && port_resets[idx] ? 0x10u : 0u);
        rsp[0] = (uint8_t)st;
        rsp[1] = (uint8_t)(st >> 8);
        rsp[2] = d->port_chg[idx];
        rsp[3] = 0;
        n = 4;
    } else {
        return 0;
    }
    rsp_len = n < len ? n : len;
    return 1;
}

static void deliver_rx(void)            /* an IN request is pending on EP1 and the keyboard has something */
{
    dev_t_ *d;
    if (regs[1][20] & 1u || !(regs[1][20] & 0x20u))
        return;
    if (bus_dead) {
        regs[1][20] = 0x04;
        return;
    }
    d = by_addr(common[0]);
    if (!d || d != &dev[KBD] || rx_head == rx_tail)
        return;
    memcpy(ep_radr[1], rx_q[rx_tail % 8], rx_n[rx_tail % 8]);
    regs[1][22] = rx_n[rx_tail % 8];
    regs[1][23] = 0;
    rx_tail++;
    regs[1][20] = 1;
}

static void mock_write(uint32_t r, uint32_t v)
{
    model_us += 3;
    if (sie_dead) return;
    if (r == 14) {
        index_reg = (uint8_t)v;
    } else if (r == 1 && (v & 8u)) {                    /* POWER: bus reset */
        bus_reset();
        common[r] = (uint8_t)v;
    } else if (r < 16) {
        if (r == 1 && (common[r] & 8u)) root_reset_end = model_now();
        common[r] = (uint8_t)v;
    } else if (index_reg == 0 && r == 17) {             /* EP0 CSR, host */
        dev_t_ *d = by_addr(common[0]);
        if (v == 0x0A) {
            setup_requests++;
            uint8_t s[8];
            memcpy(s, ep_radr[0], 8);
            if (ep0_timeout)
                regs[0][17] = 2;
            else if (bus_dead || !d || root_resets < slow_until || model_now() - root_reset_end < recovery_ms || !answer(d, s))
                regs[0][17] = 0x10;                     /* no answer */
            else
                regs[0][17] = 0;
        } else if (v == 0x20) {
            uint32_t mps = d && d->mps0 ? d->mps0 : 8u, n = rsp_len - rsp_pos;
            if (n > mps)
                n = mps;
            memcpy(ep_radr[0], rsp + rsp_pos, n);
            rsp_pos += n;
            regs[0][22] = (uint8_t)n;
            regs[0][17] = 1;
        } else if (v == 0x60) {
            regs[0][22] = 0;
            regs[0][17] = bus_dead || !d ? 0x10 : 1;
            if (pend_dev) {
                pend_dev->addr = pend_addr;
                pend_dev->in_default = 0;
                if (pend_dev == dflt)
                    dflt = 0;
                pend_dev = 0;
            }
        } else if (v == 0x42) {
            regs[0][17] = bus_dead || !d ? 0x10 : 0;
        } else {
            regs[0][17] = (uint8_t)v;
        }
    } else if (index_reg == 1 && r == 17) {
        if (v & 0x40u) tx_toggle_clears++;
        regs[1][17] = v & 1u ? 3u : 0u;               /* TXPKTRDY/FIFONotEmpty until an explicit ACK */
    } else if (index_reg == 1 && r == 20) {
        if (v == 0x20) {
            regs[1][20] = 0x20;
            deliver_rx();
        } else if (v == 0x10) {
            regs[1][20] &= (uint8_t)~1u;
        } else if (v == 0x80) {
            rx_toggle_clears++;                         /* ClrDataTog with nothing else */
            regs[1][20] = 0;
        } else {
            regs[1][20] = (uint8_t)v;
        }
    } else {
        regs[index_reg][r] = (uint8_t)v;
    }
}
static uint8_t last_read;
static void mock_rd(uint32_t r) { model_us += 3; last_read = (uint8_t)r; }
static uint32_t mock_dt(void)
{
    uint32_t r = last_read;
    if (r == 15)
        return devctl_ls ? 0x20u : 0x40u;
    return r < 16 ? common[r] : regs[index_reg][r];
}
static void mock_enable(uint32_t eps) { (void)eps; }
static void mock_txbuf(uint32_t ep, void *p) { ep_tadr[ep] = p; }
static void mock_rxbuf(uint32_t ep, void *p) { ep_radr[ep] = p; }
static void mock_send(uint32_t ep, void *p, uint32_t n) { ep_tadr[ep] = p; ep_cnt[ep] = n; }
static void mock_ep0_send(void *p, uint32_t n) { mock_send(0, p, n); }
static void mock_ep0_buf(void *p) { ep_radr[0] = p; }
static void mock_nop(void) {}
static void mock_off(void) { off_count++; USB_CON0 = 0; pend_dev = 0; }
static uint32_t device_attaches, delay_ms_total;
static void mock_attach(void *p) { (void)p; device_attaches++; }
static void mock_host_attach(void *p) { host_attaches++; ep_radr[0] = p; USB_CON0 = 0x25; }
static uint32_t mock_one(void) { return 1; }
static uint32_t mock_sie_done(void)
{
    sie_polls++;
    /* A model cost only. Poll-count bounds do not claim a hardware measurement. */
    if (sie_dead && !(sie_polls % 40u)) model_us++;
    return !sie_dead;
}
static uint32_t mock_zero(void) { return 0; }
static uint32_t mock_line(void) { return line_state; }
#ifndef USB_HOST_EMBEDDED
static void fm1_delay_ms(uint32_t ms) { delay_ms_total += ms; }
#endif

#define fm1_usb_ep_enable mock_enable
#define fm1_usb_ep_txbuf mock_txbuf
#define fm1_usb_ep_rxbuf mock_rxbuf
#define fm1_usb_ep_send mock_send
#define fm1_usb_ep0_send mock_ep0_send
#define fm1_usb_ep0_buf mock_ep0_buf
#define fm1_usb_rx_sync mock_nop
#define fm1_usb_sie_on mock_one
#define fm1_usb_sie_done mock_sie_done
#define fm1_usb_sie_wr_start mock_write
#define fm1_usb_sie_rd_start mock_rd
#define fm1_usb_sie_data mock_dt
#define fm1_usb_reset mock_nop
#define fm1_usb_off mock_off
#define fm1_usb_attach mock_attach
#define fm1_usb_host_attach mock_host_attach
#define fm1_usb_line mock_line
#define fm1_usb_sof_take mock_zero
#define fm1_wdt_feed() (fm1_ms++)                       /* the host code's waits run on this clock */
#ifndef USB_HOST_EMBEDDED
#define RING_PUBLISH() ((void)0)
#define FELUCCA_UAC 1
#define FELUCCA_CDC 0
#ifndef FELUCCA_OTA
#define FELUCCA_OTA 0                                   /* (run_tests.sh also builds it 1: SysEx out) */
#endif
#define CR_USB_HOST 1
#define UA_CAP_CHANNELS 2u
#endif
#undef CR_USB_HOST
#define CR_USB_HOST 1
#define UH_POOL                                         /* normal RAM in the host model */
static int mock_abort(void);
#ifndef USB_HOST_EMBEDDED
#define UH_ABORT() mock_abort()
#else
#define UH_ABORT() active_host_abort()
#endif
#ifndef USB_HOST_EMBEDDED
#include "../firmware/src/usb.c"
#else
static uint32_t model_sie_rd(uint32_t r) { mock_rd(r); return mock_dt(); }
#define sie_rd model_sie_rd
#define sie_wr mock_write
#include "../firmware/src/usb_host.c"
#undef sie_rd
#undef sie_wr
#endif
static uint32_t model_now(void) { return fm1_ms; }

/* Include register costs as well as firmware waits in every call budget. */
static uint32_t max_task_us;
static void bounded_uh_task(uint32_t now)
{
    uint32_t before = fm1_ms, us = model_us, polls = sie_polls;
#if FELUCCA_UAC
    uint32_t owner = usb_sie_owner;
#endif
    uh_task(now);
#if FELUCCA_UAC
    assert(usb_sie_owner == owner);                     /* no ownership retained across discovery deadlines */
#endif
    uint32_t spent = (fm1_ms - before) * 1000u + model_us - us;
    if (spent > max_task_us) max_task_us = spent;
    assert(spent < 2000u);
    assert(sie_polls - polls <= 20000u);                 /* at most one full failed register wait */
}
#define uh_task bounded_uh_task
static uint32_t cancel_after;
static uint8_t cancel_now;
static int mock_abort(void) { return !uh.want || cancel_now || (cancel_after && fm1_ms >= cancel_after); }
#if FELUCCA_OTA && !defined(USB_HOST_EMBEDDED)
static uint32_t ota_now_ms(void) { return fm1_ms; }   /* ota.c's (ota_wire_send's wait: never called here) */
static void ota_idle(void) {}
#endif

/* ChoralRoot's MIDI out is midi_out_event (the audio ISR; it says nothing back): queued = the ring took it */
static int midi_track_emit(uint32_t pkt)
{
    uint32_t w = mo_w;
    midi_out_event(pkt);
    return mo_w != w;
}
static void midi_sync_emit(uint8_t status) { midi_out_event(0x0Fu | (uint32_t)status << 8); }   /* cr_out.c's way */

/* a session ended: the release request is up (and nothing was dropped); the audio ISR takes it (cr_out.c cr_mlost)
 * and, as it always does, empties the queue */
static void isr_recovery(void)
{
    assert(usb_midi_lost && !midi_in_overflow);
    mi_r = mi_w;
    usb_midi_lost = 0;
}

/* ---------------------------------------------------------- the tests --- */
static void model_connect(int which)
{
    devices_init();
    cancel_after = cancel_now = 0;
    root = which;
    bus_dead = devctl_ls = ep0_timeout = sie_dead = 0;
    memset(change_clears, 0, sizeof change_clears);
    slow_until = recovery_ms = root_reset_end = 0;
    memset(common, 0, sizeof common);
    memset(regs, 0, sizeof regs);
    dflt = 0;
    rx_head = rx_tail = 0;
    mi_r = mi_w = 0;
    mo_r = mo_w = 0;
    wire_n = 0;
    root_resets = host_attaches = 0;
    memset(port_resets, 0, sizeof port_resets);
    midi_in_overflow = usb_midi_lost = 0;
    if (which == HUB) {
        dev[HUB].port_dev[1] = STICK + 1;               /* port 1: a mass-storage stick, port 3: the keyboard */
        dev[HUB].port_dev[3] = KBD + 1;
    }
    line_state = 2;
    uh.pkts = uh.events = 0;
}

#ifndef USB_HOST_EMBEDDED
static struct { uint8_t booted; } cu;
static struct { uint8_t on; } sqp, dmp;
static struct { uint8_t running; } cfm;
static struct { struct { uint8_t sounding; } out; } cfc;
static uint32_t cr_mheld[2], cf_xq_r, cf_xq_w, cf_evq_r, cf_evq_w;
#define FM1_NENC 7
static struct { uint32_t pressed, released, notes_pressed, notes; int enc_steps[FM1_NENC]; } fm1_in;
#include "../firmware/src/cf_usb_host.c"
#endif

#ifndef USB_HOST_EMBEDDED
static void host_on(void)
{
    uh.want = 1;
    uh_task(fm1_ms);
    assert(uh.on && uh.msg == UH_MSG_ON && !usb.up);
    assert(!usb_midi_lost);                             /* switching the host on ends no session: nothing to release */
    uh.msg = 0;
}

static int enumerate(void)                              /* the main loop until run or give-up */
{
    int k;
    for (k = 0; k < 2000 && !uh.run; k++) {
        fm1_ms += 20;
        uh_task(fm1_ms);
    }
    return uh.run;
}

static void push_packet(uint32_t pkt)
{
    uint8_t *q = rx_q[rx_head % 8];
    q[0] = (uint8_t)pkt;
    q[1] = (uint8_t)(pkt >> 8);
    q[2] = (uint8_t)(pkt >> 16);
    q[3] = (uint8_t)(pkt >> 24);
    rx_n[rx_head % 8] = 4;
    rx_head++;
}

static void poll_n(int n)
{
    while (n--) {
        usb_poll();
        deliver_rx();
    }
}

static void test_parse(void)
{
    uh_midi_t m;
    uint8_t cut[128];
    assert(uh_parse_midi(kbd_cfg, kbd_cfg_len, &m));
    assert(m.found && m.cfg == 1 && m.iface == 1 && m.alt == 0 && m.in_ep == 1 && m.in_type == 2 &&
           m.in_mps == 64);
    assert(!uh_parse_midi(stick_cfg, 32, &m) && !m.found);
    assert(!uh_parse_midi(hub_cfg, 25, &m));
    memcpy(cut, kbd_cfg, kbd_cfg_len);
    assert(!uh_parse_midi(cut, 76, &m));               /* OUT alone cannot make a receive-only host usable */
    assert(uh_parse_midi(cut, kbd_cfg_len, &m));
    cut[72] = 0;                                            /* a zero-length descriptor ends the walk safely */
    assert(!uh_parse_midi(cut, kbd_cfg_len, &m));
    assert(uh_midi_ok(0x643C9009u) == 0x643C9009u);        /* note on ch0 */
    assert(uh_midi_ok(0x643C9019u) == 0x643C9009u);        /* cable 1 is dropped */
    assert(uh_midi_ok(0x0000F80Fu) == 0x0000F80Fu);        /* clock */
    assert(uh_midi_ok(0x0201F203u) == 0x0201F203u);        /* Song Position */
    assert(uh_midi_ok(0x0280F203u) == 0 && uh_midi_ok(0x8001F203u) == 0 && uh_midi_ok(0x0201F303u) == 0);   /* bad data, other common */
    assert(uh_midi_ok(0x0000F70Fu) == 0 && uh_midi_ok(0x4F7DF004u) == 0);   /* SysEx, other realtime */
    assert(uh_midi_ok(0x643C8009u) == 0);                  /* CIN does not match status */
    assert(uh_midi_ok(0x003CC00Cu) == 0x003CC00Cu);        /* program change */
    assert(uh_midi_ok(0x64BC9009u) == 0 && uh_midi_ok(0xE43C9009u) == 0);   /* data bytes with bit 7 */
    puts("USB host: descriptor walk and packet filter: OK");
}

static void test_keyboard(int via_hub)
{
    model_connect(via_hub ? HUB : KBD);
    host_on();
    assert(enumerate());
    assert(uh.run && uh.msg == UH_MSG_MIDI);
    assert(cf_bio_link == (mock_biotron == 1));
    if (cf_bio_link && !via_hub) {
        uint8_t log[202];
        assert(!cf_bio_received && !cf_bio_stats.notes && !cf_bio_stats.guide);
        cf_bio_received=3;
        cf_bio_stats.notes=132;
        cf_bio_stats.roots=89;
        cf_bio_stats.attacks=55;
        cf_bio_stats.controls=12345;
        cf_bio_stats.start=fm1_ms-8400u;
        cf_bio_stats.last_note=fm1_ms-2320u;
        cf_bio_stats.guide='1';
        assert(uh_report(log)==sizeof log);
        assert(strstr((const char *)log+58,"BIO NOTE+ CC90+ N0132 K0089 A0055 C9999 T0008 D0002 G1"));
    }
    uh.msg = 0;
    assert(dev[KBD].cfg == 1 && dev[KBD].addr == uh.dev && dev[KBD].addr != 0);
    if (via_hub) {
        assert(dev[HUB].cfg == 1 && dev[HUB].addr == 1);
        assert(dev[STICK].addr != 0 && dev[STICK].addr != dev[KBD].addr);   /* the stick was addressed, then passed over */
        assert(dev[KBD].addr == 4);                    /* stable address per hub port */
    } else {
        assert(dev[KBD].addr == 1);
    }
    assert(common[0] == dev[KBD].addr);                 /* FADDR is the keyboard's for the endpoint */
    assert(regs[1][26] == (2 << 4 | 1));                /* RXTYPE: bulk, endpoint 1 */
    assert(regs[1][19] == 0xFF);

    /* events: note on, SysEx (dropped), clock, note on from cable 1 */
    push_packet(0x643C9009u);                           /* cin 9: 90 3C 64 */
    push_packet(0x4F7DF004u);                           /* SysEx start: dropped */
    push_packet(0x0000F80Fu);                           /* clock */
    push_packet(0x7F409119u);                           /* cable 1 note on ch1 */
    poll_n(8);
    assert(mi_w - mi_r == 3);
    assert(midi_in_q[mi_r % MQ] == 0x643C9009u && midi_in_source[mi_r % MQ] == 1);
    assert(midi_in_q[(mi_r + 1) % MQ] == 0x0000F80Fu);
    assert(midi_in_q[(mi_r + 2) % MQ] == 0x7F409109u);  /* the cable bits are gone */
    assert(uh.pkts == 4 && uh.events == 3);

    /* a full ring holds the packet back instead of overflowing */
    mi_r = mi_w = 0;
    mi_w = MQ - 10u;                                    /* fewer than EP1_ROOM free */
    mi_r = 0;
    push_packet(0x643C9009u);
    poll_n(4);
    assert(mi_w == MQ - 10u && !midi_in_overflow);
    mi_r = mi_w;                                        /* the main loop drained it */
    poll_n(2);
    assert(mi_w == mi_r + 1u);
    mi_r = mi_w;

    /* the cable goes: errors, then a fault the main loop recovers from */
    bus_dead = 1;
    line_state = 0;
    rx_toggle_clears = 0;
    poll_n(40);
    assert(!uh.run && uh.fault);
    assert(rx_toggle_clears == 0);                      /* errors never reset the data toggle */
    fm1_ms += 20;
    uh_task(fm1_ms);
    assert(!uh.fault && !uh.run && uh.msg == UH_MSG_LOST);
    uh.msg = 0;
    isr_recovery();                                     /* the unplug released the MIDI notes */
    for (int k = 0; k < 100; k++) {                     /* nothing attached: nothing happens */
        fm1_ms += 20;
        uh_task(fm1_ms);
    }
    assert(!uh.run && uh.msg == 0);

    /* plugged in again */
    bus_dead = 0;
    bus_reset();
    line_state = 2;
    assert(enumerate() && uh.msg == UH_MSG_MIDI);
    uh.msg = 0;
    assert(!midi_in_overflow);                          /* replugged: nothing more to release */
    push_packet(0x643C9009u);
    poll_n(4);
    assert(mi_w - mi_r == 1 && midi_in_q[mi_r % MQ] == 0x643C9009u);
    mi_r = mi_w;

    /* back to a device: the host leaves the port, and what the device was playing is released */
    uh.want = 0;
    uh_task(fm1_ms);
    assert(!uh.on && !uh.run && uh.msg == UH_MSG_OFF);
    assert(common[S_DEVCTL] == 0 && common[S_FADDR] == 0 && !(common[S_POWER] & 8u));   /* 3y262: host state undone */
    assert(regs[1][S_TXTYPE] == 0 && regs[1][S_RXTYPE] == 0 && regs[1][S_TXCSR2] == 0);
    uh.msg = 0;
    isr_recovery();
    usb.up = 0;
    usb_retry(fm1_ms);                                  /* off the bus a second first: a computer sees an attach */
    assert(!usb.up);
    usb_retry(fm1_ms + 5000u);                          /* usb_start again as a device */
    assert(usb.up);
    usb.up = 0;
    printf("USB host: keyboard %s: enumeration, events, ring back-pressure, unplug, replug, back to device: OK\n",
           via_hub ? "behind a hub" : "direct");
}

static void test_no_midi(void)
{
    model_connect(STICK);
    host_on();
    assert(!enumerate());
    assert(uh.msg == UH_MSG_NOMIDI);                    /* said once, then quiet */
    assert(root_resets == 1 && host_attaches == 1 && dev[STICK].seen_probe == 1);
    uh.msg = 0;
    {
        int k;
        for (k = 0; k < 400; k++) {
            fm1_ms += 20;
            uh_task(fm1_ms);
        }
    }
    assert(uh.msg == 0 && !uh.run);
    assert(root_resets == 1 && host_attaches == 1 && dev[STICK].seen_probe == 1);
    /* A real root unplug rearms detection, even after an unsupported device. */
    line_state = 0;
    for (int k = 0; k < 5; k++) { fm1_ms += 20; uh_task(fm1_ms); }
    root = KBD; line_state = 2;
    assert(enumerate() && uh.msg == UH_MSG_MIDI && root_resets == 2);
    uh.want = 0;
    uh_task(fm1_ms);
    uh.msg = 0;

    model_connect(KBD);
    devctl_ls = 1;
    host_on();
    assert(!enumerate() && uh.msg == UH_MSG_LOW);
    assert(!root_resets && host_attaches == 1);
    uh.msg = 0;
    for (int k = 0; k < 600; k++) {                     /* 12 s with the device still attached: said once */
        fm1_ms += 20;
        uh_task(fm1_ms);
    }
    assert(uh.msg == 0 && !uh.run);
    assert(!root_resets && host_attaches == 1);
    uh.want = 0;
    uh_task(fm1_ms);
    uh.msg = 0;
    puts("USB host: a stick without MIDI, a low-speed device: reported, no endpoint started: OK");
}

/* Idle hub polls may use EP0, but must never reset/reconfigure devices or enter any timed waits. */
static void idle_hub(int ticks)
{
    uint32_t resets = root_resets, attaches = host_attaches, probes = dev[STICK].seen_probe;
    uint32_t configs = dev[HUB].seen_set_cfg;
    uint32_t ports[16];
    memcpy(ports, port_resets, sizeof ports);
    while (ticks--) {
        fm1_ms += 20;
        uint32_t now = fm1_ms;
        uh_task(now);
        assert(fm1_ms == now && !uh.run && !uh.msg);
    }
    assert(root_resets == resets && host_attaches == attaches && dev[STICK].seen_probe == probes);
    assert(!memcmp(ports, port_resets, sizeof ports));
    assert(dev[HUB].cfg == 1 && dev[HUB].seen_set_cfg == configs);
}

static void test_idle_hub(int with_stick)
{
    model_connect(HUB);
    dev[HUB].port_dev[3] = 0;
    if (!with_stick) dev[HUB].port_dev[1] = 0;
    host_on();
    assert(!enumerate() && uh.msg == (with_stick ? UH_MSG_HUB_NOMIDI : UH_MSG_HUB_EMPTY));
    assert(root_resets == 1 && host_attaches == 1);
    assert(dev[STICK].seen_probe == (uint32_t)with_stick);
    uh.msg = 0;
    idle_hub(3000);                                    /* one minute: no reset, power-good or reset waits */

    /* An unsupported downstream attachment is tried once, and its change is acknowledged. */
    dev[HUB].port_dev[1] = STICK + 1;
    dev[HUB].port_chg[1] |= 1;
    uint32_t probes = dev[STICK].seen_probe;
    assert(!enumerate() && dev[STICK].seen_probe == probes + 1 && !dev[HUB].port_chg[1]);
    assert(uh.msg == UH_MSG_HUB_NOMIDI); uh.msg = 0;   /* what was plugged in is said, not skipped silently */
    idle_hub(600);
    dev[HUB].port_dev[1] = 0;
    dev[HUB].port_en[1] = 0;
    dev[HUB].port_chg[1] |= 1;                         /* disconnects are acknowledged without port reset */
    idle_hub(100);
    assert(!dev[HUB].port_chg[1]);

    /* An idle MIDI hot-plug resets only its port, preserving the powered hub and the stick. */
    uint32_t stick_resets = port_resets[1];
    dev[HUB].port_dev[3] = KBD + 1;
    dev[HUB].port_chg[3] |= 1;
    assert(enumerate() && uh.msg == UH_MSG_MIDI);
    assert(root_resets == 1 && host_attaches == 1 && port_resets[1] == stick_resets);
    assert(dev[KBD].addr == 4 && port_resets[3] == 1 && !dev[HUB].port_chg[3]);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    printf("USB host: idle hub %s: no repeated resets/waits, downstream hot-plug: OK\n",
           with_stick ? "with a stick" : "empty");
}

static void test_failed_probe(void)
{
    model_connect(-1);                                      /* a powered line with nothing answering EP0 */
    ep0_timeout = 1;
    host_on();
    assert(!enumerate() && uh.msg == UH_MSG_NOANSWER && !strcmp(uh.dg, "DEV D5"));
    uh.msg = 0;
    uint32_t requests = setup_requests;
    for (int k = 0; k < 3000; k++) {
        fm1_ms += 20;
        uint32_t now = fm1_ms;
        uh_task(now);
        assert(fm1_ms == now && !uh.run && !uh.msg);
    }
    assert(root_resets == UH_ROOT_TRIES && host_attaches == 1 && setup_requests == requests);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    model_connect(HUB);
    memset(dev[HUB].port_dev, 0, sizeof dev[HUB].port_dev);
    host_on(); assert(!enumerate()); uh.msg = 0;
    ep0_timeout = 1;                                  /* configured hub stops answering without line drop */
    for (int k = 0; k < 100; k++) { fm1_ms += 20; uh_task(fm1_ms); }
    assert(!uh.hub[0].addr && root_resets == 1 && uh.msg == UH_MSG_NOANSWER);
    uh.msg = 0;                                       /* a failed idle hub now reports its timeout */
    requests = setup_requests;
    idle_hub(600);
    assert(setup_requests == requests);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    puts("USB host: failed EP0 probe and unresponsive idle hub wait for unplug/replug: OK");
}

/* A MIDI OUT-only interface must be passed over in favour of a later IN alternate. */
static void test_endpoint_selection(void)
{
    uh_midi_t m;
    uint8_t d[] = {9,2,41,0,1,1,0,0x80,50,
                  9,4,2,1,1,1,3,0,0, 7,5,2,2,8,0,0,
                  9,4,2,2,1,1,3,0,0, 7,5,0x81,2,64,0,0};
    assert(uh_parse_midi(d, sizeof d, &m) && m.alt == 2 && m.in_ep == 1 && m.in_mps == 64);
    d[32] = 2;                                        /* MIDI2 protocol is not MIDI1 event packets */
    assert(!uh_parse_midi(d, sizeof d, &m));
    d[32] = 0; d[38] = 0;
    assert(!uh_parse_midi(d, sizeof d, &m));
    model_connect(KBD); kbd_cfg_len = build_kbd_cfg(kbd_cfg, 0);
    dev[KBD].cfglen = kbd_cfg_len;
    host_on(); assert(enumerate() && uh.in_ep && !midi_track_emit(0x643c9009u));
    uh.want = 0; uh_task(fm1_ms);
    model_connect(KBD);
    memcpy(kbd_cfg, d, sizeof d); kbd_cfg[38] = 64; dev[KBD].cfglen = sizeof d;
    host_on(); assert(enumerate() && dev[KBD].alt == 2 && dev[KBD].seen_set_if == 1);
    uh.want = 0; uh_task(fm1_ms);
    model_connect(KBD);
    memcpy(kbd_cfg, d, 25); kbd_cfg[2] = 25; dev[KBD].cfglen = 25;
    host_on(); assert(!enumerate() && uh.msg == UH_MSG_NOMIDI && !midi_track_emit(0x643c9009u));
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    puts("USB host: IN-only, OUT-only rejected, later IN alternate, MIDI2/packet validation: OK");
}

static void test_receive_only(int via_hub)
{
    model_connect(via_hub ? HUB : KBD);
    host_on(); assert(enumerate());
    assert(!usb.config && !regs[1][S_TXTYPE] && !regs[1][S_TXCSR2]);
    uint32_t sent = ep_cnt[1], out = mo_w;
    for (unsigned i = 0; i < MQ * 2; i++) {
        assert(!midi_track_emit(0x643c9009u));
        midi_sync_emit(0xF8u); midi_sync_emit(0xFAu);
        poll_n(1);
    }
    assert(mo_w == out && mo_r == mo_w && ep_cnt[1] == sent && !regs[1][S_TXTYPE]);
    /* Even the boot/update soft keys and framed SysEx remain untrusted input. */
    push_packet(0x2422F004u); push_packet(0xF77D3507u);
    push_packet(0x2422F004u); push_packet(0xF77F3507u);
    poll_n(16);
    assert(!usb.uboot_req && !usb.ota_req && !usb.sx_on && !mi_w);
#if FELUCCA_OTA
    assert(!sx_ready && !sx_collect && so_r == so_w);
#endif
    uint32_t off = off_count, type = regs[1][S_RXTYPE], req = setup_requests;
    usb_retry(fm1_ms + 5000u);
    ua_off_set(UA_OFF_IN, !!(ua_off & UA_OFF_IN), fm1_ms); fm1_ms += 1000;
    assert(!ua_off_apply(fm1_ms) && uh.run && off_count == off && regs[1][S_RXTYPE] == type);
    usb_replug(fm1_ms); assert(uh.run && off_count == off && !usb.up && setup_requests == req);
    ua_service(); assert(uh.run && off_count == off && regs[1][S_RXTYPE] == type);
    uh.want = 0; uh_task(fm1_ms);
    isr_recovery();
    assert(ua_off_apply(fm1_ms) == 1 && !uh.on);
    usb_retry(fm1_ms + 1000); usb.config = 1;
    assert(midi_track_emit(0x643c9009u));
    midi_sync_emit(0xF8u);
#if FELUCCA_OTA
    sx_busy = 1; sx_out_q[so_w++ % SXQ] = 0x467DF004u;
    regs[1][17] = 0; usb_poll();
    assert(ep_cnt[1] == 4 && so_r == so_w && mo_w - mo_r == 2);
    regs[1][17] = 0; usb_poll(); assert(mo_w - mo_r == 2);
    sx_busy = 0;
#endif
    regs[1][17] = 0; usb_poll();
    assert(mo_r == mo_w && ep_cnt[1] == 8);
    const uint8_t *data = ep_tadr[1];
    assert(data[0] == 9 && data[4] == 15 && data[5] == 0xf8);
    usb.config = usb.up = 0;
    printf("USB host: receive-only %s, no SysEx/update, UAC isolation, device output restored: OK\n", via_hub ? "hub" : "direct");
}

/* An audio interface with MIDI: IAD, audio control, two audio streaming interfaces of three formats with eight
 * rates each, then the MIDI streaming interface, then DFU. *midi_at = where the MIDI interface starts. */
static uint16_t build_audio_cfg(uint8_t *d, uint32_t *midi_at)
{
    static const uint8_t head[] = {9, 2, 0, 0, 5, 1, 0, 0x80, 250, 8, 0x0B, 0, 4, 1, 0, 0, 0};
    static const uint8_t ac[] = {
        9, 4, 0, 0, 0, 1, 1, 0, 0,
        10, 0x24, 1, 0, 1, 71, 0, 2, 1, 2,
        12, 0x24, 2, 1, 1, 1, 0, 2, 3, 0, 0, 0,         /* USB streaming in, line out */
        12, 0x24, 2, 4, 1, 2, 0, 2, 3, 0, 0, 0,
        9, 0x24, 3, 3, 1, 3, 0, 1, 0,
        9, 0x24, 3, 6, 1, 1, 0, 4, 0,
        10, 0x24, 6, 2, 1, 1, 1, 0, 0, 0,
    };
    static const uint8_t midi[] = {
        9, 4, 3, 0, 2, 1, 3, 0, 0,
        7, 0x24, 1, 0, 1, 0x41, 0,
        6, 0x24, 2, 1, 1, 0,
        9, 0x24, 3, 1, 3, 1, 2, 1, 0,
        9, 5, 0x02, 2, 64, 0, 0, 0, 0,
        5, 0x25, 1, 1, 1,
        9, 5, 0x81, 2, 64, 0, 0, 0, 0,
        5, 0x25, 1, 1, 3,
    };
    static const uint8_t dfu[] = {9, 4, 4, 0, 0, 0xFE, 1, 1, 0, 9, 0x21, 1, 0xFF, 0, 0, 4, 0x10, 1};
    uint32_t n = 0, f, k, q;
    memcpy(d, head, sizeof head);
    n += sizeof head;
    memcpy(d + n, ac, sizeof ac);
    n += sizeof ac;
    for (f = 1; f <= 2; f++) {
        uint8_t alt0[9] = {9, 4, (uint8_t)f, 0, 0, 1, 2, 0, 0};
        memcpy(d + n, alt0, 9);
        n += 9;
        for (k = 1; k <= 3; k++) {
            uint8_t as[9 + 7] = {9, 4, (uint8_t)f, (uint8_t)k, 1, 1, 2, 0, 0, 7, 0x24, 1, (uint8_t)(f == 1 ? 1 : 6), 1, 1, 0};
            uint8_t ep[9 + 7] = {9, 5, (uint8_t)(f == 1 ? 0x03 : 0x84), 0x09, 0x20, 0x02, 1, 0, 0, 7, 0x25, 1, 1, 0, 0, 0};
            memcpy(d + n, as, sizeof as);
            n += sizeof as;
            d[n++] = 8 + 8 * 3;                         /* format type I: 2/3/4-byte samples, eight rates */
            d[n++] = 0x24; d[n++] = 2; d[n++] = 1; d[n++] = 2; d[n++] = (uint8_t)(k + 1); d[n++] = (uint8_t)(8 * (k + 1));
            d[n++] = 8;
            for (q = 0; q < 8; q++) {
                uint32_t hz = 8000u * (q + 1u);
                d[n++] = (uint8_t)hz; d[n++] = (uint8_t)(hz >> 8); d[n++] = (uint8_t)(hz >> 16);
            }
            memcpy(d + n, ep, sizeof ep);
            n += sizeof ep;
        }
    }
    *midi_at = n;
    memcpy(d + n, midi, sizeof midi);
    n += sizeof midi;
    memcpy(d + n, dfu, sizeof dfu);
    n += sizeof dfu;
    d[2] = (uint8_t)n;
    d[3] = (uint8_t)(n >> 8);
    return (uint16_t)n;
}

static void test_audio_midi_device(void)
{
    static uint8_t cfg[1024];
    uh_midi_t m;
    uh_desc_t w;
    uint32_t midi_at, i;
    uint16_t n = build_audio_cfg(cfg, &midi_at);
    assert(n <= sizeof cfg && midi_at > 320u);          /* past the 320 bytes the probe used to keep */
    assert(uh_parse_midi(cfg, n, &m) && m.cfg == 1 && m.iface == 3 && m.alt == 0 && m.in_ep == 1 &&
           m.in_mps == 64);
    uh_desc_start(&w, &m);                              /* a byte at a time: every descriptor split */
    for (i = 0; i < n && !uh_desc_feed(&w, cfg + i, 1); i++)
        ;
    assert(m.found && m.iface == 3 && m.in_ep == 1);
    assert(i + 1u < n && cfg[i - 8] == 9 && cfg[i - 7] == 4 && cfg[i - 6] == 4);   /* ends at the DFU interface */
    for (int via_hub = 0; via_hub < 2; via_hub++)
        for (int small = 0; small < 2; small++) {
            model_connect(via_hub ? HUB : KBD);
            dev[KBD].cfgd = cfg;
            dev[KBD].cfglen = n;
            dev[KBD].mps0 = small ? 8 : 64;             /* 8: the descriptor arrives in 8-byte packets */
            host_on();
            assert(enumerate() && uh.msg == UH_MSG_MIDI);
            uh.msg = 0;
            assert(dev[KBD].cfg == 1 && dev[KBD].addr == uh.dev && uh.in_ep == 1);
            push_packet(0x643C9009u);
            poll_n(4);
            assert(mi_w - mi_r == 1 && midi_in_q[mi_r % MQ] == 0x643C9009u);
            mi_r = mi_w;
            uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
        }
    printf("USB host: audio+MIDI device, %u-byte configuration walked as it arrives: OK\n", n);
}

/* Two hub chips in one case: the second on the first's last port, the keyboard on the second. */
static void cascade(void)
{
    model_connect(HUB);                                       /* port 1: the stick */
    dev[HUB].port_dev[3] = 0;
    dev[HUB].port_dev[4] = HUB2 + 1;
    dev[HUB2].port_dev[2] = KBD + 1;
}

static void test_cascaded_hub(void)
{
    cascade();
    host_on();
    assert(enumerate() && uh.msg == UH_MSG_MIDI);
    uh.msg = 0;
    assert(dev[HUB].addr == 1 && dev[STICK].addr == 2 && dev[HUB2].addr == 5 && dev[KBD].addr == 18);
    assert(uh.dev == 18 && common[0] == 18 && dev[HUB2].cfg == 1 && dev[KBD].cfg == 1);
    assert(uh.hub[0].addr == 1 && uh.hub[1].addr == 5 && uh.hub[1].port == 4 && uh.hub[1].ports == 4);
    push_packet(0x643C9009u);
    poll_n(4);
    assert(mi_w - mi_r == 1 && midi_in_q[mi_r % MQ] == 0x643C9009u);
    mi_r = mi_w;

    /* The keyboard goes from the second hub: lost, the tree is walked again, then the idle poll of the second
     * hub's ports finds it on replug without another bus reset. */
    dev[HUB2].port_dev[2] = 0;
    dev[HUB2].port_en[2] = 0;
    dev[KBD].present = 0;
    for (uint32_t k = 0; k < UH_MAX_ERRORS; k++) { regs[1][20] = 4; usb_poll(); }
    assert(uh.fault);
    uh_task(fm1_ms); assert(uh.msg == UH_MSG_LOST); uh.msg = 0;
    isr_recovery();
    assert(!enumerate() && uh.msg == UH_MSG_HUB_NOMIDI && root_resets == 2);
    uh.msg = 0;
    assert(uh.hub[1].addr == 5 && dev[HUB2].addr == 5);
    for (int k = 0; k < 100; k++) { fm1_ms += 20; uh_task(fm1_ms); assert(!uh.msg); }
    dev[KBD].present = 1;
    dev[HUB2].port_dev[2] = KBD + 1;
    dev[HUB2].port_chg[2] |= 1;
    assert(enumerate() && uh.msg == UH_MSG_MIDI && root_resets == 2 && dev[KBD].addr == 18);
    uh.msg = 0;
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    /* The second hub unplugged from the first while idle: its state goes, nothing is probed there. */
    cascade();
    dev[HUB2].port_dev[2] = 0;
    host_on();
    assert(!enumerate() && uh.hub[1].addr == 5);
    uh.msg = 0;
    dev[HUB].port_dev[4] = 0;
    dev[HUB].port_en[4] = 0;
    dev[HUB].port_chg[4] |= 1;
    dev[HUB2].present = 0;
    for (int k = 0; k < 100; k++) { fm1_ms += 20; uh_task(fm1_ms); }
    assert(!uh.hub[1].addr && uh.hub[0].addr == 1 && !dev[HUB].port_chg[4] && root_resets == 1);
    assert(!uh.msg || uh.msg == UH_MSG_NOANSWER);        /* unplug can interrupt an in-flight status request */
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    /* A hub on the second hub is one level too many: passed over, never configured. */
    cascade();
    dev[HUB2].port_dev[2] = 0;
    dev[HUB2].port_dev[1] = HUB3 + 1;
    dev[HUB3].port_dev[1] = KBD + 1;
    host_on();
    assert(!enumerate() && uh.msg == UH_MSG_HUB_NOMIDI);
    assert(dev[HUB3].addr == 17 && !dev[HUB3].cfg && !dev[KBD].seen_probe);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    puts("USB host: a hub on a hub's port (two chips in one case): addresses, events, replug, unplug, depth limit: OK");
}

static void test_slow_hub(void)
{
    model_connect(HUB);
    recovery_ms = 400;                                  /* real delay from reset release, not a reset counter */
    dev[HUB].power_good = 250;                          /* 500 ms before downstream power is usable */
    host_on();
    assert(enumerate() && uh.msg == UH_MSG_MIDI && root_resets == 3 && dev[KBD].addr == 4);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    model_connect(HUB);
    slow_until = UH_ROOT_TRIES + 1u;                    /* never in time: reported, then quiet until unplug */
    host_on();
    assert(!enumerate() && uh.msg == UH_MSG_NOANSWER && root_resets == UH_ROOT_TRIES);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    puts("USB host: 400 ms reset recovery, 500 ms power-good, bounded non-answering discovery: OK");
}

static uint32_t report_u32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void test_large_hubs_and_report(void)
{
    uint8_t before[202], report[202], saved[202];
    assert(uh_report(before) == sizeof before);
    for (unsigned ports = 4; ports <= 15; ports += ports == 4 ? 3 : 8) {
        model_connect(HUB);
        memset(dev[HUB].port_dev, 0, sizeof dev[HUB].port_dev);
        dev[HUB].ports = ports;
        unsigned p = ports == 15 ? 12 : ports;
        dev[HUB].port_dev[p] = KBD + 1;
        host_on(); assert(enumerate());
        assert(dev[KBD].addr == p + 1 && uh.hub[0].ports == ports);
        assert(!dev[HUB].port_chg[p]);
        assert(uh_report(report) == sizeof report && report[0] == 2);
        assert((report[1] & 3u) == 3u && report[2] == UH_MSG_MIDI);
        assert(report[3] == 0 && report[4] == 1 && report[5] == 1);
        assert(report[26] == ports && report[28 + p - 1] == 'K');
        assert(report_u32(report + 6) > report_u32(before + 6));
        assert(report_u32(report + 10) > report_u32(before + 10));
        assert(report_u32(report + 22) > report_u32(before + 22));
        assert(report[58] && report[122]);
        memcpy(saved, report, sizeof saved);
        uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
        assert(uh_report(report) == sizeof report);
        /* Switching to computer USB must retain the keyboard attempt. */
        assert(!memcmp(saved, report, 200));
    }
    model_connect(HUB);
    memset(dev[HUB].port_dev, 0, sizeof dev[HUB].port_dev);
    dev[HUB].ports = dev[HUB2].ports = 15;
    dev[HUB].port_dev[15] = HUB2 + 1;
    dev[HUB2].port_dev[12] = KBD + 1;
    host_on(); assert(enumerate());
    assert(dev[HUB2].addr == 16 && dev[KBD].addr == 28 && uh.dev < 128);
    assert(uh_report(report) == sizeof report && report[26] == 15 && report[27] == 15);
    assert(report[42] == 'H' && report[54] == 'K');
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    model_connect(-1); ep0_timeout = 1;
    assert(uh_report(before) == sizeof before);
    host_on(); assert(!enumerate());
    assert(uh_report(report) == sizeof report && report[2] == UH_MSG_NOANSWER);
    assert(report_u32(report + 18) >= report_u32(before + 18) + UH_ROOT_TRIES);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    model_connect(HUB); dev[HUB].port_ls[3] = 1;
    assert(uh_report(before) == sizeof before);
    host_on(); assert(!enumerate());
    assert(uh_report(report) == sizeof report && report[2] == UH_MSG_LOW);
    assert(report_u32(report + 14) > report_u32(before + 14));
    assert(report[30] == 'L');
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    puts("USB host: 4/7/15 ports, ports 7/12, 15-port cascade, persistent report bytes and counters: OK");
}

static void test_hub_faults(void)
{
    uint8_t before[202], report[202];
    model_connect(HUB); dev[HUB].fail_power_port = 2;
    host_on(); assert(!enumerate());
    assert(!uh.run && !uh.hub[0].addr && !dev[KBD].seen_probe);
    assert(uh.msg == UH_MSG_NOANSWER);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    cascade(); dev[HUB2].fail_power_port = 2;
    host_on(); assert(!enumerate());
    assert(!uh.run && uh.hub[0].addr && !uh.hub[1].addr && !dev[KBD].seen_probe);
    assert(uh.msg == UH_MSG_NOANSWER);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    model_connect(HUB); dev[HUB].ports = 16;
    host_on(); assert(enumerate()); uh_report(report);
    assert(uh.hub[0].ports == 15 && report[26] == 16 && !strncmp(uh.dg, "HUB16 ", 6));
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    model_connect(HUB); dev[HUB].port_dev[1] = 0;
    dev[HUB].port_hs[3] = 1;
    uh_report(before); host_on(); assert(!enumerate()); uh_report(report);
    assert(uh.msg == UH_MSG_LOW && report[30] == 'U');
    assert(!port_resets[3] && !dev[KBD].seen_probe && report_u32(report + 14) == report_u32(before + 14));
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    model_connect(HUB); dev[HUB].port_dev[1] = 0;
    dev[HUB].ls_after_reset = 3;
    uh_report(before); host_on(); assert(!enumerate()); uh_report(report);
    assert(uh.msg == UH_MSG_LOW && report[30] == 'L');
    assert(port_resets[3] == 1 && !dev[KBD].seen_probe);
    assert(report_u32(report + 14) == report_u32(before + 14) + 1);
    assert(!dev[HUB].port_chg[3]);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    for (unsigned fault = 0; fault < 2; fault++) {
        model_connect(HUB); dev[HUB].port_dev[1] = 0;
        if (fault) dev[HUB].port_overcurrent[3] = 1;
        else dev[HUB].reset_stuck_port = 3;
        uh_report(before); host_on(); assert(!enumerate()); uh_report(report);
        assert(uh.msg == UH_MSG_NOANSWER && !dev[KBD].seen_probe);
        assert(report[30] == (fault ? 'E' : 'R'));
        if (fault) assert(!port_resets[3]);
        else assert(report_u32(report + 18) > report_u32(before + 18));
        uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    }

    model_connect(HUB);
    memset(dev[HUB].port_dev, 0, sizeof dev[HUB].port_dev);
    dev[HUB].ports = 15; dev[HUB].port_dev[15] = KBD + 1;
    dev[KBD].fail_probes = 1;
    host_on();
    for (unsigned k = 0; k < 10000 && !uh.msg; k++) { fm1_ms++; uh_task(fm1_ms); }
    assert(uh.msg == UH_MSG_NOANSWER && (uh.hub[0].retry & 0x8000u));
    assert(enumerate() && dev[KBD].addr == 16 && port_resets[15] == 2 && !uh.hub[0].retry);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    model_connect(HUB);
    memset(dev[HUB].port_dev, 0, sizeof dev[HUB].port_dev);
    host_on(); assert(!enumerate()); uh.msg = 0;
    dev[HUB].port_dev[3] = KBD + 1; dev[HUB].port_chg[3] = 0x1F;
    assert(enumerate() && !dev[HUB].port_chg[3]);
    for (unsigned i = 0; i < 5; i++) assert(change_clears[i]);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    /* Two sibling hubs must not assign their children the same addresses. */
    model_connect(HUB);
    memset(dev[HUB].port_dev, 0, sizeof dev[HUB].port_dev);
    dev[HUB].port_dev[1] = HUB2 + 1; dev[HUB].port_dev[2] = HUB3 + 1;
    dev[HUB2].port_dev[1] = STICK + 1; dev[HUB3].port_dev[1] = KBD + 1;
    host_on(); assert(!enumerate());
    assert(dev[HUB2].cfg && !dev[HUB3].cfg && !dev[KBD].seen_probe);
    assert(dev[STICK].addr == 17 && uh.hub[1].addr == 2);
    dev[HUB2].port_dev[2] = KBD + 1; dev[HUB3].port_dev[1] = 0;
    dev[HUB2].port_chg[2] = 1;
    assert(enumerate() && dev[KBD].addr == 18 && dev[STICK].addr == 17);
    for (unsigned i = 0; i < NDEV; i++)
        for (unsigned j = i + 1; j < NDEV; j++)
            assert(!dev[i].addr || !dev[j].addr || dev[i].addr != dev[j].addr);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    puts("USB host: power failure, speed after reset, high speed, reset timeout, overcurrent, port15 retry, all change clears, sibling address isolation: OK");
}

static void test_dead_sie(void)
{
    /* Host On includes stopping an active computer audio endpoint. */
    model_connect(KBD); usb.up = usb.config = 1; ua.cap_alt = 1;
    sie_dead = 1; uh.want = 1;
    uint32_t polls = sie_polls;
    uh_task(fm1_ms);
    assert(sie_polls - polls == 20000u && !usb_sie_owner && !uh.run);
    sie_dead = 0;
    assert(enumerate());
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    model_connect(HUB); host_on();
    for (unsigned k = 0; k < 3000 && uh.xstate != UH_X_SETUP; k++) { fm1_ms++; uh_task(fm1_ms); }
    assert(uh.xstate == UH_X_SETUP);
    sie_dead = 1; polls = sie_polls;
    uh_task(fm1_ms);
    assert(sie_polls - polls == 20000u && uh.fault && !uh.run && !usb_sie_owner);
    polls = sie_polls; uh_task(fm1_ms);              /* fault cleanup also stops at the first failed register */
    assert(sie_polls - polls == 20000u && !usb_sie_owner);
    sie_dead = 0;
    assert(enumerate());
    sie_dead = 1; polls = sie_polls;
    uh.want = 0; uh_task(fm1_ms);
    assert(sie_polls - polls == 20000u && !uh.on && !uh.run && !USB_CON0 && !usb_sie_owner);
    sie_dead = 0; uh.msg = 0;
    model_connect(KBD); host_on(); assert(enumerate());
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    puts("USB host: dead SIE during Host On, discovery, fault cleanup and Off: one 20000-poll limit per call, ownership released, recovery: OK");
}

static void test_device_mode_untouched(void)
{
    /* with the host off, usb_poll is the device driver and uh_task does nothing */
    model_connect(KBD);
    uh.want = uh.on = uh.run = 0;
    usb.up = 0;
    uh_task(100);
    assert(!uh.on && !uh.msg);
    usb_retry(fm1_ms + 5000u);
    assert(usb.up);
    usb.up = 0;
    puts("USB host: off at boot, the device side starts as before: OK");
}

/* A device behind a hub that misses the scan (still starting) is found by the retry rounds without unplugging it;
 * one that never answers is given up after UH_PORT_TRIES rounds; a low-speed one is said, not skipped silently. */
static void test_hub_port_retry(void)
{
    model_connect(HUB);
    dev[HUB].port_dev[1] = 0;
    dev[KBD].fail_probes = 2;                          /* the scan and the first retry round miss it */
    host_on();
    for (int k = 0; k < 400 && !uh.msg; k++) { fm1_ms += 20; uh_task(fm1_ms); }
    assert(!uh.run && uh.msg == UH_MSG_NOANSWER && (uh.hub[0].retry & (1u << 3)));
    uh.msg = 0;
    /* The final optional 18-byte identity read takes up to six extra
     * EP0 services at 8 bytes/packet. No extra reset or retry is allowed. */
    for (int k = 0; k < 206 && !uh.run; k++) { fm1_ms += 20; uh_task(fm1_ms); }
    assert(uh.run && uh.msg == UH_MSG_MIDI && dev[KBD].addr == 4 && root_resets == 1 && host_attaches == 1);
    assert(dev[KBD].seen_probe == 3 && port_resets[3] == 3 && !uh.hub[0].retry);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    model_connect(HUB);
    dev[HUB].port_dev[1] = 0;
    dev[KBD].fail_probes = 255;                        /* never answers: bounded rounds, then quiet */
    host_on();
    for (int k = 0; k < 400 && !uh.msg; k++) { fm1_ms += 20; uh_task(fm1_ms); }
    assert(!uh.run && uh.msg == UH_MSG_NOANSWER);
    uh.msg = 0;
    assert(!strcmp(uh.dg, "HUB4 --D-"));             /* the toast's detail: port 3 did not answer */
    int said = 0;
    for (int k = 0; k < 3000; k++) {
        fm1_ms += 20; uh_task(fm1_ms); assert(!uh.run);
        if (uh.msg) { assert(uh.msg == UH_MSG_NOANSWER && !said++); uh.msg = 0; }
    }
    assert(said == 1 && !strcmp(uh.dg, "RETRY4 D"));  /* said once, after the last round */
    assert(port_resets[3] == 1u + UH_PORT_TRIES && root_resets == 1);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    model_connect(HUB);
    dev[HUB].port_dev[1] = 0;
    dev[HUB].port_ls[3] = 1;                           /* a low-speed controller on a hub port */
    host_on();
    assert(!enumerate() && uh.msg == UH_MSG_LOW && !port_resets[3] && !strcmp(uh.dg, "HUB4 --L-"));
    uh.msg = 0;
    idle_hub(600);
    dev[HUB].port_chg[3] |= 1;                         /* replugged: said again */
    fm1_ms += 200; for (int k = 0; k < 200 && !uh.msg; k++) { fm1_ms += 20; uh_task(fm1_ms); }
    assert(uh.msg == UH_MSG_LOW && !port_resets[3] && !uh.run);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    model_connect(-1);                                       /* nothing pulls the line up: said once after 3 s */
    line_state = 0;
    host_on();
    for (int k = 0; k < 140; k++) { fm1_ms += 20; uh_task(fm1_ms); assert(!uh.msg); }
    for (int k = 0; k < 20 && !uh.msg; k++) { fm1_ms += 20; uh_task(fm1_ms); }
    assert(uh.msg == UH_MSG_NOLINE); uh.msg = 0;
    for (int k = 0; k < 600; k++) { fm1_ms += 20; uh_task(fm1_ms); assert(!uh.msg); }
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    model_connect(HUB);                                      /* a hub that says class 9 on its interface only */
    dev[HUB].cls = 0;
    host_on();
    assert(enumerate() && uh.msg == UH_MSG_MIDI && dev[KBD].addr == 4 && uh.hub[0].addr);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    model_connect(STICK);                                    /* no MIDI: its classes in the toast's detail */
    host_on();
    assert(!enumerate() && uh.msg == UH_MSG_NOMIDI && !strcmp(uh.dg, "DEV N1 000806"));
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;

    puts("USB host: hub port retried while still starting, bounded, low speed said behind a hub, nothing on the port said, interface-class hub: OK");
}

static void test_malformed(void)
{
    static const uint8_t good[] = {9,2,25,0,1,1,0,0x80,50, 9,4,1,0,1,1,3,0,0, 7,5,0x81,2,64,0,0};
    uint8_t d[sizeof good];
    uh_midi_t m;
    for (uint32_t cut = 0; cut < sizeof good; cut++)
        assert(!uh_parse_midi(good, cut, &m));
    static const uint8_t bad[][2] = {{0,8},{1,1},{2,8},{2,24},{2,26},{5,0},{9,0},{9,1},{9,8},
                                    {18,0},{18,1},{18,6},{20,0x80},{20,0x91},{20,0x01},{21,1},{22,0},{22,65}};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        memcpy(d, good, sizeof d); d[bad[i][0]] = bad[i][1];
        assert(!uh_parse_midi(d, sizeof d, &m));
    }
    /* Interrupt IN is accepted only with a nonzero interval and whole events. */
    memcpy(d, good, sizeof d); d[21] = 3; d[24] = 1; d[22] = 4;
    assert(uh_parse_midi(d, sizeof d, &m) && m.in_type == 3 && m.in_mps == 4 && m.in_interval == 1);
    d[24] = 0; assert(!uh_parse_midi(d, sizeof d, &m));
    d[24] = 1; d[22] = 5; assert(!uh_parse_midi(d, sizeof d, &m));
    /* A short interface must never inherit the previous interface's MIDI class. */
    uint8_t short_if[] = {9,2,34,0,2,1,0,0x80,50, 9,4,1,0,0,1,3,0,0,
                         8,4,2,0,1,8,6,0, 8,5,0x81,2,64,0,0,0};
    assert(!uh_parse_midi(short_if, sizeof short_if, &m));
    model_connect(KBD); memcpy(kbd_cfg, good, sizeof good); dev[KBD].cfglen = sizeof good;
    kbd_cfg[2]++;                                      /* device ends the control data before wTotalLength */
    host_on(); assert(!enumerate() && uh.msg == UH_MSG_NOANSWER && !dev[KBD].seen_set_cfg);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    model_connect(KBD); dev[KBD].mps0 = 7;                    /* invalid EP0 packet size */
    host_on(); assert(!enumerate() && uh.msg == UH_MSG_NOANSWER);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    model_connect(KBD); host_on(); assert(enumerate());
    push_packet(0x643c9009u); rx_n[0] = 3; poll_n(2);
    assert(!uh.run && uh.fault && usb_midi_lost && !mi_w && !midi_in_overflow);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    puts("USB host: truncated/invalid descriptors, interrupt rules, partial MIDI transfers rejected: OK");
}

/* Replay real searches and interrupt every visited discovery/EP0 state. */
static void discovery_fixture(unsigned recipe)
{
    if (recipe == 0) {
        cascade();
        dev[HUB].power_good = 250;
        kbd_cfg[30] = 1;                                /* exercise SET_INTERFACE too */
    } else {
        model_connect(recipe == 1 ? KBD : HUB);
        if (recipe == 1) ep0_timeout = 1;
        if (recipe == 2) dev[KBD].fail_probes = 2;
        if (recipe == 3) {
            dev[HUB].port_dev[1] = dev[HUB].port_dev[3] = 0;
        }
    }
    uh.want = 1;
}

static void discovery_tick(unsigned recipe)
{
    if (recipe == 3 && uh.tried && !dev[HUB].port_dev[3]) {
        dev[HUB].port_dev[3] = KBD + 1;
        dev[HUB].port_chg[3] = 0x1Fu;                   /* all five change bits must be acknowledged */
    }
    fm1_ms++;
    uh_task(fm1_ms);
}

static void test_discovery_interruptions(void)
{
    unsigned cases = 0, states = 0;
    uint8_t all[256] = {0};
    for (unsigned recipe = 0; recipe < 4; recipe++) {
        uint8_t visited[256][8] = {{0}};
        discovery_fixture(recipe);
        for (unsigned k = 0; k < 20000 && !uh.run; k++) {
            discovery_tick(recipe);
            assert(uh.xstate < 8);
            if (uh.state) visited[uh.state][uh.xstate] = 1;
        }
        if (recipe != 1) assert(uh.run);
        if (recipe == 3) assert(!dev[HUB].port_chg[3]);
        uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
        for (unsigned state = 1; state < 256; state++)
            for (unsigned phase = 0; phase < 8; phase++) {
                if (!visited[state][phase]) continue;
                if (!all[state]) { all[state] = 1; states++; }
                for (unsigned unplug = 0; unplug < 2; unplug++) {
                    discovery_fixture(recipe);
                    unsigned k;
                    for (k = 0; k < 20000; k++) {
                        discovery_tick(recipe);
                        if (uh.state == state && uh.xstate == phase) break;
                    }
                    assert(k < 20000);
                    if (unplug) {
                        line_state = 0; bus_dead = 1;
                        for (k = 0; k < 200; k++) { fm1_ms++; usb_poll(); usb_poll(); uh_task(fm1_ms); }

                        assert(!uh.run && !uh.hub[0].addr && !uh.hub[1].addr);
                        assert(!(common[S_POWER] & 8u));
                        /* A fresh pull-up must work after any partial transfer. */
                        line_state = 2; bus_dead = ep0_timeout = 0;
                        dev[KBD].fail_probes = 0;
                        if (recipe == 3) dev[HUB].port_dev[3] = KBD + 1;
                        assert(enumerate());
                    }
                    uh.want = 0; uh_task(fm1_ms);
                    assert(!uh.on && !uh.run && !USB_CON0 && !common[S_DEVCTL]);
                    assert(!(common[S_POWER] & 8u) && !uh.xstate);
                    uh.msg = 0;
                    cases++;
                }
            }
    }
    assert(states >= 20);
    printf("USB host: Off/unplug/replug in %u discovery states, %u state/EP0 interruption cases; max call %u us: OK\n",
           states, cases, max_task_us);
}

static void test_detach(void)
{
    model_connect(KBD); host_on(); assert(enumerate());
    line_state = 0; usb_poll(); assert(uh.run);          /* a single EOP sample cannot unplug a device */
    line_state = 2; usb_poll();
    cancel_now = 1; regs[1][S_RXCSR1] = 0x40; usb_poll();
    assert(!uh.run && uh.fault && usb_midi_lost);        /* no main-loop recovery needed to release notes */
    isr_recovery();
    uint32_t now = fm1_ms, attaches = host_attaches;
    uh_task(now);
    assert(fm1_ms == now && !uh.fault && uh.restart && !USB_CON0 && host_attaches == attaches);
    cancel_now = 0; assert(enumerate());
    usb_detach();
    assert(usb.detached && !uh.run && !uh.on && !uh.want && !usb.up && !USB_CON0 && usb_midi_lost);
    uint32_t requests = setup_requests;
    uh.want = 1; uh_task(fm1_ms); usb_retry(fm1_ms + 5000u);
    assert(!uh.want && !uh.on && !usb.up && setup_requests == requests);
    usb.detached = 0; uh.msg = 0;
    /* A prior computer's notes and capture cannot survive switching to Host. */
    model_connect(KBD); usb.config = usb.up = 1; ua.cap_alt = 1;
    midi_out_event(0x643c9009u);
    uh.want = 1; uh_task(fm1_ms);
    assert(usb_midi_lost && !usb.config && !usb.up && !ua.cap_alt && mo_r == mo_w);
    uh.want = 0; uh_task(fm1_ms); uh.msg = 0;
    puts("USB host: immediate loss, deferred recovery, detach and role cleanup: OK");
}

/* Auto runs the same main-loop order as main.c, including the device retry. */
static void auto_step(uint32_t now)
{
    fm1_ms = now;
    uint32_t starts = device_attaches, waits = delay_ms_total, us = model_us;
    cf_usb_host_task(now);
    if (!uh.role) usb_device_retry(fm1_ms);
    assert(device_attaches - starts <= 1u);
    assert(delay_ms_total - waits == (device_attaches - starts) * 25u);
    assert(model_us - us < (device_attaches != starts ? 4000u : 2000u));
}
static void auto_advance(uint32_t ms)
{
    while (ms--) {
        fm1_ms++;
        if (uh.run) { usb_poll(); usb_poll(); }
        auto_step(fm1_ms);
    }
}
static void auto_boot(int which, int dead)
{
    memset(&usb, 0, sizeof usb); memset(&uh, 0, sizeof uh);
#if FELUCCA_OTA
    sx_ready = sx_busy = sx_collect = 0; so_r = so_w = 0;
#endif
    model_connect(which); fm1_ms = 100;
    if (which < 0) line_state = 0;
    sie_dead = dead;
    device_attaches = delay_ms_total = 0;
    usb_start();
    assert(cf_usb_host_mode() == CF_USB_AUTO && !uh.role);
    assert(uh.device_windows == 1 && device_attaches == 1 && uh.window_ms == 100);
    assert(delay_ms_total == 25 && usb.up == !dead);
}
static void computer_reset(void)
{
    common[S_INTRUSB] = 4;
    usb_poll(); common[S_INTRUSB] = 0;
    assert(usb.computer_seen);
}
static void device_frames(uint16_t frame)
{
    common[S_FRAME1] = (uint8_t)frame;
    common[S_FRAME2] = (uint8_t)(frame >> 8);
    for (unsigned i = 0; i < 20; i++) usb_poll();
}
static void suspend_computer(void)
{
    common[S_INTRUSB] = 1;
    usb_poll(); common[S_INTRUSB] = 0;
    assert(usb.suspended);
}
static void test_auto_computer(void)
{
    /* Each independent signal must hold the initial window open. */
    for (unsigned signal = 0; signal < 3; signal++) {
        auto_boot(-1, 0);
        if (!signal) computer_reset();
        else if (signal == 1) {
            device_frames(700); assert(!usb.computer_seen); /* stale frame is not movement */
            device_frames(701); assert(usb.computer_seen);
        } else usb.config = 1;
        auto_step(101);
        assert(uh.auto_state == UH_AUTO_COMPUTER && uh.computers == 1 && uh.backoff == 3);
        auto_advance(10000);
        assert(!uh.role && device_attaches == 1 && !uh.host_windows);
    }
    auto_boot(-1, 0);
    auto_step(2599); sysex_byte(0xf0); sysex_byte(0x7d);
    auto_step(2600); assert(!uh.on && !uh.host_windows);
    for (unsigned i = 0; i < 10; i++) {
        auto_step(fm1_ms + 1000); sysex_byte(0x01);
        assert(!uh.on && usb.sx_on);
    }
    auto_step(usb.sx_ms + UA_REPLUG_QUIET - 1); assert(!uh.on);
    auto_step(usb.sx_ms + UA_REPLUG_QUIET); assert(uh.on);
    /* Configured audio never leaves an active bus, even far past the deadline. */
    auto_boot(-1, 0); usb.config = 1; ua.cap_alt = 1;
    auto_step(1000000); assert(!uh.on && ua.cap_alt && uh.computers == 1);
    /* A final check after stopping polling catches a late IRQ observation. */
    uh.want = 1; uh.auto_state = UH_AUTO_DEVICE;
    uh_task(fm1_ms); assert(!uh.want && usb.up && usb.config && ua.cap_alt);
    auto_boot(-1, 0); usb.ota_req = 1;
    auto_step(10000); assert(!uh.on);
    usb.ota_req = 0;
#if FELUCCA_OTA
    sx_ready = 1; auto_step(11000); assert(!uh.on); sx_ready = 0;
    sx_busy = 1; auto_step(12000); assert(!uh.on); sx_busy = 0;
    so_w = 1; auto_step(13000); assert(!uh.on); so_r = so_w;
#endif
    auto_step(14000); assert(uh.on);
    /* TIMER5 can advance the clock and see traffic after main captured now. */
    auto_boot(-1, 0); fm1_ms = 2601; sysex_byte(0xf0);
    cf_usb_host_task(2600); assert(!uh.on && usb.up && usb.sx_on);
    auto_boot(-1, 0); computer_reset(); auto_step(101);
    uh.want = 1; usb.suspended = 0; fm1_ms = 4000;
    uh_task(3999); assert(!uh.on && !uh.want && usb.up);
    fm1_ms = 5001; suspend_computer();
    cf_usb_host_task(5000); assert(!uh.on && usb.up);
    /* Descriptor changes retain the existing one-second reattach delay. */
    auto_boot(-1, 0); usb.config = 1; auto_step(101);
    usb_replug(101); auto_step(1100); assert(device_attaches == 1 && !uh.on);
    auto_step(1101); assert(device_attaches == 2 && usb.up && !uh.on);
    assert(uh.device_windows == 2 && uh.computers == 1);
    auto_step(2601); assert(uh.on);
    puts("USB Auto: reset/frame/config evidence, active audio, installer at deadline, OTA, late IRQ guard, descriptor reattach: OK");
}
static void test_auto_windows(void)
{
    for (unsigned dead = 0; dead < 2; dead++) {
        auto_boot(-1, dead);
        auto_step(2599); assert(!uh.on && device_attaches == 1);
        auto_step(2600); assert(uh.on && uh.host_windows == 1);
        auto_step(5599); assert(uh.on && device_attaches == 1);
        auto_step(5600); assert(!uh.on && device_attaches == 2 && uh.device_windows == 2);
        auto_step(7099); assert(!uh.on && device_attaches == 2);
        auto_step(7100); assert(uh.on && uh.host_windows == 2);
        auto_step(10100); assert(!uh.on && device_attaches == 3);
        auto_step(11600); assert(uh.on && uh.host_windows == 3);
        assert(delay_ms_total == 75);
    }
    /* The first stale nonzero frame and a stuck frame cannot pin Auto. */
    auto_boot(-1, 0); device_frames(1500);
    for (unsigned i = 0; i < 20; i++) device_frames(1500);
    assert(!usb.computer_seen); auto_step(2600); assert(uh.on);
    /* Computer arrives in a host window; its next window starts within 3 s. */
    auto_boot(-1, 0); auto_step(2600);
    uint32_t plugged = fm1_ms;
    auto_advance(3000); assert(!uh.on && usb.up);
    computer_reset(); usb.config = 1; auto_step(fm1_ms);
    assert(uh.computers == 1 && fm1_ms - plugged < 5000u);
    /* A dead SIE recovers on the next single start after the cable arrives. */
    auto_boot(-1, 1); auto_step(2600); sie_dead = 0;
    auto_advance(3000); assert(usb.up && device_attaches == 2);
    computer_reset(); auto_step(fm1_ms); assert(uh.auto_state == UH_AUTO_COMPUTER);
    /* Elapsed arithmetic must survive the millisecond clock wrapping. */
    auto_boot(-1, 0); uh.window_ms = UINT32_MAX - 1000u;
    auto_step(1498); assert(!uh.on); auto_step(1499); assert(uh.on);
    puts("USB Auto: 2500/3000/1500 ms windows, one 25 ms start each, dead SIE, late computer <5 s, clock wrap: OK");
}
/* Match short sessions before the first valid descriptor. These model the
 * line and the host, not a particular adapter's power or an LED. */
static void test_short_attach(void)
{
    for (unsigned manual = 0; manual < 2; manual++) {
        auto_boot(-1, 0);
        if (manual) cf_usb_host_set(CF_USB_KEYBOARD);
        auto_advance(2900);
        model_connect(KBD);
        uint32_t requests = setup_requests;
        auto_advance(133);
        assert(!uh.run && !uh.answers && uh.searches == 1 && setup_requests == requests);
        line_state = 0; bus_dead = 1;
        auto_advance(177);
        assert(uh.on && !uh.run && !uh.answers && !uh.timeouts && setup_requests == requests);
        assert(!strncmp(uh.dg, "DROP PRE ", 9) && !strcmp(cf_usb_host_status(), "USB link lost"));
        line_state = 2; bus_dead = 0;
        auto_advance(250);
        assert(uh.run && uh.answers == 1 && uh.searches == 2 && !strcmp(uh.dg, "DEV K1"));
        assert(!strncmp(uh.previous, "DROP PRE ", 9) && !strcmp(cf_usb_host_status(), "Keyboard connected"));
        push_packet(0x643C9009u);
        poll_n(4);
        assert(uh.events == 1);
        line_state = 0; auto_advance(12);
        if (manual) { cf_usb_host_set(CF_USB_COMPUTER); auto_advance(1050); } /* device retry is 1 s */
        assert(!uh.on && usb.up);
    }

    /* A manual host survives a disconnect detected in the MIDI ISR. A
     * replacement present during its cooldown needs a fresh debounce. */
    auto_boot(KBD, 0); cf_usb_host_set(CF_USB_KEYBOARD); auto_advance(1800);
    assert(uh.run);
    line_state = 0; auto_advance(15); assert(uh.restart && !uh.run);
    line_state = 2;
    for (unsigned t = 0; t < 600 && (!uh.seen || uh.restart); t++) auto_advance(1);
    assert(uh.seen == 1 && !uh.restart && !uh.session_line);
    uint32_t first = fm1_ms;
    auto_advance(99); assert(root_resets == 1);
    auto_advance(1); assert(root_resets == 2 && uh.rise_ms == first);
    line_state = 0; auto_advance(190);
    assert(!strcmp(uh.dg, "DROP PRE 151ms"));
    line_state = 2; auto_advance(350); assert(uh.run);

    /* A device that needs the original 100 ms recovery must not be reset
     * again solely because the earlier request came before it was ready. */
    auto_boot(-1, 0); auto_advance(2900);
    model_connect(KBD); recovery_ms = 100;
    auto_advance(315);
    assert(uh.run && root_resets == 1);

    /* A stable but short startup deadline. Verify debounce, reset and
     * recovery independently, not just the elapsed time until "connected". */
    for (unsigned offset = 0; offset < 20; offset++) {
        auto_boot(-1, 0); auto_advance(2900 + offset);
        model_connect(KBD);
        uint32_t start = fm1_ms, reset = 0, requests = setup_requests;
        while (setup_requests == requests && fm1_ms - start < 210u) {
            auto_advance(1);
            if (!reset && root_resets) reset = fm1_ms;
        }
        assert(reset - start >= 100u && root_reset_end - reset >= 50u);
        assert(setup_requests > requests && fm1_ms - root_reset_end >= 10u);
        assert(fm1_ms - start <= 200u);
        auto_advance(60); assert(uh.run);
    }

    /* Two incomplete searches, then a real computer with no intervening
     * switch to Keyboard. The old report was empty in both slots. */
    auto_boot(-1, 0); auto_advance(2900); model_connect(KBD); bus_dead = 1;
    for (unsigned hit = 0; hit < 2; hit++) {
        line_state = 2; auto_advance(210);
        line_state = 0; auto_advance(320);
    }
    assert(uh.searches == 2 && uh.timeouts == 2 && !uh.answers && !uh.hubs && !uh.ever_midi);
    auto_advance(1750);
    assert(!uh.on && usb.up);
    computer_reset(); usb.config = 1; auto_step(fm1_ms);
    uint8_t report[202];
    assert(uh_report(report) == sizeof report && report[0] == 2);
    assert(!memcmp(report + 58, "DROP D1 ", 8) && !memcmp(report + 122, "DROP D1 ", 8));
    assert(!strcmp(cf_usb_host_status(), "Computer connected"));
    /* Plug in just before the computer window, even after the last
     * 20 ms sample. Let this candidate finish debounce before switching. */
    for (unsigned left = 1; left <= 120; left += 5) {
        auto_boot(-1, 0); auto_advance(5500 - left);
        model_connect(KBD); auto_advance(133);
        line_state = 0; bus_dead = 1; auto_advance(177);
        assert(uh.on && uh.drop_hint && uh.searches == 1);
        line_state = 2; bus_dead = 0; auto_advance(250);
        assert(uh.run && uh.searches == 2 && !uh.drop_hint);
    }
    /* Near the end of the 3 s window a short bounce must not turn into a
     * 1.5 s blind spot. Without a return, a computer still gets its turn. */
    for (unsigned replug = 0; replug < 3; replug++) {
        auto_boot(-1, 0); auto_advance(5360);
        model_connect(replug == 2 ? HUB : KBD);
        auto_advance(133); line_state = 0; bus_dead = 1;
        auto_advance(177);
        assert(uh.on && uh.searches == 1 && uh.drop_hint && !uh.run);
        if (replug) {
            line_state = 2; bus_dead = 0;
            auto_advance(replug == 2 ? 850 : 250);
            assert(uh.on && uh.run && uh.searches == 2 && !uh.drop_hint);
            assert(uh.hubs == (replug == 2));
        } else {
            auto_advance(340);
            assert(!uh.on && usb.up && uh.device_windows == 2 && uh.drop_hint);
            auto_advance(8000);
            assert(!cf_usb_host_alert() && !strncmp(uh.dg, "DROP PRE ", 9));
        }
    }
    puts("USB host: transient line before/after SETUP, two retained drops, rapid replug, timing, Mac recovery: OK");
}

static void test_auto_keyboards(void)
{
    for (unsigned hub = 0; hub < 2; hub++) {
        auto_boot(hub ? HUB : KBD, 0);
        auto_advance(6000);
        assert(uh.on && uh.run && uh.session_line && uh.device_windows == 1);
        assert(!strcmp(cf_usb_host_status(), "Keyboard connected"));
        uint32_t starts = device_attaches;
        auto_advance(10000); assert(uh.run && device_attaches == starts);
        line_state = 0;
        auto_advance(10); assert(!uh.on && usb.up && uh.device_windows == 2);
        computer_reset(); usb.config = 1; auto_step(fm1_ms);
        assert(uh.computers == 1 && !uh.on && uh.backoff == 3);
    }
    auto_boot(-1, 0); auto_advance(7500); /* plug during a later host window */
    model_connect(KBD); uint32_t plugged = fm1_ms;
    auto_advance(2000);
    assert(uh.run && fm1_ms - plugged <= 5000 && uh.device_windows > 1);
    /* A debounced line pins discovery even beyond the normal 3 s window. */
    auto_boot(KBD, 0); ep0_timeout = 1;
    auto_advance(8000); assert(uh.on && uh.session_line && !uh.run && device_attaches == 1);
    line_state = 0; auto_advance(250); assert(!uh.on && uh.device_windows == 2);
    puts("USB Auto: boot/later keyboard, powered hub, unlimited discovery/session, unplug then computer: OK");
}
/* Biotron bcdDevice 0x0200. CDC comes first, MIDI IN is in the third
 * packet. A silent sensor must not delay the USB connection or require
 * a mode change after a long wait for the physical line. */
static void test_biotron_composite(void)
{
    static const uint8_t cfg[] = {
        9,2,0xa7,0,4,1,0,0x80,0x32,
        8,0x0b,2,2,2,2,0,0,
        9,4,2,0,1,2,2,0,0,
        5,0x24,0,0x20,1,
        5,0x24,1,0,3,
        4,0x24,2,6,
        5,0x24,6,2,3,
        7,5,0x83,3,8,0,0x10,
        9,4,3,0,2,0x0a,0,0,0,
        7,5,2,2,0x40,0,0,
        7,5,0x82,2,0x40,0,0,
        9,4,0,0,0,1,1,0,0,
        9,0x24,1,0,1,9,0,1,1,
        9,4,1,0,2,1,3,0,0,
        7,0x24,1,0,1,0x41,0,
        6,0x24,2,1,1,0,
        6,0x24,2,2,2,0,
        9,0x24,3,1,3,1,2,1,0,
        9,0x24,3,2,4,1,1,1,0,
        9,5,1,2,0x40,0,0,0,0,
        5,0x25,1,1,1,
        9,5,0x81,2,0x40,0,0,0,0,
        5,0x25,1,1,3,
    };
    assert(sizeof cfg == 167);
    biotron_rev2 = mock_biotron = 1;
    for (int hub = 0; hub < 2; ++hub) {
        auto_boot(-1, 0);
        auto_advance(325500);
        assert(uh.host_windows >= 72 && !uh.ever_line && !uh.searches && !cf_bio_link);
        model_connect(hub ? HUB : KBD);
        dev[KBD].cfgd = cfg;
        dev[KBD].cfglen = sizeof cfg;
        uint32_t previous = cf_bio_session;
        auto_advance(6000);
        assert(uh.run && uh.midi.iface == 1 && uh.in_ep == 1 && uh.in_mps == 64);
        assert(cf_bio_link && cf_bio_session == previous + 1 && !uh.events);
        assert(!strcmp(cf_usb_host_status(), "Biotron connected"));
        auto_advance(22000); /* No notes during the first 22 seconds. */
        push_packet(0x153e9109u);
        push_packet(0x405ab10bu);
        poll_n(4);
        auto_advance(33);
        push_packet(0x003e8108u);
        poll_n(4);
        assert(uh.events == 3 && mi_w - mi_r == 3 && cf_bio_session == previous + 1);
        line_state = 0;
        auto_advance(40);
        assert(!cf_bio_link && !uh.run && usb.up);
    }
    biotron_rev2 = mock_biotron = 0;
    puts("USB Auto: composite Biotron after empty windows, silent start, notes and CC90, direct and hub: OK");
}
static void test_auto_backoff(void)
{
    auto_boot(-1, 0); usb.config = 1; auto_step(fm1_ms);
    for (unsigned round = 0; round < 10; round++) {
        uint32_t wait = uh.backoff * 1000u;
        suspend_computer(); uint32_t suspended = fm1_ms;
        auto_step(suspended + wait - 1); assert(!uh.on);
        auto_step(suspended + wait); assert(uh.on);
        auto_advance(3000); assert(!uh.on);
        computer_reset(); usb.config = 1; auto_step(fm1_ms);
        assert(uh.backoff == (wait < 300000u ? wait / 500u : 600u));
    }
    assert(uh.backoff == 600);
    /* A real resume, even between main-loop calls, restarts continuous suspend. */
    suspend_computer(); uint32_t old = usb.suspend_ms;
    fm1_ms += 1000;
    common[S_INTRUSB] = 2; usb_poll(); common[S_INTRUSB] = 0;
    suspend_computer(); assert(usb.suspend_ms == old + 1000);
    auto_step(old + 600000); assert(!uh.on);
    /* SysEx may extend the wait; never disconnect while bytes still arrive. */
    sysex_byte(0xf0); auto_step(fm1_ms + 1000); assert(!uh.on);
    auto_step(usb.sx_ms + UA_REPLUG_QUIET); assert(uh.on);
    model_connect(KBD); auto_advance(2500);
    assert(uh.run && uh.backoff == 3 && !uh.computer_before);
    line_state = 0; auto_advance(10); computer_reset(); usb.config = 1; auto_step(fm1_ms);
    assert(uh.backoff == 3 && uh.computers == 12);
    /* Unplugged computer -> powered keyboard within backoff plus one cycle. */
    model_connect(KBD); suspend_computer(); uint32_t plugged = fm1_ms;
    auto_advance(5000); assert(uh.run && fm1_ms - plugged < 3000u + 4500u);
    uint8_t report[202]; assert(uh_report(report) == 202 && report[0] == 2);
    assert(report_u32(report + 186) == uh.device_windows && report_u32(report + 190) == uh.host_windows);
    assert(report_u32(report + 194) == uh.computers && report[198] == 3 && report[200] == CF_USB_AUTO && report[201] == 1);
    puts("USB Auto: continuous suspend, 3/6/12/.../600 s backoff, SysEx hold, keyboard reset, unplug computer -> keyboard, schema 2: OK");
}
#if FELUCCA_OTA
/* Pull the computer cable after one packet of a multi-packet backup
 * reply. No further IN tokens can drain the rest while the plant waits. */
static void test_auto_interrupted_read(void)
{
    static const uint8_t reply[120] = {0xf0,0x7d,0x46,0x4c,66,[119]=0xf7};
    enum { UNPLUG, RESUME, LATE_RESUME, LATE_RESET };
    for (int reconnect=UNPLUG; reconnect<=LATE_RESET; ++reconnect) {
        auto_boot(-1,0);
        computer_reset(); usb.config=1; auto_step(fm1_ms);
        sysex_byte(0xf0); sysex_byte(0x7d); sysex_byte(0xf7);
        sx_ready=0;  /* the app has taken the request */
        assert(!ota_wire_send(reply,sizeof reply));
        regs[1][S_TXCSR1]=0; usb_poll();
        assert(ep_cnt[1]==64 && so_w-so_r==24);
        regs[1][S_TXCSR1]=1;
        suspend_computer();
        uint32_t paused=fm1_ms;
        auto_step(paused+2999); assert(!uh.on && so_r!=so_w);
        if (reconnect!=UNPLUG) {
            /* At the exact deadline, simulate an IRQ between main's role
             * decision and the final guard. A new USB bus must never get
             * a fragment of the previous computer's answer. */
            if (reconnect!=RESUME) {
                fm1_ms=paused+3000;
                assert(uh_computer_quiet(fm1_ms) && !uh_device_busy(fm1_ms));
                uh.want=1;
            }
            if (reconnect==LATE_RESET) {
                computer_reset(); uh_task(fm1_ms);
                assert(!uh.on && !uh.want && usb.up && !usb.config && so_r==so_w);
                usb.config=1; auto_step(paused+8000);
                assert(!uh.host_windows && !uh.on);
                continue;
            }
            common[S_INTRUSB]=2; usb_poll(); common[S_INTRUSB]=0;
            if (reconnect==LATE_RESUME) uh_task(fm1_ms);
            auto_step(paused+8000);
            assert(usb.config && usb.up && !uh.on && !uh.want && !uh.host_windows && so_w-so_r==24);
            regs[1][S_TXCSR1]=0; usb_poll();
            assert(so_w-so_r==8 && ep_cnt[1]==64);
            regs[1][S_TXCSR1]=0; usb_poll();
            assert(so_r==so_w && ep_cnt[1]==32);
            continue;
        }
        /* The queue can be stale, but incoming commands, replies still
         * being produced and update requests must keep port ownership. */
        sx_ready=1; auto_step(paused+3000); assert(!uh.on && so_r!=so_w); sx_ready=0;
        sx_busy=1; auto_step(paused+3001); assert(!uh.on && so_r!=so_w); sx_busy=0;
        usb.ota_req=1; auto_step(paused+3002); assert(!uh.on && so_r!=so_w); usb.ota_req=0;
        usb.uboot_req=1; auto_step(paused+3003); assert(!uh.on && so_r!=so_w); usb.uboot_req=0;
        /* A byte received by TIMER5 between the decision and handoff. */
        uh.want=1; sysex_byte(0xf0); uh_task(fm1_ms);
        assert(!uh.on && !uh.want && so_r!=so_w);
        auto_step(usb.sx_ms+UA_REPLUG_QUIET-1); assert(!uh.on && so_r!=so_w);
        mock_biotron=1; model_connect(KBD);
        auto_step(usb.sx_ms+UA_REPLUG_QUIET);
        auto_advance(1800);
        printf("USB interrupted read: pending=%u windows=%u searches=%u Biotron=%u\n",
               so_w-so_r,uh.host_windows,uh.searches,cf_bio_link);
        assert(uh.host_windows==1 && uh.run && cf_bio_link && so_r==so_w);
        line_state=0; auto_advance(12); assert(!uh.on && !cf_bio_link);
        computer_reset(); usb.config=1; auto_step(fm1_ms);
        assert(uh.auto_state==UH_AUTO_COMPUTER && so_r==so_w);
        mock_biotron=0;
    }
    puts("USB Auto: interrupted backup, resume, late resume and new bus reset: OK");
}
#endif
static void test_auto_manual(void)
{
    auto_boot(-1, 0);
    cf_usb_host_set(CF_USB_KEYBOARD); auto_step(fm1_ms); assert(uh.on);
    auto_advance(10000); assert(uh.on && device_attaches == 1);
    cf_usb_host_set(CF_USB_COMPUTER); auto_step(fm1_ms); assert(!uh.on);
    auto_advance(10000); assert(!uh.on && usb.up);
    assert(!strcmp(cf_usb_host_status(), "Computer USB"));
    cf_usb_host_set(CF_USB_AUTO); auto_step(fm1_ms); assert(!uh.on);
    uint32_t start = fm1_ms; auto_step(start + 1499); assert(!uh.on);
    auto_step(start + 1500); assert(uh.on);
    cf_usb_host_set(CF_USB_AUTO); auto_step(fm1_ms); assert(uh.on); /* same value is not a new choice */
    cf_usb_host_set(CF_USB_COMPUTER); auto_step(fm1_ms); assert(!uh.on);
    cf_usb_host_set(CF_USB_AUTO); auto_step(fm1_ms); assert(usb.up && !uh.on);
    usb_detach(); auto_advance(20000); assert(!uh.on && !usb.up && !uh.want);
    auto_boot(-1, 0); assert(cf_usb_host_mode() == CF_USB_AUTO && uh.backoff == 0);
    puts("USB Auto: manual Keyboard/Computer, return to Auto, detached/OTA terminal gate, unsaved boot default: OK");
}

int main(void)
{
    uint8_t initial[202];
    assert(uh_report(initial) == sizeof initial && initial[0] == 2);
    for (unsigned i = 1; i < sizeof initial; i++) assert(initial[i] == (i == 198 ? 3 : 0));
    uh.mode = CF_USB_KEYBOARD;                          /* existing tests select the old manual On/Off paths */
    setvbuf(stdout, 0, _IONBF, 0);
    devices_init();
    test_parse();
    test_device_mode_untouched();
    test_keyboard(0);
    test_keyboard(1);
    /* Real VID/PID + string. Shared ID with a different name, and STALL,
     * must both stay ordinary keyboards. Include the hub & unplug paths. */
    for (mock_biotron=1; mock_biotron<=3; ++mock_biotron) {
        test_keyboard(0); assert(!cf_bio_link);
        test_keyboard(1); assert(!cf_bio_link);
    }
    mock_biotron = 0;
    test_no_midi();
    test_idle_hub(0);
    test_idle_hub(1);
    test_failed_probe();
    test_receive_only(0);
    test_receive_only(1);
    test_endpoint_selection();
    test_audio_midi_device();
    test_cascaded_hub();
    test_slow_hub();
    test_large_hubs_and_report();
    test_hub_faults();
    test_dead_sie();
    test_hub_port_retry();
    test_malformed();
    test_detach();
    test_discovery_interruptions();
    test_auto_computer();
    test_auto_windows();
    test_short_attach();
    test_auto_keyboards();
    test_biotron_composite();
    test_auto_backoff();
#if FELUCCA_OTA
    test_auto_interrupted_read();
#endif
    test_auto_manual();
    puts("USB host: all OK");
    return 0;
}

#endif
