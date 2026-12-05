/* SPDX-License-Identifier: GPL-3.0-only */
/* Command-level NOR model, NOT a target CPU/SFC timing measurement. Each test
 * selects either manufacturer's timing and both interpretations of SUS bits.
 * Model time and the independent USB/audio clocks can run while CPU IRQs cannot.
 */
#pragma once
#include <stdint.h>
#include "../firmware/hal/fm1_flash_id.h"
#include <string.h>
#include <setjmp.h>
static struct {
    uint8_t *mem;
    uint64_t ticks, remain, resumed, pending_suspend;
    uint32_t pp_us, se_us, suspend_us, min_program, min_erase, byte_us;
    uint32_t addr, op_addr, op_n, min_run, commands, events, cut_at;
    uint8_t cmd, bytes[256], op_data[256], wel, busy, suspended, op, selected, swap_sus;
    uint32_t chip, steps, suspend_commands, resume_commands;
    uint32_t pos, programs, erases, suspends, resumes, bad_progress, bad_read, stop_count;
    int ignore_suspend, ignore_resume, reject_wren, stuck_busy, spi_fail;
    /* One-shot faults affect real commands, never the driver's result. */
    unsigned fail_suspends, wrong_programs, wrong_erases, injected_suspends, injected_programs, injected_erases;
    unsigned cooperative, blocking, cut_in_blocking;
    uint8_t erase_wrong;
} fnor;
static jmp_buf fnor_jump;
static void fnor_event(void);
#ifndef FNOR_ADVANCE
#define FNOR_ADVANCE(t) ((void)(t))
#endif

static void fnor_apply(uint32_t n)
{
    if (fnor.op == 0x20) {
        memset(fnor.mem + fnor.op_addr, 0xFF, n);
        if (n && fnor.erase_wrong) fnor.mem[fnor.op_addr] = 0xFE;
    }
    else for (uint32_t i = 0; i < n; i++) fnor.mem[fnor.op_addr + i] &= fnor.op_data[i];
}
static void fnor_advance(uint64_t dt)
{
    uint64_t end = fnor.ticks + dt, active = dt;
    if (fnor.pending_suspend && end >= fnor.pending_suspend)
        active = fnor.pending_suspend > fnor.ticks ? fnor.pending_suspend - fnor.ticks : 0;
    if (fnor.busy && !fnor.stuck_busy) {
        if (active >= fnor.remain) {
            fnor_apply(fnor.op_n);
            fnor.busy = fnor.wel = fnor.suspended = 0;
            fnor.pending_suspend = 0; fnor.remain = 0; fnor.op = 0;
        } else fnor.remain -= active;
    }
    if (fnor.pending_suspend && end >= fnor.pending_suspend) {
        fnor.pending_suspend = 0;
        if (fnor.busy) { fnor.busy = fnor.wel = 0; fnor.suspended = 1; }
    }
    fnor.ticks = end;
    FNOR_ADVANCE(end);
}
static void fnor_event(void)
{
    fnor.events++;
    if ((fnor.cut_at && fnor.events == fnor.cut_at) ||
        (fnor.cut_in_blocking && fnor.blocking && fnor.busy)) {
        /* A partially programmed/erased destination, not an atomic fake write. */
        if (fnor.op) fnor_apply(fnor.op_n / 2u);
        longjmp(fnor_jump, 2);
    }
}
static void fnor_reset(uint8_t *mem, unsigned chip, unsigned swap)
{
    memset(&fnor, 0, sizeof fnor);
    fnor.chip = chip;
    fnor.mem = mem; fnor.pp_us = 3000; fnor.se_us = chip ? 10000 : 20000;
    fnor.suspend_us = chip ? 45 : 30;
    fnor.min_program = 100; fnor.min_erase = chip ? 200 : 100;
    fnor.byte_us = 2; fnor.swap_sus = (uint8_t)swap;
}
static void fls_cs(int high)
{
    fnor_advance(12); /* 0.5 us CS overhead in the model */
    if (!high) {
        CHECK(!fnor.selected, "NOR CS transaction cannot nest");
        fnor.selected = 1; fnor.pos = fnor.addr = 0; fnor.cmd = 0;
        return;
    }
    CHECK(fnor.selected, "NOR CS closes an open transaction");
    fnor.selected = 0; fnor.commands++;
    switch (fnor.cmd) {
    case 0x06:
        if (!fnor.busy && !fnor.suspended && !fnor.reject_wren) fnor.wel = 1;
        break;
    case 0x04: if (!fnor.busy) fnor.wel = 0; break;
    case 0x02: case 0x20:
        CHECK(fnor.wel && !fnor.busy && !fnor.suspended, "program/erase requires idle WEL, never nests");
        if (!fnor.wel || fnor.busy || fnor.suspended) break;
        fnor.op = fnor.cmd; fnor.op_addr = fnor.addr;
        fnor.op_n = fnor.op == 0x20 ? 4096u : fnor.pos - 4u;
        CHECK(fnor.op_addr >= 0x97000u && fnor.op_addr + fnor.op_n <= 0xFF000u, "operation stays outside application/loader");
        CHECK(fnor.op_n && (fnor.op != 0x02 || ((fnor.op_addr & 255u) + fnor.op_n <= 256u)), "program stays within page");
        CHECK(fnor.op != 0x20 || !(fnor.op_addr & 4095u), "erase is sector aligned");
        if (fnor.op == 0x02) { memcpy(fnor.op_data, fnor.bytes, fnor.op_n); fnor.programs++; }
        else fnor.erases++;
        fnor.erase_wrong = 0;
        if (fnor.cooperative) {
            if (fnor.op == 0x02 && fnor.wrong_programs) {
                /* Leave one requested zero bit at one: a silent, repairable
                 * program error, still obeying NOR's one-way bit changes. */
                for (uint32_t i = 0; i < fnor.op_n; i++) if (fnor.op_data[i] != 255u) {
                    fnor.op_data[i] |= (uint8_t)(fnor.op_data[i] + 1u);
                    fnor.wrong_programs--; fnor.injected_programs++; break;
                }
            }
            if (fnor.op == 0x20 && fnor.wrong_erases) {
                fnor.erase_wrong = 1; fnor.wrong_erases--; fnor.injected_erases++;
            }
        }
        fnor.min_run = fnor.op == 0x02 ? fnor.min_program : fnor.min_erase;
        fnor.remain = (fnor.op == 0x02 ? fnor.pp_us : fnor.se_us) * 24ull;
        fnor.busy = 1; fnor.resumed = fnor.ticks;
        break;
    case 0x75:
        if (fnor.busy && fnor.fail_suspends) {
            fnor.fail_suspends--; fnor.injected_suspends++; break;
        }
        if (fnor.busy && !fnor.ignore_suspend) {
            if (fnor.ticks - fnor.resumed < fnor.min_run * 24ull) fnor.bad_progress++;
            fnor.pending_suspend = fnor.ticks + fnor.suspend_us * 24ull;
            fnor.suspends++;
        }
        break;
    case 0x7A:
        if (fnor.suspended && !fnor.ignore_resume) {
            fnor.suspended = 0; fnor.busy = fnor.wel = 1;
            fnor.resumed = fnor.ticks; fnor.resumes++;
        }
        break;
    }
    fnor_event();
}
static void fls_stop(void) { fnor.stop_count++; longjmp(fnor_jump, 1); }
static void fls_tx(uint8_t b)
{
    if (fnor.spi_fail) fls_stop();
    CHECK(fnor.selected, "SPI byte requires CS");
    fnor_advance(fnor.byte_us * 24u);
    if (!fnor.pos) {
        fnor.cmd = b;
        if (b == 0x75) fnor.suspend_commands++;
        if (b == 0x7A) fnor.resume_commands++;
    }
    else if (fnor.pos < 4 && (fnor.cmd == 0x02 || fnor.cmd == 0x20 || fnor.cmd == 0x0B)) fnor.addr = fnor.addr << 8 | b;
    else if (fnor.cmd == 0x02) {
        CHECK(fnor.pos - 4u < 256u, "NOR page payload bound");
        if (fnor.pos - 4u < 256u) fnor.bytes[fnor.pos - 4u] = b;
    }
    fnor.pos++;
}
static uint8_t fls_rx(void)
{
    if (fnor.spi_fail) fls_stop();
    fnor_advance(fnor.byte_us * 24u);
    if (fnor.cmd == 0x05) return (uint8_t)(fnor.busy | fnor.wel << 1);
    if (fnor.cmd == 0x35) {
        if (!fnor.suspended) return 2; /* QE retained, never rewritten */
        return (uint8_t)(2u | (((fnor.op == 0x02) ^ fnor.swap_sus) ? 0x80u : 4u));
    }
    if (fnor.cmd == 0x0B) {
        if (fnor.busy || (fnor.suspended && (fnor.addr & (fnor.op == 0x20 ? ~4095u : ~255u)) == (fnor.op_addr & (fnor.op == 0x20 ? ~4095u : ~255u)))) fnor.bad_read++;
        CHECK(!fnor.bad_read,"NOR data read requires readable address");
        return fnor.mem[fnor.addr++];
    }
    CHECK(0, "unexpected command read"); return 0xFF;
}
static uint32_t fls_ticks(void) { fnor_advance(24); return (uint32_t)fnor.ticks; }
#define fls_step fnor_cooperative_step
#include "../firmware/hal/fm1_flash_slice.h"
#undef fls_step
static int fls_step(fls_job_t *j)
{
    fnor.steps++;
    fnor.cooperative = 1;
    int rc = fnor_cooperative_step(j);
    fnor.cooperative = 0;
    return rc;
}
static int fl_recover_ram(void) { fls_drain(); return 0; }

static int fl_slice_ram(fls_job_t *j)
{
    int rc;
    if (j->off < 0x97000u || j->off >= 0xFF000u ||
        (j->n ? (j->n > FLS_PROGRAM_BYTES || (j->off & 255u) + j->n > 256u) : (j->off & 4095u))) return -1;
    rc = fls_step(j);                  /* exact shared production transaction logic */
    CHECK(!fnor.busy && !fnor.wel, "XIP may resume only when WIP and WEL are clear");
    CHECK(rc == 1 ? fnor.suspended : !fnor.suspended, "complete and suspended cannot be confused");
    return rc;
}

/* Blocking v0.7.1 entry points from fm1_flash.h. Only the hardware backend
 * below is modeled; command ordering, timeouts and page splitting are kept. */
#ifndef FNOR_IRQ_SAVE
#define FNOR_IRQ_SAVE irq_save
#define FNOR_IRQ_RESTORE irq_restore
#endif
static uint32_t FNOR_IRQ_SAVE(void);
static void FNOR_IRQ_RESTORE(uint32_t f);
typedef int fl_saved_t;
static int fl_enter(fl_saved_t *s) { *s=0; fnor.blocking=1; return 0; }
static void fl_exit(const fl_saved_t *s) { (void)s; CHECK(!fnor.busy, "blocking writer returns ready"); fnor.blocking=0; }
static void fl_inval(uint32_t off,uint32_t n) { (void)off; (void)n; }
#define RAMINL static inline
#define RAMFN
#define FL_RANGE_OK(a,n) (((a)>=0x97000u && (a)<=0xE0000u && (n)<=0xE0000u-(a)) || ((a)>=0xFC000u && (a)<=0xFF000u && (n)<=0xFF000u-(a)))
#define T4_CNT fls_ticks()
#define fl_cs fls_cs
#define fl_tx fls_tx
#define fl_rx fls_rx
static void fl_wren(void) { fls_command(6); }
static uint8_t fl_rdsr(uint8_t cmd) { uint8_t v; fls_cs(0); fls_tx(cmd); v=fls_rx(); fls_cs(1); return v; }
static void fl_addr(uint32_t a) { fls_tx(a>>16); fls_tx(a>>8); fls_tx(a); }
RAMINL int fl_wait_ready(uint32_t max_us, uint32_t *took_us)
{
    uint32_t t0 = T4_CNT, dt;
    for (;;) {
        dt = (T4_CNT - t0) / 24u;
        if (!(fl_rdsr(0x05) & 1u)) { *took_us = dt; return 0; }
        if (dt > max_us) { *took_us = dt; return -4; }
    }
}

static RAMFN int fl_erase4k_ram(uint32_t off, uint32_t *took_us)
{
    fl_saved_t s; int rc;
    if (!FL_RANGE_OK(off, 0x1000u) || (off & 0xFFFu))
        return -1;
    if (fl_enter(&s)) return -2;
    fl_wren();
    if (!(fl_rdsr(0x05) & 2u)) rc = -3;           /* WEL did not set */
    else {
        fl_cs(0); fl_tx(0x20); fl_addr(off); fl_cs(1);
        fl_inval(off, 4096u);
        rc = fl_wait_ready(500000u, took_us);     /* generic NOR max 400 ms */
    }
    fl_exit(&s);
    return rc;
}

static RAMFN int fl_prog_ram(uint32_t off, const uint8_t *src, uint32_t n, uint32_t *took_us)
{
    fl_saved_t s; int rc; uint32_t i;
    if (!FL_RANGE_OK(off, n) ||
        n == 0 || n > 256u || ((off & 0xFFu) + n) > 256u) return -1;    /* one page, no wrap */
    if (fl_enter(&s)) return -2;
    fl_wren();
    if (!(fl_rdsr(0x05) & 2u)) rc = -3;
    else {
        fl_cs(0); fl_tx(0x02); fl_addr(off);
        for (i = 0; i < n; i++) fl_tx(src[i]);
        fl_cs(1);
        fl_inval(off, n);
        rc = fl_wait_ready(10000u, took_us);      /* generic NOR max 3 ms */
    }
    fl_exit(&s);
    return rc;
}

static RAMFN int fl_read_ram(uint32_t off, uint8_t *dst, uint32_t n)   /* 0x0B fast read */
{
    fl_saved_t s; uint32_t i;
    if (fl_enter(&s)) return -2;
    fl_cs(0); fl_tx(0x0B); fl_addr(off); fl_tx(0xFF);
    for (i = 0; i < n; i++) dst[i] = fl_rx();
    fl_cs(1);
    fl_exit(&s);
    return 0;
}

static int fl_write(uint32_t off, const uint8_t *src_ram, uint32_t n)
{
    uint32_t took;
    while (n) {
        uint32_t chunk = 256u - (off & 0xFFu);
        int rc;
        uint32_t f;
        if (chunk > n) chunk = n;
        f = FNOR_IRQ_SAVE();
        rc = fl_prog_ram(off, src_ram, chunk, &took);
        FNOR_IRQ_RESTORE(f);
        if (rc) return rc;
        off += chunk; src_ram += chunk; n -= chunk;
    }
    return 0;
}


#undef RAMINL
#undef RAMFN
#undef FL_RANGE_OK
#undef T4_CNT
#undef fl_cs
#undef fl_tx
#undef fl_rx
