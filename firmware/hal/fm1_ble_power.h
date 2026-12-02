/* SPDX-License-Identifier: GPL-3.0-only */
/* BLE-only startup from ChoralRoot 47a2d8048 (Melodee 5e66df3).
 * Keep ordinary CoralFlower boots on their previous supply setup. Only a
 * requested radio boot uses DCDC13 with CoralFlower's existing rail caps:
 * SYSVDD <=1.35V and VDC14 <=1.45V. Never select stock's higher settings.
 * A rail already higher at entry is preserved, as in the donor. */
#pragma once
#include "fm1_power.h"
/* The stock supply setup, for a boot that starts the radio (Bluetooth On: firmware/src/cr_ble.c, HISTORY 3y240).
 * After Melodee 5e66df3 "fix(power): match stock V15 supply startup" (Kerem Kilic, GPL-3.0-only,
 * github.com/keremimo/melodee: hal/fm1_power.h, BUILDING.md "The stock supply setup"): the supply part of stock V15's
 * power_init (FM-1_015, app 0x02004F90..0x0200509A), which runs the 2.4 GHz radio on DCDC13 with VDC14 at 1.60 V. Melodee
 * 1.6.1, whose Bluetooth works on these units with both cores (3y235), applies it at every boot; ChoralRoot's ladder
 * above leaves the 1.3 V rail on its LDO and VDC14 at 1.50 V, and 3y239's unit crashed when it started the radio with
 * both cores on it. The sequence: LDO13 on, DCDC13 on, LDO13 off (stock's 1,000-pass waits), the analog words 1, 5, 6, 7,
 * 8, SYSVDD drive, VDDIOM 3.2 V, VDC14, VDDIOW 3.2 V, stock's reads 6, 5, 5, RC_250k_EN, analog keep, VDDOK_DIS,
 * register 0x17 bit 5 cleared, SYSVDD last. VDC14 and SYSVDD are stock's 7 / 15 only with FM1_POWER_STOCK_LEVELS 1;
 * by default ChoralRoot's caps hold (FM1_VDC14_MAX 5, FM1_SYSVDD_MAX 14: Charles Vestal's review) and the rest is
 * stock's. Never lowers a rail below what it found. IRQs off, core 1 not started. 1 = done, 0 = a P33 transfer timed
 * out (the sequence stops there) */
#ifndef FM1_POWER_MOCK
static inline __attribute__((always_inline)) void fm1_power_settle(void)   /* stock's delay(1000): a loop, not 1000 us */
{
    int32_t n = -1000;
    __asm__ volatile("goto 2f\n1:\n\tnop\n\t%0 += 1\n2:\n\tif (%0 != 0) goto 1b" : "+r"(n) :: "memory");
}
#endif
static int fm1_power_field(uint32_t reg, uint32_t start, uint32_t width, uint32_t value)
{
    uint32_t t = fm1_p33_timeouts, mask = ((1u << width) - 1u) << start;
    uint8_t old = fm1_p33_read(reg);
    if (fm1_p33_timeouts != t)
        return 0;
    fm1_p33_write(reg, (uint8_t)((old & ~mask) | ((value << start) & mask)));
    return fm1_p33_timeouts == t;
}
static int fm1_ble_power_start(void)
{
    uint32_t t = fm1_p33_timeouts, vdc14, sysvdd;
    fm1_power_record();
    if (fm1_p33_timeouts != t)
        return 0;                              /* no writes after an incomplete supply snapshot */
    vdc14 = FM1_VDC14_MAX;
    sysvdd = FM1_SYSVDD_MAX;
    if (vdc14 < fm1_power.boot[FM1_RAIL_VDC14])
        vdc14 = fm1_power.boot[FM1_RAIL_VDC14];
    if (sysvdd < fm1_power.boot[FM1_RAIL_SYSVDD])
        sysvdd = fm1_power.boot[FM1_RAIL_SYSVDD];
#define FM1_PS_STEP(op) do { op; if (fm1_p33_timeouts != t) return 0; } while (0)
#define FM1_PS_FIELD(r, s, w, v) do { if (!fm1_power_field(r, s, w, v)) return 0; } while (0)
    FM1_PS_FIELD(0x00u, 2, 1, 1);                  /* LDO13 on during the handover */
    fm1_power_settle();
    FM1_PS_FIELD(0x00u, 3, 1, 1);                  /* DCDC13 on */
    fm1_power_settle();
    FM1_PS_FIELD(0x00u, 2, 1, 0);                  /* LDO13 off */
    fm1_power_settle();
    FM1_PS_STEP(fm1_p33_write(0x01u, 0x20));
    FM1_PS_STEP(fm1_p33_write(0x05u, 0x40));
    FM1_PS_STEP(fm1_p33_write(0x06u, (uint8_t)(0x08u | (fm1_power.boot[FM1_RAIL_VDC14] > 4u ?
                                                       fm1_power.boot[FM1_RAIL_VDC14] : 4u))));   /* stock 0x0C: never
                                                                    * below the level found (a soft reset's) */
    FM1_PS_STEP(fm1_p33_write(0x07u, 0xA5));
    FM1_PS_STEP(fm1_p33_write(0x08u, 0x96));
    FM1_PS_FIELD(0x09u, 4, 1, 1);                  /* SYSVDD drive */
    FM1_PS_FIELD(0x05u, 0, 3, 4);                  /* VDDIOM 3.2 V */
    FM1_PS_FIELD(0x06u, 0, 3, vdc14);              /* VDC14: stock 7 (1.60 V), capped 5 (1.50 V) */
    FM1_PS_FIELD(0x05u, 4, 2, 3);                  /* VDDIOW 3.2 V */
    FM1_PS_STEP((void)fm1_p33_read(0x06u));        /* (stock's reads, kept in place) */
    FM1_PS_STEP((void)fm1_p33_read(0x05u));
    FM1_PS_STEP((void)fm1_p33_read(0x05u));
    FM1_PS_STEP(fm1_p33_or(0x00u, 0x80));          /* RC_250k_EN */
    FM1_PS_FIELD(0x16u, 0, 6, 0);                  /* analog keep */
    FM1_PS_STEP(fm1_p33_or(0x02u, 0x40));          /* VDDOK_DIS */
    FM1_PS_STEP(fm1_p33_and(0x17u, 0xDF));
    FM1_PS_FIELD(0x09u, 0, 4, sysvdd);             /* SYSVDD last: stock 15 (1.38 V), capped 14 (1.35 V) */
#undef FM1_PS_FIELD
#undef FM1_PS_STEP
    fm1_power.now[FM1_RAIL_VDC14] = (uint8_t)vdc14;
    fm1_power.now[FM1_RAIL_SYSVDD] = (uint8_t)sysvdd;
    fm1_delay_us(1000);
    return 1;
}

