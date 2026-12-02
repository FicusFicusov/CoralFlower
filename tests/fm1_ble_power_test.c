/* SPDX-License-Identifier: GPL-3.0-only */
/* Capped radio power sequence on a register model; not an electrical test. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#define FM1_POWER_MOCK 1
static uint8_t regs[256];
static uint32_t fm1_p33_timeouts, operations, fail_at, delays, writes_after_failure;
static int op(void) { if (++operations == fail_at) { fm1_p33_timeouts++; return 0; } return 1; }
static uint8_t fm1_p33_read(uint32_t r) { return op() ? regs[r] : 0; }
static void fm1_p33_write(uint32_t r, uint8_t v) { writes_after_failure += !!fm1_p33_timeouts; if (op()) regs[r] = v; }
static void fm1_p33_or(uint32_t r, uint8_t v) { writes_after_failure += !!fm1_p33_timeouts; if (op()) regs[r] |= v; }
static void fm1_p33_and(uint32_t r, uint8_t v) { writes_after_failure += !!fm1_p33_timeouts; if (op()) regs[r] &= v; }
static void fm1_delay_us(uint32_t us) { delays += us; }
static void fm1_power_settle(void) { delays++; }
#include "../firmware/hal/fm1_ble_power.h"
static void reset(uint32_t vdc, uint32_t sys)
{
    memset(regs, 0, sizeof regs); memset(&fm1_power, 0, sizeof fm1_power);
    regs[6] = (uint8_t)vdc; regs[9] = (uint8_t)sys;
    operations = fm1_p33_timeouts = fail_at = delays = writes_after_failure = 0;
}
int main(void)
{
    reset(3, 11); assert(fm1_ble_power_start());
    assert((regs[6] & 7) == 4 && (regs[9] & 15) == 14);
    assert((regs[0] & 12) == 8 && delays >= 1000);
    uint32_t n = operations;
    for (uint32_t i = 1; i <= n; i++) {
        reset(3, 11); fail_at = i;
        assert(!fm1_ble_power_start() && fm1_p33_timeouts == 1);
        assert(!writes_after_failure);
        assert(operations <= n + 1); /* bounded on every failed P33 operation */
    }
    reset(7, 15); assert(fm1_ble_power_start());
    assert((regs[6] & 7) == 7 && (regs[9] & 15) == 15); /* never lowers an existing rail */
    printf("PASS radio supply: caps, DCDC handover, %u bounded failure points, existing rails\n", n);
    return 0;
}
