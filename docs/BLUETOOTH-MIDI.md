# Bluetooth MIDI transport

Port from `codex/rc25-snapshot` into the existing `codex/ble` 0.7.2 line. Validated on the owner's unit on 2026-12-03 (rc52): it advertises as **CoralFlower XXXX** with the BLE-MIDI service, a Mac connects without pairing, and MIDI flows both ways. One BLE radio link supports channel MIDI messages, clock and transport in both directions. SysEx backup and firmware updates continue to use USB. **Phone/PC** lets a computer or phone connect to CoralFlower; **Keyboard** scans for a BLE-MIDI peripheral and connects to the selected device. Bluetooth audio and Bluetooth HID keyboards are not supported. Bluetooth is initially Off. Since 0.8 the radio starts at every power-on, Off included, and stays silent while Off; K2 turns it on at once, without a restart. The radio calibration is never started during a performance.

## Controls

Open **GLO**, turn **SELECT** to **OTG & BLE**.

- **K1 OTG** keeps this branch's USB keyboard input mode. Off returns computer USB MIDI/audio. USB keyboards need their own power or a powered hub.
- **K2 BLE**: Off, Phone/PC (computer/phone connects to **CoralFlower XXXX**), Keyboard (FM-1 scans for BLE-MIDI keyboards).
- K2 works at once: the radio started at power-on. Only a boot that did not start the radio (a failed boot) shows **BLE is saved**: then power the FM-1 off/on. If **stop play and release keys** is shown, the mode has not been saved yet. Mode changes never recalibrate the radio.
- In Keyboard mode, turn **K3 DEVICE** to select the name shown in the illustration. **K4 ACTION** selects Connect, Scan, Unlink or Forget; turning it does not execute anything. Hold **SAVE** for one second to perform Connect, Scan or Unlink. Releasing early, changing the choice or leaving the page cancels the hold. Only BLE-MIDI advertisers are listed. A displayed pairing code is entered on the peer when it requests one.
- Select **ACTION → Forget**, then hold **SAVE** for two seconds to forget Bluetooth pairing; musical data is untouched. If needed, also forget the FM-1 on the computer/phone.
- Output follows existing **GLO → MIDI → MIDI OUT**, clock and channel settings. Input follows **NOTES IN** and **IN CH**; these are shared with USB/TRS. One Bluetooth peer at a time, with simultaneous MIDI input/output; OTG can coexist.
- Clock in over Bluetooth: Clock, Start, Stop, Continue and Song Position wait until their sender's timestamp plus 20 ms (`firmware/src/cf_out.c` `cf_bcq`), so the steps they drive stay evenly spaced instead of following the 7.5–15 ms connection-event bursts; notes are not delayed. `tests/cf_clock_test.c ble BPM` checks it.

The illustration shows USB and Bluetooth independently; moving note packets follow real transport counters. The emulator only previews the controls and discovery animation, never a real connection.

## Provenance

Imported from [ChoralRoot FM-1 commit 47a2d8048fb43b35a667135836bce46da7310ad9](https://github.com/Quixotic7/ChoralRootFM1/tree/47a2d8048fb43b35a667135836bce46da7310ad9), ChoralRoot v0.46. The input manifest, exact file hashes and original files are at `/Users/daniltokarev/Documents/FM-1/research/ble-midi-20261130/upstream.json` and `upstream/`. Donor stack credits Optimist `498a3ae47c4f01a6c0cc891c794f8cd2ed78cd66`, Melodee and their contributors. SPDX and copyright notices remain in each source file.

`firmware/hal/fm1_rf_cal.h` retains the Apache-2.0 notice for the JieLi-derived calibration and Charles Vestal's rewrite. Stack/glue/driver code is GPL-3.0-only where marked. **`firmware/hal/ble_rf_tables.h` is stock V15 radio register data captured by the donor. Its existing GPL header does not establish permission from M-VAVE for those data.** See `LICENSING.md` for the vendor-data distinction. The BLE provenance is also recorded in that licensing index.

The donor's additional `firmware/hal/fm1_vco_pick.h` helper is placed under `firmware/src/ble/` here; exact SHA-256: `7c4e66579cef5faf4d6dc609c53e215328fe3e3b34bd1299fbd117c37152898d` (1,086 bytes). Its include path is the only change in that dependency.

## Integration contract

`cf_ble.h` defines the narrow wrapper API. `cf_ble.c` is included once in the firmware unity build after storage/MIDI declarations. `CF_BLE=0` uses inert emulator UI stubs; these never claim a real connection. The physical unit defaults to `CF_BLE=1` through `cf_ble.h`, included by `usb.c`; `main.c` includes the implementation after all dependencies. This keeps `coralflower.c` unchanged. The emulator sets `CF_BLE=0` before including the wrapper header.

Boot calls `cf_ble_boot()` with interrupts off, applies the donor supply sequence when `cf_ble_will_start()`, reports its result through `cf_ble_supplies(ok)`, and calls `cf_ble_start_boot()` immediately before enabling interrupts. Core 1 must be idle in RAM during calibration. The BLE IRQs use priority 2, below audio priority 3 and TIMER5 priority 4. Main loop calls `cf_ble_poll()`; TIMER5 calls `cf_ble_drain()`. MIDI OUT calls `cf_ble_emit()` before USB's configured-device gate.

The instrument owns `midi_enqueue_at(packet, 3, timestamp_ms)`, which writes the immutable timestamp before queue publication, and `ble_midi_lost`, which releases only MIDI source 3. BLE owns its private RX and TX rings. Queue saturation fails closed instead of silently losing note-offs. The main MIDI queue being full leaves BLE events in the private ring without triggering the global overflow flag.

Mutable BLE state, calibration and PLL words use `BLE_STATE_MEMORY` in dedicated `.ble_bss`, aligned to 4 bytes. The linker places it in unused SRAM after retained records and explicitly zeros its linker-bounded range in `fm1_cstart`; it is **not** retained state. The 1,508-byte DMA block stays in `.pool`. Initialized `smp_passkey = BLE_NO_PASSKEY` remains ordinary `.data`. RF constants remain normal XIP `.rodata`. The crystal register ramp remains `.ram_text` and uses only RAM data while XIP is unstable. No flash music partition or loader configuration is changed by these files.

`OBJ_CFBLE` is a separate A/B object at flash `0xA0000/0xA1000` in this integration, excluded from musical backups. Address, role and bond keys are per-device state. Saves occur only when `cf_ble_quiet()` confirms silence and no flash/USB operation is active. Safe mode never reads or starts the radio.

Record saves copy an IRQ-consistent snapshot and remember its generation; a bond changed while flash is saving stays dirty for the next save. One peripheral bond and one keyboard bond/identity are retained. Reconnection is explicit: scan, select, connect. Resolvable private addresses are matched with the saved IRK. Forget removes both bonds; a computer/phone may also need to forget the FM-1 in its own Bluetooth settings.

Connecting has a 10-second wrapper deadline. Pairing and GATT use the donor's protocol timeouts. Disconnect keeps MIDI gates closed until the old link ends, with a 1-second local-close fallback; it never immediately enables a different role over the old live link. Queue overflow drops the old queue, requests source-3 release, terminates the old peer and shows `MIDI overflow: reconnect`. Whether a remote app releases its own voices on link loss depends on that app.

The scan table holds up to 8 BLE-MIDI advertisers, with 16-character names. Non-MIDI Bluetooth/HID devices are excluded. A disappeared selection becomes invalid (`selected >= device_count`) and cannot silently connect to a different keyboard; turn DEVICE to select again. The passkey getter returns `CF_BLE_NO_PASSKEY` unless the stack is actually waiting for peer input. LE Secure Connections-only peers are not supported by this legacy SMP stack and fail explicitly.

## Local changes to donor code

- Narrow `BLE_STATE_MEMORY` annotations on zero-initialized objects; original DMA layout and wire protocol remain intact.
- `ble_prim.c` local `fb` renamed `feedback` to avoid CoralFlower's framebuffer unity-build macro.
- `ble_att.c` skips the zero-length copy for the empty readable MIDI value, avoiding `NULL + 0` undefined behavior found by UBSan.
- VCO helper include relocated as described above. RF tables and RAM crystal-ramp logic are unchanged.
- Test runner uses UBSan with 30-second fixture deadlines. AddressSanitizer's replay executable did not complete on this host and was terminated; no ASan pass is claimed. Central fixture expectations account for DLE being disabled at 27 LL octets and wait for an actual displayed passkey before simulating typing.

## Changed files

Only the requested paths changed: 12 existing files edited and 60 files added.

| Area | Paths |
| --- | --- |
| BLE stack and integration | `firmware/src/ble/` (34 files), `firmware/src/cf_ble.c`, `firmware/src/cf_ble.h` |
| Radio HAL | `firmware/hal/ble_rf_tables.h`, `fm1_ble.h`, `fm1_ble_power.h`, `fm1_ble_rf.h`, `fm1_rf_cal.h` |
| Boot, MIDI and settings | `firmware/src/main.c`, `usb.c`, `cf_out.c`, `storage.c` |
| GLOBAL page | `firmware/src/cf_views.c`, `cf_ui.c`, `cf_screens.c` |
| Build and preview | `firmware/app.ld`, `tools/build.py`, `tools/emu/emu_firmware.h` |
| Tests and CI | `tests/ble_*`, `tests/cf_ble_*`, `tests/fm1_ble_power_test.c`, `tests/fixtures/ble_rf_exec_reference.h`, `.github/workflows/check.yml` |
| Documentation | `docs/BLUETOOTH-MIDI.md`, `LICENSING.md` |

`firmware/hal/fm1_lcd_hw.h` was not changed: its donor change is a display-wait optimization, not a radio dependency. `fm1_cpu1.h` and `fm1_cpu1.S` were not changed for the reasons below.

## Port boundaries and scheduling

No hunk from `fm1_cpu1.h` or `fm1_cpu1.S` was needed or copied. The existing `fm1_c1_main` is already in `.c1_text`; its polling helper is always inlined. At radio startup global interrupts are still disabled, no audio job has been posted, and core 1 remains in that RAM loop. Its existing disabled interrupt bank and the BLE HAL's core-0 IRQ attachment already provide the required routing. Core-1 audio, stack placement, profiling, effects, engines, framebuffer and flora remain unchanged.

- **Off at boot (0.8):** the supply sequence, calibration and baseband start run as for an enabled boot, then the link layer stays off: no advertising, no scanning. `TIMER5` reads only `cfbl.drain_work`; the main loop reads only `cfbl.poll_work`. Both are zero once the record is saved. K2 enables the started radio live. The donor (and 0.7.2 test builds) instead skipped the radio on an Off boot, so enabling needed a restart. Measured on the unit (rc52, pattern A by MIDI clock at 128 BPM): advertising 98–104 % of a half, 2–5 late halves a second; connected with MIDI out flowing 100–107 %, 3–5; Bluetooth Off 100–108 %, 2–4.
- **Switching to Off:** queued source-3 notes are released, an existing link terminates, and the setting is saved during silence. Those necessary transitions keep the work flags set temporarily; they clear after completion. Radio supply settings are not restored while performing. Forget on an Off boot saves pairing removal without starting or attaching the radio.
- **Startup:** supply setup precedes core-1 startup. Calibration and baseband startup run once, after TIMER5 setup and before global interrupts are enabled. Live mode changes never recalibrate.
- **Radio operation:** core-0 IRQ 29 (RX) and IRQ 45 (event), priority 2, below audio priority 3 and TIMER5 priority 4. These are packet/event driven, not audio callbacks. Advertising interval is 100 ms; scanning interval is 40 ms with a 37.5 ms window. Central connections request 11.25 ms; peripheral requests exactly 11.25 ms, with a 15 ms fallback after rejection and a 2-second supervision timeout for both requests. While Bluetooth audio streams, the peripheral requests 30–45 ms with the same 2-second timeout and zero latency; when audio stops, the fast request and fallback apply again. A link the central already runs at 11.25 ms or faster is kept. The actual connection interval is negotiated with the peer.
- **Main loop:** `cf_ble_poll` runs once per loop iteration while work is pending; there is no fixed period. It manages scan results, timeouts, role transitions and quiet-time persistence. Scan ageing is checked once per second.
- **TIMER5:** up to every 100 microseconds, `cf_ble_drain` transfers at most 64 queued input events. It is skipped while nested in audio, and when USB servicing owns the shared endpoint. It performs no RF calibration or packet processing.
- **Audio interrupt:** `cf_ble_emit` only queues outgoing MIDI with a timestamp. Radio packets are handled by the lower-priority BLE IRQs. Existing source ownership releases only BLE-held notes on disconnection.

Outgoing MIDI is also packed into the software link-layer queue at the end of a connection RX interrupt, immediately before `hw_tx_service`. A note queued before that RX can therefore reach the hardware TX buffers in the same interrupt and transmit at the next connection event: roughly 1–2 intervals from enqueue, versus 2–3 with end-of-event packing alone. The end-of-event call remains; both peripheral notifications and central Write Without Response use the new path. Hardware TX loading still occurs only in the RX service, after both RX buffers.

`BLE_MIDI_PER_EVENT` remains two packets **per call**, including each RX preparation and the retained event-end call. With the default MTU of 247, one extra call packs at most two ATT packets and copies at most 502 bytes, including L2CAP headers, into the software TX ring. CoralFlower's output queues hold 64 ordinary and 16 realtime MIDI events; an empty queue returns after the guards and peek. No extra encryption stage is added: AES-CCM remains in the existing TX service. These are code bounds, not measured execution times; RX interrupt microseconds, the negotiated interval, and Mac arrival latency require another measurement on the FM-1.

## RAM code inventory

The port adds exactly one RAM function: `fm1_rf_burst_run` in `firmware/hal/fm1_ble_rf.h`, section `.ram_text`. It executes crystal-register writes while flash access is unstable. Its arguments and diagnostic state are RAM data; its C body has no calls. An isolated ARM Cortex-M3 build using `clang -target armv7m-none-eabi -Os -fno-builtin` produces **50 bytes**, with no call instruction. This is a host-side estimate using another instruction set, **not a pi32v2 size or proof**.

No new `RAMINL`, `.c1_text`, core-1 wait function or stack allocation is introduced. Ordinary `FM1_INLINE` helpers have no RAM section attribute. The existing `.ram_text` no-`call` check and 24,576-byte linker region remain. The build additionally verifies the crystal-ramp symbol lies before `_c1_start` in the RAM code region, and checks `.ble_bss` remains below protected boot records.

The DMA block remains 1,508 bytes in `.pool`; BLE zero-initialized state is in `.ble_bss`, explicitly cleared every boot. These are data, not RAM code. **Actual pi32v2 RAMTEXT/XIP/RAM/POOL sizes and remaining headroom must be checked by the unit CI build.** No donor build measurements are presented as measurements of this port.

## Checks on this port

Local checks on 2026-12-02, without ASan or UBSan:

| Check | Observed result |
| --- | --- |
| Donor `tests/ble_tests.py` cases | 13/13 fixtures passed; protocol, crypto, pairing, central/peripheral, scan and fake radio |
| `tests/ble_rf_replay_test.py` | Same transactions, registers and counters as the pinned reference for 32 trim sets |
| `cf_ble_test` | 162 checks passed, including default-Off inactivity, Forget while Off, save-generation races, disconnect and mode changes |
| `cf_ble_integration_test` | direct, roots, keys, ui, storage all passed |
| `cf_ble_ui_test` | labels, selection, SAVE hold, cancellation, one-shot Forget and Phone/PC mode passed |
| `cf_ble_usb_bridge_test` | unplugged, connected and full USB output; receive timestamps passed |
| `fm1_ble_power_test` | caps, DCDC handover, all 32 failure points and preserved existing rails passed |
| Requested USB-host integration command | ui, direct, shared, roots, keys, gates all passed |
| Requested `usb_host_test` command | all OK |
| Requested USB audio protocol command | 14,433,272 checks, zero failures |
| Requested headless emulator command | compiled successfully |
| Additional Off emulator audio comparison | HEAD versus port: identical 472,796-byte WAV for held/released overlapping keys and tails |
| Requested ARM syntax command | default, explicit `CF_BLE=1`, and additional `CF_BLE=0` passed |
| Independent source review | PASS: integration, Off gates/transitions, audio isolation, core-1 idle, memory placement and allowed-file scope |

BLE fixture flags and scenarios match the donor workflow. Local C commands omit sanitizer flags; the two Python runners were invoked with a temporary `cc` wrapper stripping `-fsanitize` and `-fno-sanitize-recover`. The committed runner/workflow sanitizer settings remain those of the donor. Fixture logs are in `build/ble-tests/`; host executables are in `build/host/`.

The additional audio comparison used an isolated archive of `HEAD` and the same generated headers and compile flags. WAV SHA-256: `bcf9653b5482e9e8f52201b8ef34a3e6bdabdef4515716a67f5c16ece8c67960`. The first baseline compile omitted `tests/hostsim.c` from that temporary archive and failed to link; including that existing dependency fixed the comparison harness. No firmware workaround was made. This is an emulator check with `CF_BLE=0`, not a measurement of a physical BLE-enabled build while its saved role is Off.

## Verification limits

The real pi32v2 unit build was not run locally; it runs only in CI. Its link, RAMTEXT budget, instruction-level no-`call` check, data-region capacity and final package remain unverified. No firmware was installed or published; no commit was made.

No physical FM-1 test was performed. Actual radio reception, pairing/interoperability, MIDI latency, interference through the shared flash cache and unchanged hardware audio deadlines remain unverified. Host fixtures and ARM syntax checks cannot establish these results.

The donor's supply sequence uses the existing `FM1_VDC14_MAX=4` (1.45 V) and `FM1_SYSVDD_MAX=14` (1.35 V), preserving a pre-existing higher rail without selecting a higher cap. Its compatibility with the real radio at these caps remains unverified. The test model establishes bounded failure handling, not analog behavior. Vendor RF table licensing uncertainty is preserved in `LICENSING.md`.
