/* SPDX-License-Identifier: GPL-3.0-only */
/* Actual USB output boundary: Bluetooth works without a configured USB host. */
#include <stdint.h>
#include <assert.h>
static uint32_t emitted, last_packet;
static int cf_ble_emit(uint32_t pkt) { emitted++; last_packet = pkt; return 1; }
#define CF_BLE 1
#define main usb_protocol_suite_main
#include "cf_usb_audio_protocol_test.c"
#undef main
int main(void)
{
    uint32_t note = 9u | 0x90u << 8 | 60u << 16 | 100u << 24;
    usb.config = 0;
    midi_out_event(note);
    assert(emitted == 1 && last_packet == note && mo_w == 0);
    usb.config = 1;
    midi_out_event(note);
    assert(emitted == 2 && mo_w == 1 && midi_out_q[0] == note);
    mo_w = MQ; mo_r = 0; /* a full USB ring must not block Bluetooth */
    midi_out_event(0x0fu | 0xf8u << 8);
    assert(emitted == 3 && last_packet == (0x0fu | 0xf8u << 8) && mo_w == MQ);
    fm1_ms = 100;
    assert(midi_enqueue_at(note, 3, 92));
    assert(mi_w == 1 && midi_in_source[0] == 3 && midi_in_ms[0] == 92);
    puts("PASS BLE/USB bridge: unplugged, connected, USB-full output and received timestamp");
    return 0;
}
