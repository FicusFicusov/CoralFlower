# USB keyboard input — 0.7.2-rc26

USB Host is a temporary mode for playing CoralFlower from a USB MIDI keyboard
without a computer. It receives musical MIDI only. It does not send notes,
clock, program changes or SysEx to the keyboard.

## Connect

1. Power the keyboard separately. FM-1 does not supply USB bus power; a keyboard
   powered only by USB needs an externally powered USB hub. Use a data cable.
2. Stop playback and release held keys before connecting a new keyboard.
3. Press **GLO**, turn **SELECT** to **USB**, then turn **K1 — USB HOST** clockwise
   to **On**. Connect the keyboard to FM-1's USB-C port. USB-C role signalling
   depends on the keyboard/cable; an appropriate OTG adapter and powered hub
   may be needed instead of a direct C-to-C cable.
4. Wait for **Keyboard connected**. The picture joins the cable; incoming MIDI
   messages light the keyboard and travel toward the FM-1. Playback can then
   run alongside keyboard input.
5. **GLO → MIDI → K3 — NOTES IN** selects how keys play: **FM-1 keys** follows
   the panel keyboard, **Roots** generates chords from incoming root notes,
   **Direct** plays the synth sounds note by note. For Direct, match the
   keyboard channel to **CHORD CH** or **BASS CH** on **GLO → Channels**.
   For the other modes, **K4 — IN CH** on the MIDI page chooses a channel or All.

The USB picture distinguishes an unplugged cable from a connected input. It
does not animate incoming notes until the controller has sent MIDI. Discovery
waits while music is playing; **Stop to connect** asks you to stop before the
next connection attempt. A new panel press cancels a long enumeration wait.

## Return to a computer

Turn **GLO → USB → K1 — USB HOST** counterclockwise to **Off** and reconnect the
computer. Normal USB MIDI, USB audio and the installer return after the usual
reattach delay. Restarting FM-1 also starts with Host Off; this setting is never
saved. One port cannot serve a keyboard as Host and a computer as a USB audio
device at the same time.

## Current scope and evidence

The first release candidate accepts one class-compliant USB MIDI 1.0 input at
Full Speed, directly or through up to two hub levels (seven ports per hub).
It examines the first USB configuration. Low Speed, MIDI 2.0 and keyboard
SysEx are not supported. USB enumeration still sends the control transfers
required by the protocol; these are not musical MIDI output.

The driver is adapted from [ChoralRoot v0.31](https://github.com/Quixotic7/ChoralRootFM1/tree/bc459c2875dc2f58d037207a6bc971b9e154ef76),
originally from Melodee (Kerem Kilic and recursivefieldinstruments); see
`LICENSING.md`. Controller-model tests cover enumeration, hubs, malformed
input, cancellation, unplug and return to Device. Integration tests cover
GLO, note/pedal cleanup and preservation of local/sequencer/TRS ownership.
These checks do not prove compatibility with a particular physical keyboard.

Before calling a keyboard supported, check real note-on/off, sustain, bend,
unplug/replug and Host Off → computer USB. No new hardware test is claimed by
this document.
