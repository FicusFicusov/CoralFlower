# USB keyboard input

USB Host is a temporary mode for playing CoralFlower from a USB MIDI keyboard
without a computer. It receives musical MIDI only. It does not send notes,
clock, program changes or SysEx to the keyboard.

## Connect

1. Power the keyboard separately. FM-1 does not supply USB bus power; a keyboard
   powered only by USB needs an externally powered USB hub. Use a data cable.
2. Press **GLO**, turn **SELECT** to **OTG**, then turn **K1 — OTG** clockwise
   to **On**. Connect the keyboard to FM-1's USB-C port. USB-C role signalling
   depends on the keyboard/cable; an appropriate OTG adapter and powered hub
   may be needed instead of a direct C-to-C cable.
3. Wait for **Keyboard connected**. The picture joins the cable; incoming MIDI
   messages light the keyboard and travel toward the FM-1. Keep playing patterns,
   drums or panel keys while the keyboard connects. Knobs work during discovery.
4. **GLO → MIDI → K3 — NOTES IN** selects how keys play: **FM-1 keys** follows
   the panel keyboard, **Roots** generates chords from incoming root notes,
   **Direct** plays the synth sounds note by note. For Direct, match the
   keyboard channel to **CHORD CH** or **BASS CH** on **GLO → Channels**.
   For the other modes, **K4 — IN CH** on the MIDI page chooses a channel or All.

The USB picture distinguishes an unplugged cable from a connected input. It
does not animate incoming notes until the controller has sent MIDI. Discovery
runs in small steps alongside playback and MIDI clock. Panel actions do not
cancel it. A slow hub may still need several seconds to connect.

Discovery has five steps, each resumed by the main loop:

1. Attach the host, detect a steady root connection, then reset and recover.
2. Advance control requests through setup, data and status, checking deadlines.
3. Read descriptors, assign addresses, then power and scan each hub's ports.
4. Retry failed devices and poll idle hub ports for connection changes.
5. Configure MIDI input, then hand its endpoint to TIMER5 for receiving.

## Return to a computer

Turn **GLO → OTG → K1 — OTG** counterclockwise to **Off** and reconnect the
computer. Normal USB MIDI, USB audio and the installer return after the usual
reattach delay. Restarting FM-1 also starts with Host Off; this setting is never
saved. One port cannot serve a keyboard as Host and a computer as a USB audio
device at the same time.

## Read a connection report

After a keyboard attempt, turn OTG **Off** and reconnect the computer without
powering FM-1 off. Run `python3 tools/fm1_install.py --usb-host-report`.
Use `--port NAME` if needed. Reading the report changes nothing on the FM-1.

The report keeps searches since power-on: a device pull-up seen on the root
port, devices that answered, hubs and port counts, each port's last result,
last device/interface classes, MIDI found, last status, skipped low-speed
devices and timeouts. It also shows the latest two search strings.
Counts include repeat attempts; they are not counts of unique devices.
Powering off clears this RAM-only history. Host Off preserves it, including
the last search status; switching modes does not replace that result.

For tools, command **87** (`0x57`) takes no arguments:
`F0 7D 46 4C 57 F7`. Its reply uses the same header and command, then schema
`1`, a two-byte 7-bit byte count (`58 01` in hex), pack7 data, and `F7`.
Pack7 stores one high-bit mask before each group of up to seven low bytes.
The decoded data is 186 bytes; four-byte counters are little-endian.

| Byte offsets | Meaning |
| --- | --- |
| 0 | Data version: 1 |
| 1 | Flags: bit 0 root pull-up ever seen, bit 1 MIDI ever found |
| 2 | Last search status: 0 none, 3 MIDI, 4 no MIDI, 5 unsupported speed, 6 unplugged, 7 no line, 8 no response, 9 hub empty, 10 hub without MIDI; transient on/off values 1 and 2 are not stored |
| 3–5 | Last device class, first interface class, interface subclass |
| 6–9, 10–13 | Searches, devices that answered |
| 14–17, 18–21, 22–25 | Low-speed skips, timeouts, hubs found |
| 26–27 | Last actual hub port counts at levels 1 and 2; scanning stops at port 15 |
| 28–42, 43–57 | Last per-port result letters for each hub; zero means not checked |
| 58–121, 122–185 | Latest and previous search text, zero-padded |

Port letters: `-` empty, `L` low speed, `U` unsupported high speed,
`R` reset timeout, `E` not powered/enabled or overcurrent,
`X` unreadable status, `D` no device reply, `A` address failed, `C` configuration
header failed, `W` descriptor walk failed, `N` no MIDI, `S` configuration or
interface selection failed, `H` hub, `Q` hub descriptor or power request failed,
`K` MIDI found.
The installer prints these meanings in English.

## Hub handling

The hub path follows [USB 2.0 chapter 11](https://eater.net/downloads/usb_20.pdf):

- Request power on every scanned port, including ganged hubs; report failed requests.
- Honor the descriptor's power-good delay in 2 ms units, then allow attachment.
- Read the fixed seven-byte hub header; larger removable-device masks need no buffer.
- Clear all five reported `C_PORT_*` changes, preventing stale reset/connection results.
- After reset, check current connection, enable, power, overcurrent and both speed bits.
- Keep at least 20 ms reset recovery, exceeding USB's 10 ms minimum.

Port bitmaps now cover 15 ports. Addresses remain distinct: root 1, first
hub's children 2–16, second hub's children 17–31.

## Current scope and evidence

The driver accepts one class-compliant USB MIDI 1.0 input at Full Speed,
directly or through up to two hub levels (15 scanned ports per hub).
There are two hub slots, one per level; multiple sibling hubs are not retained.
The report shows the actual port count when a hub has more than 15 ports.
Selecting Host or computer mode remains manual.
It examines the first USB configuration. Low Speed, MIDI 2.0 and keyboard
SysEx are not supported. USB enumeration still sends the control transfers
required by the protocol; these are not musical MIDI output.

The driver is adapted from [ChoralRoot v0.31](https://github.com/Quixotic7/ChoralRootFM1/tree/bc459c2875dc2f58d037207a6bc971b9e154ef76),
originally from Melodee (Kerem Kilic and recursivefieldinstruments); see
`LICENSING.md`. Controller-model tests cover enumeration, hubs, malformed
input, Host Off, unplug and return to Device. Integration tests cover
GLO, note/pedal cleanup and preservation of local/sequencer/TRS ownership.
These checks do not prove compatibility with a particular physical keyboard.

Before calling a keyboard supported, check real note-on/off, sustain, bend,
unplug/replug and Host Off → computer USB. No new hardware test is claimed by
this document.
