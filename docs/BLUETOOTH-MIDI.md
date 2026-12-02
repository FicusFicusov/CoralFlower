# Bluetooth MIDI transport

RC27 transport with RC28 controls; device validation is pending. One BLE radio link supports channel MIDI messages, clock and transport in both directions. SysEx backup and firmware updates continue to use USB. **Phone/PC** lets a computer or phone connect to CoralFlower; **Keyboard** scans for a BLE-MIDI peripheral and connects to the selected device. Bluetooth audio and Bluetooth HID keyboards are not supported. Bluetooth is initially Off. The first enable is saved for the next power-on; the radio calibration is never started during a performance.

## Controls

Open **GLO**, turn **SELECT** to **OTG & BLE**.

- **K1 OTG** keeps the USB keyboard input mode from RC26. Off returns computer USB MIDI/audio. USB keyboards need their own power or a powered hub.
- **K2 BLE**: Off, Phone/PC (computer/phone connects to **CoralFlower XXXX**), Keyboard (FM-1 scans for BLE-MIDI keyboards).
- First enable: stop playback/release notes, wait for **BLE is saved**, then power the FM-1 off/on. If **stop play and release keys** is shown, the mode has not been saved yet. Later mode changes do not recalibrate the radio.
- In Keyboard mode, turn **K3 DEVICE** to select the name shown in the illustration. **K4 ACTION** selects Connect, Scan, Unlink or Forget; turning it does not execute anything. Hold **SAVE** for one second to perform Connect, Scan or Unlink. Releasing early, changing the choice or leaving the page cancels the hold. Only BLE-MIDI advertisers are listed. A displayed pairing code is entered on the peer when it requests one.
- Select **ACTION → Forget**, then hold **SAVE** for two seconds to forget Bluetooth pairing; musical data is untouched. If needed, also forget the FM-1 on the computer/phone.
- Output follows existing **GLO → MIDI → MIDI OUT**, clock and channel settings. Input follows **NOTES IN** and **IN CH**; these are shared with USB/TRS. One Bluetooth peer at a time, with simultaneous MIDI input/output; OTG can coexist.

The illustration shows USB and Bluetooth independently; moving note packets follow real transport counters. The emulator only previews the controls and discovery animation, never a real connection.

## Provenance

Imported from [ChoralRoot FM-1 commit 47a2d8048fb43b35a667135836bce46da7310ad9](https://github.com/Quixotic7/ChoralRootFM1/tree/47a2d8048fb43b35a667135836bce46da7310ad9), ChoralRoot v0.46. The input manifest, exact file hashes and original files are at `/Users/daniltokarev/Documents/FM-1/research/ble-midi-20261130/upstream.json` and `upstream/`. Donor stack credits Optimist `498a3ae47c4f01a6c0cc891c794f8cd2ed78cd66`, Melodee and their contributors. SPDX and copyright notices remain in each source file.

`firmware/hal/fm1_rf_cal.h` retains the Apache-2.0 notice for the JieLi-derived calibration and Charles Vestal's rewrite. Stack/glue/driver code is GPL-3.0-only where marked. **`firmware/hal/ble_rf_tables.h` is stock V15 radio register data captured by the donor, with no SPDX grant in that file; it is not relabelled GPL.** See `LICENSING.md` for the vendor-data distinction. The parent task maintains that repository licensing index.

The donor's additional `firmware/hal/fm1_vco_pick.h` helper is placed under `firmware/src/ble/` here; exact SHA-256: `7c4e66579cef5faf4d6dc609c53e215328fe3e3b34bd1299fbd117c37152898d` (1,086 bytes). Its include path is the only change in that dependency.

## Integration contract

`cf_ble.h` defines the narrow wrapper API. `cf_ble.c` is included once in the firmware unity build after storage/MIDI declarations. `CF_BLE=0` uses inert emulator UI stubs; these never claim a real connection.

Boot calls `cf_ble_boot()` with interrupts off, applies the donor supply sequence when `cf_ble_will_start()`, reports its result through `cf_ble_supplies(ok)`, and calls `cf_ble_start_boot()` immediately before enabling interrupts. Core 1 must be idle in RAM during calibration. The BLE IRQs use priority 2, below audio priority 3 and TIMER5 priority 4. Main loop calls `cf_ble_poll()`; TIMER5 calls `cf_ble_drain()`. MIDI OUT calls `cf_ble_emit()` before USB's configured-device gate.

The parent owns `midi_enqueue_at(packet, 3, timestamp_ms)`, which writes the immutable timestamp before queue publication, and `ble_midi_lost`, which releases only MIDI source 3. BLE owns its private RX and TX rings. Queue saturation fails closed instead of silently losing note-offs. The main MIDI queue being full leaves BLE events in the private ring without triggering the global overflow flag.

Mutable BLE state, calibration and PLL words use `BLE_STATE_MEMORY` in dedicated `.ble_bss`, aligned to 4 bytes. The parent linker places it in unused SRAM after retained records and explicitly zeros its linker-bounded range in `fm1_cstart`; it is **not** retained state. The 1,508-byte DMA block stays in `.pool`. Initialized `smp_passkey = BLE_NO_PASSKEY` remains ordinary `.data`. RF constants remain normal XIP `.rodata`. The crystal register ramp remains `.ram_text` and uses only RAM data while XIP is unstable. No flash music partition or loader configuration is changed by these files.

`OBJ_CFBLE` is a separate A/B object at flash `0xA0000/0xA1000` in the parent integration, excluded from musical backups. Address, role and bond keys are per-device state. Saves occur only when `cf_ble_quiet()` confirms silence and no flash/USB operation is active. Safe mode never reads or starts the radio.

Record saves copy an IRQ-consistent snapshot and remember its generation; a bond changed while flash is saving stays dirty for the next save. One peripheral bond and one keyboard bond/identity are retained. Reconnection is explicit: scan, select, connect. Resolvable private addresses are matched with the saved IRK. Forget removes both bonds; a computer/phone may also need to forget the FM-1 in its own Bluetooth settings.

Connecting has a 10-second wrapper deadline. Pairing and GATT use the donor's protocol timeouts. Disconnect keeps MIDI gates closed until the old link ends, with a 1-second local-close fallback; it never immediately enables a different role over the old live link. Queue overflow drops the old queue, requests source-3 release, terminates the old peer and shows `MIDI overflow: reconnect`. Whether a remote app releases its own voices on link loss depends on that app.

The scan table holds up to 8 BLE-MIDI advertisers, with 16-character names. Non-MIDI Bluetooth/HID devices are excluded. A disappeared selection becomes invalid (`selected >= device_count`) and cannot silently connect to a different keyboard; turn DEVICE to select again. The passkey getter returns `CF_BLE_NO_PASSKEY` unless the stack is actually waiting for peer input. LE Secure Connections-only peers are not supported by this legacy SMP stack and fail explicitly.

## Local changes to donor code

- Narrow `BLE_STATE_MEMORY` annotations on zero-initialized objects; original DMA layout and wire protocol remain intact.
- `ble_prim.c` local `fb` renamed `feedback` to avoid CoralFlower's framebuffer unity-build macro.
- `ble_att.c` skips the zero-length copy for the empty readable MIDI value, avoiding `NULL + 0` undefined behavior found by UBSan.
- VCO helper include relocated as described above. RF tables and RAM crystal-ramp logic are unchanged.
- Test runner uses UBSan with 30-second fixture deadlines. AddressSanitizer's replay executable did not complete on this host and was terminated; no ASan pass is claimed. Central fixture expectations account for DLE being disabled at 27 LL octets and wait for an actual displayed passkey before simulating typing.

## Evidence

Run `python3 tests/ble_tests.py`. Logs are under `build/ble-tests/`. `cf_ble_test.c` exercises 146 checks against the real stack and fake WL82: boot/safe mode/power acknowledgement, saved mode, timestamp rollover, shared input-queue pressure, RX/TX/realtime overflow, source-specific loss, scanning and disappearing selection, connection timeout, bonds/MITM, asynchronous role changes and save-generation races. Donor fixtures cover parsing, crypto, encrypted links, GATT, legacy pairing, wrong passkeys, pairing timeouts, Secure Connections-only rejection, RPA identity, scanning and the radio driver. RF replay matches the pinned reference for 32 trim sets.

Parent's actual RC27e target build passed the storage/memory checks: XIP 479,792 / 573,440 bytes; ordinary RAM 96,380 / 98,304; POOL 332,776 / 344,064 (11,288 free); RAMTEXT 23,488 / 24,576; retained-region total including explicitly zeroed BLE state 6,820 / 15,664. `.ble_bss` was `0x01C7C12C..0x01C7DAC4`. The parent moved a 3,840-byte CPU-only `cfb_raw` buffer to ordinary RAM; no audio buffer was reduced. These measurements precede final review; final release evidence belongs to the parent build log.

## Verification limits

Host fixtures prove protocol, glue, queue and failure behavior against a fake radio; they do not establish RF reception, phone/keyboard interoperability or unchanged real-time audio deadlines on a physical FM-1. Those require the parent task's target build and authorized device tests.

## Safety review resolution

The one independent review found two power-start issues. They were corrected: BLE startup now uses the existing `FM1_VDC14_MAX=4` (1.45 V) and `FM1_SYSVDD_MAX=14` (1.35 V), preserving a pre-existing higher rail but never selecting a higher cap. A failed initial P33 snapshot now aborts before any write; the supply model verifies no writes after any of 32 injected failures. The donor radio was exercised with different supply settings; physical compatibility at CoralFlower's retained caps is **not yet verified**. Bluetooth Off retains the previous startup path.

The final package is local only; it has not been installed on the user's FM-1 or published. Software tests and target linking do not establish real-radio reception, latency or audio/animation behavior under Bluetooth load.
