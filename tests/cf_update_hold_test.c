/* SPDX-License-Identifier: GPL-3.0-only */
/* The same program must fail on rc17: its first fresh triple press after a
 * main-loop gap goes into ROM USB boot. Only the final continuous hold may go. */
#include "../tools/emu/web/emu_web.c"
#include <assert.h>

static unsigned handover_expected;
static void check_handover(void)
{
    if (!handover_expected) {
        fputs("FAIL update handover after a short or unobserved hold\n", stderr);
        _Exit(1);
    }
    puts("PASS only the continuous 5 s hold entered update mode");
}
static void scan(uint32_t ms, uint32_t buttons, int poll)
{
    emu_hal.buttons = buttons;
    emu_fw_tick(ms);
    if (poll) cr_update_poll();
}

int main(void)
{
    web_boot();
    unsetenv("EMU_STUB");
    atexit(check_handover);
    uint32_t home = 1u << panel.btn[B_HOME];
    uint32_t all = home | (1u << panel.btn[B_OCTDN]) | (1u << panel.btn[B_OCTUP]);
    scan(1000, 0, 1);
    /* The main loop last saw no buttons ~9.8 s ago. HOME joined just now. */
    scan(10796, all & ~home, 0);
    scan(10800, all, 1);
    assert(!crb_upd.left);
    scan(11800, 0, 1);

    /* Holding throughout a main-loop gap does not skip the countdown. */
    scan(12000, all, 1);
    scan(19500, all, 1);
    assert(!crb_upd.left);
    for (uint32_t ms = 19600; ms <= 22200; ms += 100) scan(ms, all, 1);
    assert(crb_upd.left > 0);
    /* Release/repress between two UI polls: the scanner observed both. */
    scan(22230, all & ~home, 0);
    scan(22260, all, 1);
    assert(!crb_upd.left);
    scan(22400, 0, 1);

    /* OCT- was already down when the scanner's tick timestamp wrapped.
     * The countdown belongs to the five seconds all three are held. */
    uint32_t early = 1u << panel.btn[B_OCTDN];
    scan(23000, early, 1);
    uint32_t wrapped = 23000u + UINT32_MAX / (1000u * FM1_TICKS_PER_US) - 3000u;
    for (uint32_t dt = 0; dt <= 4900u; dt += 100u)
        scan(wrapped + dt, all, 1);
    assert(crb_upd.left == 1);
    scan(wrapped + 4910u, 0, 1);

    /* A held gesture crossing both the millisecond and TIMER4 wrap still works. */
    uint32_t start = 0xfffff800u;
    fm1_ms = start - 100u;
    scan(start - 100u, 0, 1);
    for (uint32_t dt = 0; dt < 5000u; dt += 100u) scan(start + dt, all, 1);
    handover_expected = 1;
    scan(start + 5000u, all, 1);
    fputs("FAIL continuous 5 s hold never handed over\n", stderr);
    return 1;
}
