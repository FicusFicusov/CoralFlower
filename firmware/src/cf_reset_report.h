/* SPDX-License-Identifier: GPL-3.0-only */
/* Previous application run, one boot deep. Only this tagged word survives reset.
 * An interrupted startup leaves it invalid until the new run owns its breadcrumb. */
#pragma once

enum { CF_PATH_UNKNOWN, CF_PATH_RUNNING, CF_PATH_INTENTIONAL, CF_PATH_FAULT };
#define CF_PATH_TAG 0x43525000u
static volatile uint32_t cf_reset_marker __attribute__((section(".noinit")));
static struct {
    uint32_t rst_src;
    uint8_t p3_rst, p3_ok, previous_path;
} cf_reset;

static uint32_t cf_reset_take_marker(void)
{
    uint32_t marker = cf_reset_marker;
    cf_reset_marker = 0;
    return marker;
}

static void cf_reset_capture(uint32_t p3, uint32_t src, int p3_ok, uint32_t marker)
{
    cf_reset.rst_src = src;
    cf_reset.p3_rst = (uint8_t)p3;
    cf_reset.p3_ok = (uint8_t)p3_ok;
    cf_reset.previous_path = CF_PATH_UNKNOWN;
    /* Only a known warm source and a marker written by this instrumentation
     * justify attributing retained RAM to a previous app. Keep mixed rails,
     * unknown bits and a P33 timeout visible in the raw fields. */
    if (p3_ok && !(p3 & ~(BG_P3_WDT | BG_P3_SOFT)) && (p3 || (src & 0x20u)) &&
        marker >= CF_PATH_TAG + CF_PATH_RUNNING && marker <= CF_PATH_TAG + CF_PATH_FAULT)
        cf_reset.previous_path = (uint8_t)(marker - CF_PATH_TAG);
}
