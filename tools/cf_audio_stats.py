#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Watch CoralFlower's audio time and voices on an FM-1 over USB-MIDI (85 AUDIO STATS, cf_backup.c), read-only.

One line a second: the longest half of the second (us of 2902) and its share, halves late, over 70 % ("tight":
a new note takes a release tail first), guard sheds, voices killed and stolen, core 1, each part's time of the
last half, its cap and the voices sounding (chords, bass, LAYER, drums). Stop with Ctrl-C.

  cf_audio_stats.py [--port NAME] [--seconds N] [--interval S] [--play BPM]

--play BPM: MIDI Start and Clock at BPM from the first line on, Stop at the end (GLO > MIDI > CLOCK In on the unit).
"""
import argparse
import sys
import threading
import time
from fm1_install import BackupError, InstallError, MidiBackend, Updater, bk_r32, open_backup

HALF_US = 2902
NAMES = ("ms", "halves", "late", "max_us", "win_max_us", "tight", "sheds", "kills", "steals", "c1", "c1_jobs",
         "vl_all", "vl_wait", "us0", "us1", "us2", "us3", "us4", "cost0", "cost1", "cost2", "cost3", "cost4",
         "cap0", "cap1", "cap2", "cap3", "st_tick", "st_core0", "st_core1", "st_fx", "st_master", "st_wait", "st_evq", "st_fxc", "tight_c1", "non0", "non1", "non2", "non3", "s_evq", "s_mode", "s_midi", "s_seq", "s_play", "s_off", "f_chd", "f_bas", "f_lay", "f_drm", "s_res",
         "s_mout", "main_loop_max_ms")
C1 = {0: "off", 1: "on", 2: "failed", 3: "gave up"}


def read(link):
    r = link.request(85, [])
    if not r or r[0] != 1 or len(r) != 2 + 5 * r[1]:
        raise BackupError("unexpected AUDIO STATS reply (a build before 0.7.2-rc33?)")
    return dict(zip(NAMES, [bk_r32(r, 2 + 5 * k) for k in range(r[1])]))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="MIDI port name filter")
    ap.add_argument("--seconds", type=int, default=60)
    ap.add_argument("--interval", type=float, default=1.0)
    ap.add_argument("--play", type=float, help="send MIDI Start and Clock at this BPM, Stop at the end")
    a = ap.parse_args()
    link = None
    clock, stop = None, threading.Event()
    try:
        link, info = open_backup(Updater(MidiBackend(), a.port))
        print(f"# {info[0]}")
        print("#  t   longest  late tight c0/c1 sheds kills steal  core1      us: chd  bas  lay  drm | caps (sounding) |"
              " stage max us: cfev ev core0 core1 fxchain fx+master wait")
        prev = read(link)
        if a.play:
            import rtmidi
            out = rtmidi.MidiOut()
            port = next(i for i, n in enumerate(out.get_ports()) if (a.port or "FM-1") in n)
            out.open_port(port)

            def tick():                                  # 24 a quarter; the next tick by the clock, not by the sleep
                step, t = 60.0 / a.play / 24.0, time.monotonic()
                out.send_message([0xFA])
                while not stop.is_set():
                    out.send_message([0xF8])
                    t += step
                    time.sleep(max(0.0, t - time.monotonic()))
                out.send_message([0xFC])
            clock = threading.Thread(target=tick, daemon=True)
            clock.start()
        t0 = time.monotonic()
        while time.monotonic() - t0 < a.seconds:
            time.sleep(a.interval)
            v = read(link)
            d = {k: v[k] - prev[k] for k in ("late", "tight", "tight_c1", "sheds", "kills", "steals", "c1_jobs") if k in v}
            caps = " ".join(f"{v[f'cap{i}'] & 255}({v[f'cap{i}'] >> 8})" for i in range(4))
            print(f"{time.monotonic() - t0:5.0f} {v['win_max_us']:5d} {100 * v['win_max_us'] // HALF_US:3d}% "
                  f"{d['late']:4d} {d['tight']:3d}/{d.get('tight_c1', 0):<3d} {d['sheds']:3d} {d['kills']:5d} {d['steals']:5d}  "
                  f"{C1.get(v['c1'], v['c1']):7s} {v['us0']:5d}{v['us1']:5d}{v['us2']:5d}{v['us3']:5d} | {caps} |"
                  f" {v.get('st_evq', 0):4d} {v['st_tick']:4d} {v['st_core0']:5d} {v['st_core1']:5d} {v.get('st_fxc', 0):5d}"
                  f" {v['st_fx'] + v['st_master']:5d} {v['st_wait']:4d}"
                  + (f" | note-ons {v['non0']:4d}{v['non1']:4d}{v['non2']:4d}{v['non3']:4d}" if 'non0' in v else "")
                  + (f" | ui {v['s_evq']:4d} mode {v['s_mode']:4d} midi {v['s_midi']:4d} seq {v['s_seq']:4d}"
                     f" play {v['s_play']:4d} offs {v['s_off']:4d}" if 's_evq' in v else "")
                  + (f" | steps {v['f_chd']:4d}{v['f_bas']:4d}{v['f_lay']:4d}{v['f_drm']:4d} resolve {v['s_res']:4d}"
                     f" midi out {v['s_mout']:4d}" if 'f_chd' in v else "")
                  + (f" | main loop {v['main_loop_max_ms']} ms" if 'main_loop_max_ms' in v else ""),
                  flush=True)
            prev = v
        return 0
    except KeyboardInterrupt:
        return 0
    except (InstallError, TimeoutError) as e:
        print(str(e), file=sys.stderr)
        return 1
    finally:
        stop.set()
        if clock:
            clock.join(1)
        if link:
            link.link.close()


if __name__ == "__main__":
    raise SystemExit(main())
