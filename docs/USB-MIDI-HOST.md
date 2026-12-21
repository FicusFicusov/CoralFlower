# USB keyboard input

Plug your USB MIDI keyboard into the FM-1 and play. You can also connect it
through a powered USB hub. The FM-1 finds the keyboard by itself within a few
seconds. No menu changes are needed.

The keyboard needs its own power. The FM-1 does not power USB devices.
For a keyboard powered only by USB, use a powered hub. Use a data cable;
some connections also need a USB OTG adapter.

If **USB link lost** appears at startup, check the power source and data cable.
Try supplying power to the adapter first, then plug in the keyboard.
The warning means the USB signal disappeared before the first valid device
descriptor. The FM-1 cannot measure power at the other end of the cable.
Leave Bluetooth on if needed. The warning also appears for eight seconds
in idle **Phone/PC** mode. Pairing and active Bluetooth controls take priority.

When the screen says **Keyboard connected**, the cable in the picture joins.
Incoming notes light up the keyboard picture. Patterns, drums, panel keys and
knobs keep working while the FM-1 looks for a keyboard. Slow hubs can take longer.

## Choose how the keys play

On **GLO → MIDI**, **K3 — NOTES IN** chooses what incoming notes do:

- **FM-1 keys**: play like the panel keys.
- **Roots**: build chords from the notes you play.
- **Direct**: play the synth sounds note by note.

For Direct, match the keyboard's channel to **CHORD CH** or **BASS CH** on
**GLO → Channels**. For the other modes, **K4 — IN CH** on the MIDI page
chooses a channel or All.

## Connect a computer

Unplug the keyboard or hub, then connect the computer. USB MIDI, USB audio and
the installer work as before. The FM-1 starts ready for a computer at power-on.
One USB port can serve a keyboard or a computer at a time.

## Change USB mode only if needed

On **GLO → OTG & BLE**, **K1 — USB** has three choices:

- **Auto**: find a computer or keyboard automatically. This is the default.
- **Keyboard**: keep the port ready for a keyboard.
- **Computer**: keep the port ready for a computer.

Turn K1 clockwise through **Computer → Auto → Keyboard**.
The choice is not saved. Every power-on starts in **Auto**.

If you unplug a sleeping computer, finding a keyboard may take longer.
Choose **Keyboard** to start looking now, or **Auto** to restart the search.

## Read a connection report

After trying a keyboard, reconnect the computer without powering the FM-1 off.
If needed, choose **K1 — USB → Computer**. Run
`python3 tools/fm1_install.py --usb-host-report`.
Use `--port NAME` if needed. Reading the report changes nothing on the FM-1.

The report shows searches since power-on: devices that answered, hubs,
port results, MIDI found, errors and the latest two search strings.
It also shows the current USB mode and role, computer and keyboard search
windows, computers found by Auto, and the wait after a computer goes idle.
Counts include repeat attempts, not just unique devices.

**No USB attach signal** means the FM-1 listened but never saw a device on
the data lines. A lit controller can still have a loose data connection.
Reseat both ends of the data cable and check power to the OTG adapter.
For an isolated test, choose **Keyboard** with K1 on **GLO → OTG & BLE**,
connect the powered adapter first, then plug in the controller. Return
to **Auto** before reconnecting the computer.

Changing USB mode keeps this history. Powering off clears it.
Older firmware reports are still readable; they lack the Auto search details.
On older firmware, choose **OTG Off** before reconnecting the computer.

## For developers

When space permits, the last Biotron search includes a guide marker.
`GI` means the connection scene started. `G1` means the firmware sent the
first guide page to the LCD. `GS` means the intro was skipped. Once the
guide opens, `GH` records HOME, `GF` finishing with SELECT and `GB` another
panel shortcut. Unplugging and manual replay preserve this marker until
the next Biotron session or power cycle.

Auto starts with a 2500 ms device window, including a failed SIE start.
A bus reset, advancing SOF frame number or configuration identifies a computer.
Without one, Auto opens a 3000 ms host window, then a 1500 ms device window.
A debounced pull-up holds the host role through discovery and playback.
Unplug after identification returns to a device window. No line means a
roughly 4.5 s cycle. If the signal drops during initial identification,
the host listens again without the normal unplug cooldown. The 3 s host
window may grow by up to 500 ms total to catch a returning device
or finish checking a signal that appeared just before the switch.
The root port waits at least 100 ms for attachment, resets for 50 ms,
then allows 20 ms for the first recovery. If the first request gets an
immediate no-response error, the host tries at 100 ms without another
reset. Subsequent resets retain
the 200, 400, 800 and 1600 ms recovery intervals.

An active configured computer, recent SysEx or OTA prevents an automatic
switch. Continuous suspend permits a search after 3 s. Finding a computer
again without a keyboard session doubles that wait, up to 600 s.
A keyboard session or power-off resets it to 3 s.

If a computer disconnects in the middle of a backup, an unsent reply
remains available throughout that wait. A resume keeps the reply intact.
After uninterrupted suspend, Auto can start a host window and discard the
stale outgoing bytes on the role change. A pending request, a reply being
constructed, recent SysEx traffic or an update still blocks the switch.
No saved settings, songs or sounds are cleared by the handoff.

Role changes use the existing host want/on path and device start/retry path.
Each device window starts USB at most once. Its existing 25 ms delay remains;
other discovery steps return to the main loop between deadlines.
Discovery advances through reset, control transfers, descriptors, hub scanning
and MIDI setup. TIMER5 then receives MIDI at 2 kHz.

The input accepts one class-compliant Full Speed USB MIDI 1.0 device,
directly or through two hub levels, with up to 15 scanned ports per hub.
It reads the first configuration and retains one hub per level.
Low Speed, MIDI 2.0 and keyboard SysEx are unsupported. There is no musical
MIDI output; required USB control transfers still go out.
Hub discovery powers ports, waits for power-good, clears change bits,
checks port status, retries failures and polls for new devices.

Command **87** (`0x57`) has no arguments: `F0 7D 46 4C 57 F7`.
The reply has that header and command, schema `2`, a two-byte 7-bit raw byte
count (`4A 01` in hex), pack7 data, then `F7`.
Pack7 puts a high-bit mask before each group of up to seven low bytes.
Schema 2 decodes to 202 bytes. Schema 1 uses 186 bytes and omits the last six
fields below. Multi-byte numbers are little-endian.

| Byte offsets | Meaning |
| --- | --- |
| 0 | Data version, matching the reply schema |
| 1 | Flags: bit 0 root pull-up seen, bit 1 MIDI found |
| 2 | Last search status: 0 none, 3 MIDI, 4 no MIDI, 5 unsupported speed, 6 unplugged, 7 no line, 8 no response, 9 hub empty, 10 hub without MIDI; transient on/off values 1 and 2 are not stored |
| 3–5 | Last device class, first interface class, interface subclass |
| 6–9, 10–13 | Searches, devices that answered |
| 14–17, 18–21, 22–25 | Low-speed skips, timeouts, hubs found |
| 26–27 | Last actual hub port counts at each level |
| 28–42, 43–57 | Per-port result letters; zero means not checked |
| 58–121, 122–185 | Latest and previous search text, zero-padded |
| 186–189 | Device windows |
| 190–193 | Host windows |
| 194–197 | Computers found by the cycle |
| 198–199 | Current suspend backoff, seconds |
| 200 | Mode: 0 Auto, 1 Keyboard, 2 Computer |
| 201 | Actual role: 0 device (computer), 1 host (keyboard) |

Port letters: `-` empty, `L` low speed, `U` high speed unsupported,
`R` reset timeout, `E` power/enable/overcurrent error, `X` unreadable status,
`D` no reply, `A` address failed, `C` configuration header failed,
`W` descriptor read failed, `N` no MIDI, `S` configuration/interface failed,
`H` hub, `Q` hub descriptor/power failed, `K` MIDI found.

In the two search strings, `DROP PRE` means loss before the first read,
`DROP D1` through `DROP D6` mean loss after that many initial read attempts.
The time shown runs from the first sampled pull-up to the first quiet
sample of the confirmed disconnect. Sampling is every 20 ms outside reset.
It is not a voltage measurement. `CTRL ERROR` means a local controller
access failed during initial identification. A continuously present
device that never answers still gives `DEV D5` after the bounded retries.

The driver comes from ChoralRoot v0.31, originally Melodee; see `LICENSING.md`.
Model tests cannot prove physical compatibility. Hardware checks must cover
notes, sustain, bend, unplug/replug, sleeping computers, USB audio and the
installer. This document claims no new hardware test.
