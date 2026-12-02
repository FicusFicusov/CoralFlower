/* SPDX-License-Identifier: GPL-3.0-only */
/* Transient USB role. The emulator previews controls, not physical USB. */
#ifndef CF_USB_HOST_H
#define CF_USB_HOST_H
static uint32_t cf_usb_host_wanted(void);
static uint32_t cf_usb_host_connected(void);
static uint32_t cf_usb_host_events(void);
static void cf_usb_host_set(uint32_t want);
static const char *cf_usb_host_status(void);
static int cf_usb_host_busy(void);
static int cf_usb_host_abort(void);
static void cf_usb_host_task(uint32_t now);
#endif
