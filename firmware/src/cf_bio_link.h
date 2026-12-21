/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef CF_BIO_LINK_H
#define CF_BIO_LINK_H
/* Published by the USB host only after the MIDI interface is configured. */
static volatile uint8_t cf_bio_link;
static volatile uint32_t cf_bio_session;
/* RAM diagnostics since power-on. Do not persist notes or sensor values. */
static volatile uint8_t cf_bio_received;
/* Last Biotron session, retained across the cable swap to a computer.
 * No pitches, velocities or sensor readings in the diagnostic report. */
static volatile struct {
    uint32_t start, end, last_note;
    uint32_t notes, controls, roots, attacks;
    /* Automatic guide only. I = intro, 1 = first page sent to LCD,
     * S = skipped intro, H = HOME, F = finished, B = another panel button. */
    uint8_t guide;
} cf_bio_stats;
#endif
