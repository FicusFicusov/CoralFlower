/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 ChoralRoot FM-1 contributors (a fork of Felucca)
 * Peripheral rings/start/calibration adapted from cr_ble.c at ChoralRoot 47a2d80,
 * itself adapted from Melodee 3fe570d, Copyright (C) 2026 Kerem Kilic (Ellic Studio).
 * CoralFlower changes: central UI, isolated source ownership, immutable timestamps,
 * loss handling, boot-only radio start and standalone per-device persistence. */
#include "cf_ble.h"

static void cfbl_copy(char *out, const char *s, uint32_t n)
{
    uint32_t i;
    if (!n) return;
    for (i = 0; i + 1u < n && s[i]; i++) out[i] = s[i];
    out[i] = 0;
}

#if CF_BLE
#include "ble/ble_stack.c"
#include "ble/ble_vm.c"

#define CFBL_MAGIC 0x31424643u /* CFB1, independent of any other firmware's record */
#define CFBL_Q 64u
#define CFBL_RT 16u
typedef struct {
    uint32_t magic;
    uint8_t ver, mode, valid, reserved;
    uint8_t addr[6], reserved2[2];
    uint8_t bond[28]; /* peripheral: B5, 1, rand[8], ediv[2], ltk[16] */
    uint8_t rf[BLE_RF_COPY_SIZE];
    struct ble_dev_store device; /* separate central bond, never in a music backup */
} cfbl_rec_t;
_Static_assert(sizeof(cfbl_rec_t) <= ST_PAYLOAD_MAX && sizeof(cfbl_rec_t) <= ST_ASYNC_MAX, "BLE record fits a storage object and a background save");
static cfbl_rec_t cfbl_rec BLE_STATE_MEMORY;
static struct {
    uint32_t rx[CFBL_Q], rx_ms[CFBL_Q], tx[CFBL_Q], tx_ms[CFBL_Q];
    uint32_t rt[CFBL_RT], rt_ms[CFBL_RT];
    volatile uint32_t rw, rr, tw, tr, rtw, rtr;
    volatile uint8_t ready, connected, lost, overflow, closing;
    volatile uint8_t poll_work, drain_work; /* main/TIMER5: one flag while Off */
    uint8_t mode, started, booted, boot_go, pending, supplies, fault, last_error;
    uint8_t peeked_rt, cal, selected, count, indexes[BLE_SCAN_N];
    volatile uint32_t generation;
    uint32_t saved_generation, lock_depth, age_ms, attempt_ms, close_ms;
    volatile uint32_t changed_ms;   /* the record's last change (cfbl_changed): its save waits for the knob to rest */
    uint32_t saving_generation;     /* the generation a background save carries (cfbl_saved), 0 none */
    uint32_t rx_n, tx_n, losses, start_us;
    struct ble_rf_trims trims;
    struct ble_scan_tab scan;
} cfbl BLE_STATE_MEMORY;

/* Hold only BLE IRQs; audio and TIMER5 keep running. Nested holds are possible
 * when TIMER5 preempts a menu operation. Neither caller waits on the other. */
static void cfbl_lock(void)
{
    uint32_t ie = fm1_icfg();
    fm1_irq_off();
    if (!cfbl.lock_depth++ && cfbl.started) fm1_ble_irqs_hold(1);
    fm1_icfg_set(ie);
}
static void cfbl_unlock(void)
{
    uint32_t ie = fm1_icfg();
    fm1_irq_off();
    if (--cfbl.lock_depth == 0u && cfbl.started && !cfbl.fault) fm1_ble_irqs_hold(0);
    fm1_icfg_set(ie);
}
static void cfbl_changed(void) { cfbl.generation++; cfbl.changed_ms = fm1_ms; cfbl.poll_work = 1; }
static int cfbl_midi(uint32_t pkt)
{
    uint32_t status = pkt >> 8 & 255u, cin = pkt & 15u;
    if (status >= 0x80u && status < 0xF0u)
        return cin == status >> 4 && !(pkt & 0x00800000u) &&
               ((cin == 0xCu || cin == 0xDu) || !(pkt & 0x80000000u));
    if (status == 0xF2u) return cin == 3u && !(pkt & 0x80800000u);
    return cin == 0xFu && (status == 0xF8u || status == 0xFAu || status == 0xFBu || status == 0xFCu);
}
static void cfbl_loss(void)
{
    cfbl.ready = 0;
    cfbl.lost = 1;
    cfbl.losses++;
    cfbl.poll_work = 1;
    cfbl.drain_work = cfbl.started;
}

/* BLE IRQ callbacks. RX publishes packet and immutable timestamp together. */
BLE_API int ble_app_midi_peek(uint32_t *pkt, uint32_t *ms)
{
    if (!cfbl.mode || cfbl.closing || cfbl.overflow || cfbl.fault) return 0;
    cfbl.peeked_rt = cfbl.rtr != cfbl.rtw;
    if (cfbl.peeked_rt) {
        RING_PUBLISH();
        *pkt = cfbl.rt[cfbl.rtr % CFBL_RT];
        *ms = cfbl.rt_ms[cfbl.rtr % CFBL_RT];
        return 1;
    }
    if (cfbl.tr == cfbl.tw) return 0;
    RING_PUBLISH();
    *pkt = cfbl.tx[cfbl.tr % CFBL_Q];
    *ms = cfbl.tx_ms[cfbl.tr % CFBL_Q];
    return 1;
}
BLE_API void ble_app_midi_pop(void)
{
    RING_PUBLISH();
    cfbl.tx_n++;
    if (cfbl.peeked_rt) cfbl.rtr++;
    else cfbl.tr++;
}
BLE_API void ble_app_midi_in(uint32_t pkt, uint16_t ts, uint16_t last)
{
    uint32_t at, back;
    if (!cfbl.mode || cfbl.closing || cfbl.overflow || cfbl.fault || !cfbl_midi(pkt)) return;
    if (cfbl.rw - cfbl.rr >= CFBL_Q) {
        cfbl.overflow = 1;
        cfbl_loss();
        return;
    }
    at = cfbl.rw % CFBL_Q;
    back = (uint32_t)(last - ts) & 0x1FFFu;
    cfbl.rx[at] = pkt;
    cfbl.rx_ms[at] = fm1_ms - (back < 1000u ? back : 0u);
    cfbl.rx_n++;
    RING_PUBLISH();
    cfbl.rw++;
}
BLE_API void ble_app_state(void)
{
    uint8_t connected = (uint8_t)ble_connected();
    uint8_t ready = (uint8_t)(cfbl.mode && !cfbl.closing && !cfbl.overflow && !cfbl.fault && ble_midi_ready());
    if ((cfbl.ready && !ready) || (cfbl.connected && !connected)) cfbl_loss();
    cfbl.connected = connected;
    cfbl.ready = ready;
    if (!ready) { cfbl.tr = cfbl.tw; cfbl.rtr = cfbl.rtw; }
}
BLE_API void ble_app_bond(const uint8_t rand[8], uint16_t ediv, const uint8_t ltk[16])
{
    if (cfbl.mode != CF_BLE_VISIBLE || cfbl.closing) return;
    cfbl_rec.bond[0] = 0xB5u;
    cfbl_rec.bond[1] = 1u;
    ble_cpy(cfbl_rec.bond + 2, rand, 8);
    ble_wr16(cfbl_rec.bond + 10, ediv);
    ble_cpy(cfbl_rec.bond + 12, ltk, 16);
    cfbl_changed();
}
BLE_API void ble_app_peer_id(const uint8_t irk[16], const uint8_t addr[6], uint8_t rnd)
{ (void)irk; (void)addr; (void)rnd; }
BLE_API void ble_app_central_keys(const struct ble_keys *k)
{
    if (cfbl.mode != CF_BLE_KEYBOARD || cfbl.closing) return;
    if (k->has & BLE_KEYS_LTK)
        ble_store_set_bond(&cfbl_rec.device, k->ltk, k->rand, k->ediv, k->has & BLE_KEYS_AUTH);
    if (k->has & BLE_KEYS_ID)
        ble_store_set_id(&cfbl_rec.device, k->irk, k->id, k->id_rand);
    cfbl_changed();
}

/* Audio ISR: single TX producer, no waiting, no radio operation. Saturation
 * invalidates the link; poll disconnects it, because a lost note-off is unsafe. */
static int cf_ble_emit(uint32_t pkt)
{
    uint32_t status = pkt >> 8 & 255u, at;
    if (!cfbl.ready || !cfbl.mode || cfbl.closing || cfbl.overflow || !cfbl_midi(pkt)) return 0;
    if (status >= 0xF8u || status == 0xF2u) {
        if (cfbl.rtw - cfbl.rtr >= CFBL_RT) goto overflow;
        at = cfbl.rtw % CFBL_RT;
        cfbl.rt[at] = pkt; cfbl.rt_ms[at] = fm1_ms;
        RING_PUBLISH(); cfbl.rtw++;
    } else {
        if (cfbl.tw - cfbl.tr >= CFBL_Q) goto overflow;
        at = cfbl.tw % CFBL_Q;
        cfbl.tx[at] = pkt; cfbl.tx_ms[at] = fm1_ms;
        RING_PUBLISH(); cfbl.tw++;
    }
    return 1;
overflow:
    cfbl.overflow = 1;
    cfbl_loss();
    return 0;
}
static void cf_ble_drain(void)
{
    uint32_t at, n;
    if (!cfbl.started) return;
    if (cfbl.lost || cfbl.overflow || cfbl.fault) {
        cfbl_lock();
        cfbl.rr = cfbl.rw;
        cfbl.lost = 0;
        cfbl.drain_work = (uint8_t)(cfbl.mode != CF_BLE_OFF);
        /* The parent consumes this before reading source-3 MIDI. No synthetic
         * note-offs that could release a USB/TRS-held instance of the same note. */
        ble_midi_lost = 1;
        cfbl_unlock();
        return;
    }
    if (!cfbl.mode || cfbl.closing || ble_midi_lost) return;
    for (n = 0; cfbl.rr != cfbl.rw && n < CFBL_Q; n++) {
        if (mi_w - mi_r >= MQ) break; /* do not raise the shared/global overflow */
        RING_PUBLISH();
        at = cfbl.rr % CFBL_Q;
        if (!midi_enqueue_at(cfbl.rx[at], 3u, cfbl.rx_ms[at])) break;
        RING_PUBLISH(); cfbl.rr++;
    }
}

static int cfbl_flash_read(void *ctx, uint32_t off, uint8_t *dst, uint32_t n)
{ (void)ctx; return st_read(off, dst, n); }
static void cfbl_idle(void) /* BLE IRQs held; old link already gone */
{
    cfbl.closing = 0;
    ble_ll_scan(0);
    ble_ll_advertise(cfbl.mode == CF_BLE_VISIBLE);
    ble_enable(cfbl.mode != CF_BLE_OFF);
    if (cfbl.mode == CF_BLE_KEYBOARD) ble_ll_scan(1);
}
static void cfbl_role(void) /* BLE IRQs held; no calibration/start here */
{
    cfbl.closing = 1;
    cfbl.close_ms = fm1_ms;
    ble_ll_advertise(0);
    ble_ll_scan(0);
    ble_central_cancel();
    ble_enable(0); /* LL termination is asynchronous; reject RX until it finishes */
    cfbl.tr = cfbl.tw; cfbl.rtr = cfbl.rtw; cfbl.rr = cfbl.rw;
    if (!ble_connected()) cfbl_idle();
}
static void cf_ble_boot(void)
{
    struct ble_vm_info info;
    struct ble_rf_trims vm;
    int save = 0, complete;
    if (!flash_ok || cr_safe) return;
    if (st_load(OBJ_CFBLE, &cfbl_rec, sizeof cfbl_rec) != (int)sizeof cfbl_rec ||
        cfbl_rec.magic != CFBL_MAGIC || cfbl_rec.ver != 1u || cfbl_rec.mode > CF_BLE_KEYBOARD) {
        memset(&cfbl_rec, 0, sizeof cfbl_rec);
        ble_store_reset(&cfbl_rec.device);
    } else {
        ble_store_load(&cfbl_rec.device, (const uint8_t *)&cfbl_rec.device);
        if (cfbl_rec.valid != 1u || (cfbl_rec.addr[5] & 0xC0u) != 0xC0u) cfbl_rec.valid = 0;
    }
    /* 0.8: the radio starts at every power-on, Off too (the owner: "мне именно хочется чтобы у пользователей без
     * перезагрузки работало"). Its supplies, crystal ramp and calibration need the boot's quiet (interrupts off, core 1
     * idle in RAM), so with Off at power-on K2 could only save the mode and ask for a restart. Off now keeps the started
     * radio silent (cfbl_idle: no advertising, no scanning, no main-loop or TIMER5 work); K2 turns it on at once.
     * SAFE MODE, a flash error or a failed boot still never start it. */
    memset(&info, 0, sizeof info);
    memset(&vm, 0, sizeof vm);
    complete = ble_vm_scan(cfbl_flash_read, 0, &info, &vm, 0, 0);
    cfbl.cal = (uint8_t)(ble_rf_choose(complete, &vm, info.area, cfbl_rec.rf, &cfbl.trims, &save) != BLE_RF_NONE);
    if (save) cfbl_changed();
    if (!cfbl.cal) {
        static const struct ble_rf_trims sdk = {{0x0B, 0x0B}, {1, 7, 4, 7, 11, 1, 7}, {0}, {0}};
        cfbl.trims = sdk;
        cfbl.cal = 1;
    }
    fm1_rf_cal_on = 1; /* measured at every enabled boot, as the pinned donor */
    ble_hw_wl82_attach();
    fm1_ble_crumb_boot();
    cfbl.booted = 1;
    cfbl.mode = cfbl_rec.mode;
    cfbl.boot_go = (uint8_t)ble_boot_radio(1, bootguard.failed, cfbl.cal);
    cfbl.pending = (uint8_t)(cfbl.mode && !cfbl.boot_go);
    ble_scan_clear(&cfbl.scan);
}
static void cf_ble_start_boot(void)
{
    uint32_t i, t;
    if (!cfbl.boot_go || cfbl.supplies != 1u) return;
    cfbl.boot_go = 0;
    if (!cfbl_rec.valid) {
        for (i = 0; i < 6u; i++) cfbl_rec.addr[i] = (uint8_t)fm1_ble_rng32();
        cfbl_rec.addr[5] |= 0xC0u;
        cfbl_rec.valid = 1;
        cfbl_changed();
    }
    /* Parent holds interrupts off and keeps core 1 idle in RAM throughout.
     * It enables interrupts immediately on return, before any splash/flash work. */
    t = fm1_ticks();
    ble_hw_wl82_start(&cfbl.trims);
    cfbl.start_us = (fm1_ticks() - t) / FM1_TICKS_PER_US;
#ifndef FM1_BLE_FAKE_H
    if (fm1_ble_rf_stat.bad_op || fm1_ble_rf_stat.bbp_timeouts || fm1_ble_rf_stat.spi_timeouts ||
        fm1_rfc.to_filter || fm1_rfc.to_dem || fm1_rfc.bbp_timeouts) {
        cfbl.fault = 1;
        cfbl.pending = 1;
        fm1_ble_irqs_hold(1);
        return;
    }
#endif
    ble_init(cfbl_rec.addr, 1);
    if (cfbl_rec.bond[0] == 0xB5u && cfbl_rec.bond[1] == 1u)
        ble_host_set_key(cfbl_rec.bond + 2, ble_rd16(cfbl_rec.bond + 10), cfbl_rec.bond + 12);
    cfbl.started = 1;
    cfbl.poll_work = 1;
    cfbl.drain_work = (uint8_t)(cfbl.mode != CF_BLE_OFF);   /* (Off: TIMER5 sleeps until K2; cfbl_loss wakes it) */
    cfbl.pending = 0;
    cfbl_lock();
    cfbl_role();
    cfbl_unlock();
}
static int cf_ble_running(void) { return cfbl.started; }
static int cf_ble_will_start(void) { return cfbl.boot_go != 0; }
static void cf_ble_supplies(int ok)
{
    cfbl.supplies = (uint8_t)(ok ? 1 : 2);
    if (!ok) { cfbl.boot_go = 0; cfbl.pending = (uint8_t)(cfbl.mode != CF_BLE_OFF); }
}
static int cf_ble_set(uint32_t mode)
{
    if (mode > CF_BLE_KEYBOARD || (mode && (!cfbl.booted || !cfbl.cal))) return 0;
    if (cfbl_rec.mode != mode) { cfbl_rec.mode = (uint8_t)mode; cfbl_changed(); }
    if (cfbl.mode == mode) return 1;
    cfbl_lock();
    ble_peer_free_cancel();
    cfbl.mode = (uint8_t)mode;
    cfbl.last_error = 0;
    cfbl_loss();
    cfbl.overflow = 0;
    if (cfbl.started && !cfbl.fault) cfbl_role();
    cfbl_unlock();
    cfbl.pending = (uint8_t)(mode && !cfbl.started);
    return 1;
}
static uint32_t cf_ble_mode(void) { return cfbl.mode; }
static int cf_ble_ready(void) { return cfbl.ready; }
static uint32_t cf_ble_free_seconds(void)
{
    uint32_t seconds = 0;
    if (cfbl.started && cfbl.mode == CF_BLE_VISIBLE) {
        cfbl_lock(); seconds = ble_peer_free_seconds(); cfbl_unlock();
    }
    return seconds;
}
static int cf_ble_peer_connected(void)
{ return cfbl.mode == CF_BLE_VISIBLE && cfbl.connected && !cfbl.closing && !cfbl.fault && !cf_ble_free_seconds(); }
static int cf_ble_peer_name(char *out, uint32_t n)
{
    int known;
    cfbl_lock(); known = ble_peer_name(out, n); cfbl_unlock();
    return known;
}
static uint32_t cf_ble_events_in(void) { return cfbl.rx_n; }
static uint32_t cf_ble_events_out(void) { return cfbl.tx_n; }
static uint32_t cf_ble_passkey(void)
{ return cfbl.started && !cfbl.closing && cfbl.mode == CF_BLE_KEYBOARD ? ble_central_passkey() : BLE_NO_PASSKEY; }

/* Scan table is owned solely by the main loop. UI reads it in that context.
 * Keep the selected address through list ageing/reordering; never reinterpret
 * a stale index as a different keyboard when reports arrive. */
static void cfbl_relist(void)
{
    uint8_t had_devices = cfbl.count != 0;
    uint8_t invalid = had_devices && cfbl.selected >= cfbl.count;
    cfbl.count = (uint8_t)ble_scan_list(&cfbl.scan, cfbl.indexes);
    if (!had_devices) cfbl.selected = 0;
    else if (invalid || cfbl.selected >= cfbl.count) cfbl.selected = cfbl.count;
}
static void cf_ble_scan(void)
{
    if (!cfbl.started || cfbl.fault || cfbl.mode != CF_BLE_KEYBOARD || cfbl.connected ||
        ble_central_state() != BLE_CS_IDLE) return;
    ble_scan_clear(&cfbl.scan);
    cfbl.count = cfbl.selected = 0;
    cfbl_lock();
    ble_ll_scan(1);
    cfbl_unlock();
}
static uint32_t cf_ble_device_count(void) { return cfbl.count; }
static uint32_t cf_ble_selected(void) { return cfbl.selected; }
static void cf_ble_device_name(uint32_t index, char *out, uint32_t n)
{
    const struct ble_found *f;
    char addr[15];
    if (index >= cfbl.count) { cfbl_copy(out, cfbl.count ? "Select MIDI device" : "No MIDI devices", n); return; }
    f = &cfbl.scan.e[cfbl.indexes[index]];
    if (f->name[0]) cfbl_copy(out, f->name, n);
    else { ble_addr_text(f->addr, addr); cfbl_copy(out, addr, n); }
}
static void cf_ble_select(int delta)
{
    int at;
    if (!cfbl.count || cfbl.connected || ble_central_state() != BLE_CS_IDLE) return;
    at = (cfbl.selected < cfbl.count ? (int)cfbl.selected : 0) + delta % (int)cfbl.count;
    if (at < 0) at += cfbl.count;
    if (at >= cfbl.count) at -= cfbl.count;
    cfbl.selected = (uint8_t)at;
}
static int cfbl_same_device(const struct ble_found *f)
{
    const struct ble_dev *d = &cfbl_rec.device.dev;
    if (!ble_store_has_last(&cfbl_rec.device)) return 0;
    if (!!(d->info & BLE_DEV_RANDOM) == !!f->addr_rand && ble_eq(d->addr, f->addr, 6)) return 1;
    return (d->info & BLE_DEV_IRK) && f->addr_rand && (f->addr[5] & 0xC0u) == 0x40u &&
           ble_rpa_resolve(d->irk, f->addr);
}
static int cf_ble_connect(void)
{
    struct ble_peer p;
    const struct ble_found *f;
    struct ble_dev *d = &cfbl_rec.device.dev;
    int same, ok;
    if (!cfbl.started || cfbl.fault || cfbl.mode != CF_BLE_KEYBOARD || cfbl.selected >= cfbl.count ||
        cfbl.connected || ble_central_state() != BLE_CS_IDLE || cfbl.closing) return 0;
    f = &cfbl.scan.e[cfbl.indexes[cfbl.selected]];
    memset(&p, 0, sizeof p);
    ble_cpy(p.addr, f->addr, 6); p.addr_rand = f->addr_rand;
    same = cfbl_same_device(f);
    cfbl_lock();
    if (same) {
        p.bonded = (uint8_t)!!(d->info & BLE_DEV_BONDED);
        p.sec = (uint8_t)((d->sec & BLE_DEV_SEC_AUTH ? BLE_PEER_AUTH : 0u) |
                         (d->sec & BLE_DEV_SEC_MITM ? BLE_PEER_MITM : 0u));
        ble_cpy(p.ltk, d->ltk, 16); ble_cpy(p.rand, d->rand, 8); p.ediv = ble_rd16(d->ediv);
    }
    ok = ble_central_connect(&p);
    if (ok) {
        cfbl.last_error = 0;
        /* Keep identity+bond when an RPA resolves; replacing it with the RPA
         * would destroy the very key needed to recognize the next address. */
        if (!same) ble_store_set_last(&cfbl_rec.device, f->addr, f->addr_rand, f->name, f->kind);
        ble_store_select(&cfbl_rec.device, BLE_SEL_LAST);
        cfbl.attempt_ms = fm1_ms;
        cfbl_changed();
    }
    cfbl_unlock();
    return ok;
}
static void cf_ble_disconnect(void)
{
    if (!cfbl.started || cfbl.fault) return;
    cfbl_lock();
    cfbl.last_error = 0;
    if (cfbl.mode == CF_BLE_VISIBLE) ble_peer_release();
    cfbl.closing = 1;
    cfbl_loss();
    /* Drop unsent data and terminate the old link. Poll restores only
     * advertising/scanning after it closes, never auto reconnect. */
    cfbl_role();
    cfbl.overflow = 0;
    cfbl_unlock();
}
static void cf_ble_forget(void)
{
    cfbl_lock();
    ble_peer_free_cancel();
    cfbl.closing = 1;
    cfbl_loss();
    memset(cfbl_rec.bond, 0, sizeof cfbl_rec.bond);
    ble_store_forget(&cfbl_rec.device);
    memset(&bhs_key, 0, sizeof bhs_key);
    bhs_key_refused = 0;
    if (cfbl.started && !cfbl.fault) {
        ble_smp_reset();
        cfbl_role();
    } else cfbl.closing = 0;                   /* no live link to terminate on an Off boot */
    cfbl_changed();
    cfbl_unlock();
}
/* the record's save (0.7.2-rc50): in the background, a slice at a time (storage_async.c, as the settings' autosave),
 * once the record has rested CFBL_SAVE_REST_MS. Each K2 step changed it, and each change was saved at once with
 * st_save: an erase and a program in the main loop, the screen and the keys held for each one (the owner: "когда кручу
 * крутилку блютуса весь интерфейс начинает подвисать") */
#define CFBL_SAVE_REST_MS 1500u
static void cfbl_saved(int rc)
{
    if (rc == 0 && cfbl.saving_generation)
        cfbl.saved_generation = cfbl.saving_generation;
    cfbl.saving_generation = 0;
}
static void cf_ble_poll(void)
{
    uint8_t pdu[39], len, old_addr[6], old_rand = 0, have_selection = 0;
    uint16_t rssi;
    uint32_t i, gen;
    if (!cfbl.booted) return;
    if (cfbl.started && !cfbl.fault && (cfbl.mode || cfbl.closing)) {
        if (cfbl.overflow) {
            cf_ble_disconnect();
            cfbl_lock(); ble_peer_free_cancel(); cfbl_unlock();
            cfbl.last_error = 1;
        }
        if (cfbl.closing) {
            cfbl_lock();
            if (ble_connected() && (uint32_t)(fm1_ms - cfbl.close_ms) >= 1000u)
                ll_close_by(BLE_ERR_LOCAL_HOST, BDC_LOCAL);
            if (!ble_connected()) cfbl_idle();
            cfbl_unlock();
        }
        /* Initiation has a deadline even if no advertiser/event ever arrives. */
        if (ble_central_state() == BLE_CS_CONNECTING && (uint32_t)(fm1_ms - cfbl.attempt_ms) >= 10000u) {
            cf_ble_disconnect(); cfbl.last_error = 2;
        }
        if (cfbl.count && cfbl.selected < cfbl.count) {
            const struct ble_found *f = &cfbl.scan.e[cfbl.indexes[cfbl.selected]];
            ble_cpy(old_addr, f->addr, 6); old_rand = f->addr_rand; have_selection = 1;
        }
        for (i = 0; i < BLE_SCAN_RING && (len = ble_ll_scan_take(pdu, &rssi)) != 0; i++)
            ble_scan_add(&cfbl.scan, pdu, len, rssi, fm1_ms);
        if ((uint32_t)(fm1_ms - cfbl.age_ms) >= 1000u) {
            cfbl.age_ms = fm1_ms;
            /* Freeze the chosen device label while linking/connected. */
            if (ble_central_state() == BLE_CS_IDLE) ble_scan_age(&cfbl.scan, fm1_ms);
        }
        cfbl_relist();
        if (have_selection) {
            cfbl.selected = cfbl.count; /* disappeared: require a new deliberate selection */
            for (i = 0; i < cfbl.count; i++) {
                const struct ble_found *f = &cfbl.scan.e[cfbl.indexes[i]];
                if (f->addr_rand == old_rand && ble_eq(old_addr, f->addr, 6)) cfbl.selected = (uint8_t)i;
            }
        }
        if (ble_central_fail() == BLE_CF_KEY && (cfbl_rec.device.dev.info & BLE_DEV_BONDED)) {
            cfbl_lock(); ble_store_drop_bond(&cfbl_rec.device); cfbl_changed(); cfbl_unlock();
        }
        if (ble_central_fail() == BLE_CF_NEED_MITM && !(cfbl_rec.device.dev.sec & BLE_DEV_SEC_MITM)) {
            cfbl_lock(); ble_store_set_mitm(&cfbl_rec.device); ble_store_drop_bond(&cfbl_rec.device);
            cfbl_changed(); cfbl_unlock();
        }
    }
    if (cfbl.generation != cfbl.saved_generation && !cfbl.saving_generation && flash_ok && !cr_safe &&
        (uint32_t)(fm1_ms - cfbl.changed_ms) >= CFBL_SAVE_REST_MS && cf_ble_quiet()) {
        cfbl_rec_t snapshot;
        /* Snapshot under the short BLE hold; do not mask radio IRQs for a flash
         * erase/program. A newer IRQ bond remains dirty for the next save. */
        cfbl_lock();
        gen = cfbl.generation;
        cfbl_rec.magic = CFBL_MAGIC; cfbl_rec.ver = 1;
        snapshot = cfbl_rec;
        cfbl_unlock();
        cfbl.saving_generation = gen ? gen : 1u;  /* (st_async_put copies the snapshot) */
        if (st_async_put(OBJ_CFBLE, &snapshot, sizeof snapshot, 0u, cfbl_saved) != 0)
            cfbl.saving_generation = 0;          /* (busy: the next poll tries again) */
    }
    cfbl_lock();
    if (!cfbl.mode && !cfbl.closing && cfbl.generation == cfbl.saved_generation && !cfbl.saving_generation)
        cfbl.poll_work = 0;
    cfbl_unlock();
}
static void cf_ble_status(char *out, uint32_t n)
{
    const uint8_t *name;
    uint32_t i, len;
    const char *s = 0;
    if (!cfbl.mode) s = "Bluetooth off";
    else if (cfbl.fault) s = "Radio fault: power off/on";
    else if (cfbl.supplies == 2u) s = "Radio power failed";
    else if (!cfbl.started) s = cfbl.generation == cfbl.saved_generation ? "Restart to enable Bluetooth" : "Waiting to save: stop sound";
    else if (cfbl.closing) s = "Disconnecting";
    else if (cfbl.ready) s = "Connected: MIDI IN + OUT";
    else if (cfbl.last_error == 1u) s = "MIDI overflow: reconnect";
    else if (cfbl.last_error == 2u) s = "No response: retry";
    else if (ble_host_key_refused()) s = "Forget FM-1 on peer; retry";
    else if (cfbl.mode == CF_BLE_KEYBOARD) {
        if (ble_central_passkey() != BLE_NO_PASSKEY) s = "Enter code on keyboard";
        else if (ble_central_state() == BLE_CS_CONNECTING) s = "Connecting";
        else if (ble_central_state() == BLE_CS_SETUP) s = "Pairing / MIDI setup";
        else switch (ble_central_fail()) {
            case BLE_CF_NO_MIDI: s = "No BLE-MIDI service"; break;
            case BLE_CF_PAIRING: case BLE_CF_AUTH: s = "Pairing failed: retry"; break;
            case BLE_CF_NEED_MITM: s = "Passkey needed: reconnect"; break;
            case BLE_CF_KEY: s = "Bond lost: reconnect"; break;
            case BLE_CF_GATT: s = "MIDI setup failed"; break;
            case BLE_CF_LOST: s = "Link lost: reconnect"; break;
            default: s = cfbl.count ? "Choose DEVICE; hold SAVE" : "Scanning for MIDI devices"; break;
        }
    } else if (cfbl.connected) s = "Connected: waiting for MIDI";
    if (s) { cfbl_copy(out, s, n); return; }
    if (!n) return;
    len = ble_gap_name(&name);
    for (i = 0; i < len && i + 1u < n; i++) out[i] = (char)name[i];
    out[i] = 0;
}
#else
/* Emulator UI only: there is no physical radio behind this implementation. */
#ifdef CF_BLE_UI_FIXTURE
#include CF_BLE_UI_FIXTURE
#else
static uint8_t cfbl_preview_mode;
static void cf_ble_boot(void) {}
static void cf_ble_start_boot(void) {}
static void cf_ble_poll(void) {}
static void cf_ble_drain(void) {}
static int cf_ble_emit(uint32_t pkt) { (void)pkt; return 0; }
static int cf_ble_running(void) { return 0; }
static int cf_ble_will_start(void) { return 0; }
static void cf_ble_supplies(int ok) { (void)ok; }
static int cf_ble_set(uint32_t mode) { if (mode > CF_BLE_KEYBOARD) return 0; cfbl_preview_mode = (uint8_t)mode; return 1; }
static uint32_t cf_ble_mode(void) { return cfbl_preview_mode; }
static void cf_ble_status(char *out, uint32_t n)
{ cfbl_copy(out, cfbl_preview_mode ? "Bluetooth needs physical FM-1" : "Bluetooth off", n); }
static void cf_ble_scan(void) {}
static uint32_t cf_ble_device_count(void) { return 0; }
static void cf_ble_device_name(uint32_t index, char *out, uint32_t n)
{ (void)index; cfbl_copy(out, "No radio in emulator", n); }
static void cf_ble_select(int delta) { (void)delta; }
static uint32_t cf_ble_selected(void) { return 0; }
static int cf_ble_connect(void) { return 0; }
static void cf_ble_disconnect(void) {}
static void cf_ble_forget(void) {}
static int cf_ble_ready(void) { return 0; }
static int cf_ble_peer_connected(void) { return 0; }
static int cf_ble_peer_name(char *out, uint32_t n) { if (n) out[0] = 0; return 0; }
static uint32_t cf_ble_free_seconds(void) { return 0; }
static uint32_t cf_ble_events_in(void) { return 0; }
static uint32_t cf_ble_events_out(void) { return 0; }
static uint32_t cf_ble_passkey(void) { return CF_BLE_NO_PASSKEY; }
#endif /* ordinary emulator or test fixture */
#endif
