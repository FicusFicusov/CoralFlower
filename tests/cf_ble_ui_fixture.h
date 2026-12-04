/* SPDX-License-Identifier: GPL-3.0-only */
/* Explicit panel-test radio model, never compiled into device/normal emulator. */
static struct { uint32_t mode, running, ready, selected, count, connect, scan, unlink, forget; } bt_model;
static uint32_t bt_model_passkey = CF_BLE_NO_PASSKEY;
static const char *bt_model_status, *bt_model_name;
static uint32_t bt_model_free_until;
static uint8_t bt_model_peer;
static void cf_ble_boot(void) {}
static void cf_ble_start_boot(void) {}
static void cf_ble_poll(void) {}
static void cf_ble_drain(void) {}
static int cf_ble_emit(uint32_t p) { (void)p; return 0; }
static int cf_ble_running(void) { return bt_model.running; }
static int cf_ble_will_start(void) { return 0; }
static void cf_ble_supplies(int ok) { (void)ok; }
static int cf_ble_set(uint32_t mode) { bt_model.mode = mode; return 1; }
static uint32_t cf_ble_mode(void) { return bt_model.mode; }
static void cf_ble_status(char *out, uint32_t n)
{ if (bt_model_status) { cfbl_copy(out, bt_model_status, n); return; } cfbl_copy(out, !bt_model.running ? "Restart to enable Bluetooth" : bt_model.ready ? "Connected: MIDI IN + OUT" :
    bt_model.mode == CF_BLE_VISIBLE ? "CoralFlower 1234" : "Choose DEVICE; hold SAVE", n); }
static void cf_ble_scan(void) { bt_model.scan++; }
static uint32_t cf_ble_device_count(void) { return bt_model.count; }
static void cf_ble_device_name(uint32_t i, char *out, uint32_t n) { cfbl_copy(out, i ? "Keys Two" : "My MIDI Keys", n); }
static void cf_ble_select(int delta) { bt_model.selected = delta > 0 ? 1u : 0u; }
static uint32_t cf_ble_selected(void) { return bt_model.selected; }
static int cf_ble_connect(void) { bt_model.connect++; bt_model.ready = 1; return 1; }
static void cf_ble_disconnect(void)
{
    bt_model.unlink++;
    if (bt_model.mode == CF_BLE_VISIBLE && bt_model_peer) bt_model_free_until = fm1_ms + 30000u;
    bt_model.ready = bt_model_peer = 0;
    bt_model_name = 0;
}
static void cf_ble_forget(void) { bt_model.forget++; }
static int cf_ble_ready(void) { return bt_model.ready; }
static uint32_t cf_ble_events_in(void) { return 0; }
static uint32_t cf_ble_events_out(void) { return 0; }
static uint32_t cf_ble_passkey(void) { return bt_model_passkey; }

static int cf_ble_peer_connected(void)
{ return bt_model.running && bt_model.mode == CF_BLE_VISIBLE && bt_model_peer; }
static uint32_t cf_ble_free_seconds(void)
{
    int32_t left = (int32_t)(bt_model_free_until - fm1_ms);
    return bt_model.mode == CF_BLE_VISIBLE && bt_model_free_until && left > 0 ? ((uint32_t)left + 999u) / 1000u : 0u;
}
static int cf_ble_peer_name(char *out, uint32_t n)
{
    cfbl_copy(out, bt_model_name ? bt_model_name : "", n);
    return cf_ble_peer_connected() && bt_model_name && bt_model_name[0];
}
#ifdef CF_BLE_UI_HEADLESS
/* Explicit screenshot-only radio states; ordinary emulators never compile this. */
void web_ble_fixture(const char *state)
{
    bt_model.running = 1;
    bt_model.mode = CF_BLE_VISIBLE;
    bt_model_peer = bt_model.ready = strcmp(state, "waiting") != 0;
    bt_model_free_until = 0;
    bt_model_name = !strcmp(state, "mac") ? "MacBook Pro" :
                    !strcmp(state, "long") ? "WWWWWWWWWWWWWWWWWWWW" : 0;
}
#endif
