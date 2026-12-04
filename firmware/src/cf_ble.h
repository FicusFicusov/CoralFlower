/* SPDX-License-Identifier: GPL-3.0-only */
/* CoralFlower BLE-MIDI. Implementation/provenance: docs/BLUETOOTH-MIDI.md. */
#pragma once
#include <stdint.h>

#ifndef CF_BLE
#ifdef CF_UNIT
#define CF_BLE 1             /* physical unit; emulator overrides before including this header */
#else
#define CF_BLE 0
#endif
#endif
enum { CF_BLE_OFF, CF_BLE_VISIBLE, CF_BLE_KEYBOARD };
#define CF_BLE_NO_PASSKEY 0xFFFFFFFFu
static void cf_ble_boot(void);
static void cf_ble_start_boot(void);
static void cf_ble_poll(void);
static void cf_ble_drain(void);
static int cf_ble_emit(uint32_t pkt);
static int cf_ble_running(void);
static int cf_ble_will_start(void);
static void cf_ble_supplies(int ok);
static int cf_ble_set(uint32_t mode);
static uint32_t cf_ble_mode(void);
static void cf_ble_status(char *out, uint32_t n);
static void cf_ble_scan(void);
static uint32_t cf_ble_device_count(void);
static void cf_ble_device_name(uint32_t index, char *out, uint32_t n);
static void cf_ble_select(int delta);
static uint32_t cf_ble_selected(void);
static int cf_ble_connect(void);
static void cf_ble_disconnect(void);
static void cf_ble_forget(void);
static int cf_ble_ready(void);
static int cf_ble_peer_connected(void);
static int cf_ble_peer_name(char *out, uint32_t n);
static uint32_t cf_ble_free_seconds(void);
static uint32_t cf_ble_events_in(void);
static uint32_t cf_ble_events_out(void);
static uint32_t cf_ble_passkey(void);
#if CF_BLE
static int cf_ble_quiet(void); /* parent: no sounding voices, recording/playback or other flash operation */
#define BLE_API static
#define BLE_DEVICE_NAME "CoralFlower"
#define BLE_CENTRAL 1
#define FELUCCA_BLE_BOND 1
/* 0.8: MIDI only over an encrypted link. A phone or a Mac then pairs on its first connection, keeps the FM-1 as a
 * known device and reconnects it by itself each time it is switched on (iOS 16 / macOS 13 reconnect paired BLE-MIDI
 * peripherals). Without it the FM-1 never paired, and the system's own Bluetooth MIDI connection (GarageBand,
 * Audio MIDI Setup) did not take it on the owner's iPhone or on the Mac. Every peer keeps its own key, made from one
 * secret (ble_host.c ble_host_new_key): a Mac and an iPhone both stay paired */
#define BLE_MIDI_NEED_ENC 1
#ifndef BLE_DIAG
#define BLE_DIAG 0
#endif
#ifndef BLE_STATE_MEMORY
#define BLE_STATE_MEMORY __attribute__((section(".ble_bss"), aligned(4)))
#endif
#ifndef BLE_DMA_MEMORY
#define BLE_DMA_MEMORY __attribute__((section(".pool"), aligned(4)))
#endif
#ifndef FM1_RF_CAL_MEMORY
#define FM1_RF_CAL_MEMORY BLE_STATE_MEMORY
#endif
/* The RF program stays in normal XIP .rodata, never a musical resource bank. */
#ifndef BLE_RF_RES
#define BLE_RF_RES
#endif
#define BLE_LL_MAX_OCTETS 27u
#define BLE_BARRIER() RING_PUBLISH()
#include "ble/ble.h"
#include "ble/ble_vm.h"
#endif
