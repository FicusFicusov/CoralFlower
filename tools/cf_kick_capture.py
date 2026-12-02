#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Capture 24 s from the physical FM-1 alongside a 16 s drum trace.

macOS: python3 cf_kick_capture.py [--out capture-dir]
Offline: python3 cf_kick_capture.py --analyze capture-dir
The rc24 kit accepts --note 38 for the snare; the default is MIDI 36 (kick).
Capture requires python-rtmidi and the included CoreAudio helper (or Xcode CLT).
"""
import argparse
import array
import collections
import csv
import datetime
import hashlib
import json
import math
from pathlib import Path
import select
import statistics
import struct
import subprocess
import sys
import threading
import time
import wave

from fm1_install import BackupError, InstallError, MidiBackend, Updater, Worker, bk_r32, open_backup
from cf_ui_stats import decode as decode_ui
from cf_usb_audio_stats import decode as decode_usb

HERE = Path(__file__).resolve().parent
PORT = "ChoralRoot FM-1"
DEFAULT_RELEASE = "rc20"
FIRMWARE = "CoralFlower 0.7.2-rc20"
FIRMWARE_BY_RELEASE = {
    "rc20": FIRMWARE,
    "rc21": "CoralFlower 0.7.2-rc21",
    "rc22": "CoralFlower 0.7.2-rc22",
    "rc23": "CoralFlower 0.7.2-rc23",
    "rc24": "CoralFlower 0.7.2-rc24",
}
DRUM_NAMES = {36: "kick", 38: "snare"}
# The original native recorder writes this name. Reuse its tested binary and
# rename its finished WAV to the exact observed release before reading the trace.
WAV = "FM1-rc20-usb.wav"

OPEN = 0xffffffff
META = ("generation state recorded_frames capacity count overflow sample_rate ticks_per_us "
        "threshold_ticks target_us half_frames ctl_frames hook_max_ticks target_note wrong_pattern_blocks").split()
HALF = ("wall_ticks lag_ticks nested_ticks worker_ticks wait_ticks part0_us part1_us part2_us part3_us layout").split()
HEAD = "generation index start_frame end_frame reason slot detail level start_sig_valid end_sig_valid".split()
TAIL = ("budget_units units_in_use shed_category phase_ticks dry_valid_mask "
        "dry_attack_peak dry_24ms_peak dry_48ms_peak dry_91ms_peak prior_hook_ticks trigger_hook_ticks predicted_chord_us predicted_drums_us actual_chord_us actual_drums_us request_frame").split()
ROW_WORDS = len(HEAD) + 16 + 2 * len(HALF) + len(TAIL)
PUB_HEAD = "generation index target_note count release_after_publish_ticks usb_buffer_frames".split()
PUB_FIELDS = ("publication_frame block elapsed_ticks deadline_ticks lag_ticks nested_ticks "
              "worker_ticks wait_ticks layout").split()
PUB_CAP = 4
PUB_WORDS = len(PUB_HEAD) + PUB_CAP * len(PUB_FIELDS)
REASONS = ("window ended", "deadline", "voice budget / eviction", "slot replacement",
           "same-lane retrigger", "explicit mute / stop", "natural decay", "state / owner loss",
           "trigger not admitted")
DRY_BLOCKS = (0, 33, 66, 126)
WINDOWS = ((0, 11), (22, 40), (40, 70), (70, 110))
REF_RATE = 4000


def wav_name(release):
    return f"FM1-{release}-usb.wav"


class EvidenceError(ValueError):
    pass


class IdentityMismatch(EvidenceError):
    pass


class ReleaseMismatch(IdentityMismatch):
    pass


def require(condition, message):
    if not condition:
        raise EvidenceError(message)


def supports_note(release, note):
    return note == 36 or (note == 38 and release == "rc24")


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2, allow_nan=False) + "\n")


def decode_words(reply, kind, count):
    require(len(reply) == 3 + count * 5 and list(reply[:3]) == [1, kind, count],
            f"unexpected schema, reply kind or word count for command 87 kind {kind}")
    require(all(0 <= b <= 127 for b in reply), "non-MIDI byte in trace reply")
    require(all(b <= 15 for b in reply[7::5]), "word exceeds 32 bits in trace reply")
    return [bk_r32(reply, 3 + 5 * i) for i in range(count)]


def meta(reply, expected_note=None):
    m = dict(zip(META, decode_words(reply, 0, len(META))))
    require(m["state"] in (0, 1, 2) and m["capacity"] == 48 and m["count"] <= m["capacity"] and
            (m["sample_rate"], m["half_frames"], m["ctl_frames"]) == (44100, 128, 32) and m["target_note"] in DRUM_NAMES and
            m["ticks_per_us"] in (1, 24), "invalid command 87 metadata")
    if expected_note is not None and m["target_note"] != expected_note:
        raise IdentityMismatch(f"expected MIDI {expected_note}, trace reports MIDI {m['target_note']}")
    return m


def half(words):
    h = dict(zip(HALF, words))
    layout = h["layout"]
    h.update(worker_chord=bool(layout & 1), worker_drum=bool(layout & 2), split=bool(layout & 4),
             serial=bool(layout & 8), split_including_drums=bool(layout & 16),
             worker_fault=bool(layout & 32), whole_part_costs_valid=bool(layout & 64), jobs=layout >> 8 & 255, voices0=layout >> 16 & 255,
             voices1=layout >> 24)
    return h


def row(reply, m, index):
    w = decode_words(reply, 1, ROW_WORDS)
    z = dict(zip(HEAD, w))
    require((z["generation"], z["index"]) == (m["generation"], index), "stale or reordered trace row")
    end, start, reason = z["end_frame"], z["start_frame"], z["reason"]
    require(reason <= 8 and start % 32 == 0 and start < m["recorded_frames"] and
            (end == OPEN and reason == 0 or reason != 0 and start <= end <= m["recorded_frames"] and end % 32 == 0),
            f"row {index} has an inconsistent cause or sample range")
    if m["target_note"] == 38 and reason == 1:
        require((z["detail"] >> 8 & 255) == 38, f"row {index} deadline victim differs from the selected snare")
    z["reason_name"] = REASONS[reason]
    at = len(HEAD)
    for name in ("start0", "end0", "start16", "end16"):
        z[name] = w[at:at + 4]
        at += 4
    for name in ("older_half", "trigger_half"):
        z[name] = half(w[at:at + len(HALF)])
        at += len(HALF)
    z.update(zip(TAIL, w[at:]))
    require(z["request_frame"] <= start and z["request_frame"] % 32 == 0, f"row {index} invalid drum request frame")
    require(z["dry_valid_mask"] < 16 and z["start_sig_valid"] in (0, 1) and z["end_sig_valid"] in (0, 1),
            f"row {index} invalid witness flags")
    return z


def publication_history(reply, m, z):
    words = decode_words(reply, 2, PUB_WORDS)
    h = dict(zip(PUB_HEAD, words))
    ix = z["index"]
    require((h["generation"], h["index"], h["target_note"]) == (m["generation"], ix, 38),
            f"row {ix} has a stale, reordered or wrong-note publication page")
    count = h["count"]
    require(count <= PUB_CAP and h["usb_buffer_frames"] <= 512,
            f"row {ix} has an invalid publication count or USB queue depth")
    require(count or h["release_after_publish_ticks"] == 0,
            f"row {ix} has release timing without a witnessed publication")
    if z["reason"] in (0, 8):
        require(not count and not h["usb_buffer_frames"], f"row {ix} has publication data without a voice release")
    else:
        expected_count = min(PUB_CAP, z["end_frame"] // m["ctl_frames"])
        require(count == expected_count, f"row {ix} has {count} preceding publications; expected {expected_count}")
    stride = len(PUB_FIELDS)
    records = words[len(PUB_HEAD):]
    require(not any(records[count * stride:]), f"row {ix} has nonzero unused publication records")
    history = []
    for at in range(0, count * stride, stride):
        p = dict(zip(PUB_FIELDS, records[at:at + stride]))
        frame, block = p["publication_frame"], p["block"]
        ctl = m["ctl_frames"]
        require(frame < z["end_frame"] and frame % ctl == 0 and block == frame % m["half_frames"] // ctl,
                f"row {ix} has an invalid publication frame or block")
        if history:
            newer = history[-1]
            require(frame + ctl == newer["publication_frame"], f"row {ix} publication history is out of order")
            if newer["block"] != 0:
                require(p["lag_ticks"] == newer["lag_ticks"] and p["nested_ticks"] <= newer["nested_ticks"] and
                        p["elapsed_ticks"] <= newer["elapsed_ticks"], f"row {ix} has inconsistent same-half history")
        else:
            require(frame + ctl == z["end_frame"], f"row {ix} latest publication is stale at release")
        deadline = (m["half_frames"] + block * ctl) * 544 * m["ticks_per_us"] // 24
        require(p["deadline_ticks"] == deadline and p["elapsed_ticks"] >= p["lag_ticks"] + p["nested_ticks"],
                f"row {ix} has inconsistent publication timing")
        require(0 < p["layout"] < 128, f"row {ix} has an invalid publication dispatch layout")
        p["slack_ticks"] = deadline - p["elapsed_ticks"]
        p["slack_us"] = p["slack_ticks"] / m["ticks_per_us"]
        history.append(p)
    status = ("captured at release" if count else "open at end of trace" if z["reason"] == 0 else
              "trigger not admitted" if z["reason"] == 8 else "no preceding publication witnessed")
    return {**h, "status": status, "records": history,
            "release_after_publish_us": h["release_after_publish_ticks"] / m["ticks_per_us"] if count else None}


def frozen(link, generation, note=36):
    def read(args):
        for attempt in range(3):
            try:
                return link.request(87, args)
            except BackupError:
                if attempt == 2:
                    raise
    header = read([])
    m = meta(header, note)
    require(m["state"] == 2 and m["generation"] == generation, "trace did not freeze at the expected generation")
    wire = {"header": header, "pages": [read([2, i]) for i in range(m["count"])]}
    if note == 38:
        wire["publication_pages"] = [read([3, i]) for i in range(m["count"])]
    require(read([]) == header, "frozen trace changed during transfer")
    return wire


def unpack(wire, note=36):
    m = meta(wire["header"], note)
    require(m["state"] == 2 and m["generation"] and m["recorded_frames"] == 16*44100 and
            len(wire["pages"]) == m["count"], "incomplete frozen trace")
    rows = [row(page, m, i) for i, page in enumerate(wire["pages"])]
    if note == 38:
        pages = wire.get("publication_pages")
        require(isinstance(pages, list) and len(pages) == len(rows), "incomplete frozen snare publication pages")
        for page, z in zip(pages, rows):
            z["dac_publications"] = publication_history(page, m, z)
    else:
        require("publication_pages" not in wire, "unexpected snare publication pages for a kick trace")
    require(all(a["start_frame"] <= b["start_frame"] for a, b in zip(rows, rows[1:])),
            "trace starts are out of chronological order")
    return {"metadata": m, "rows": rows}


def usb_snapshot(link):
    started = time.monotonic()
    values = decode_usb(link.request(80, []))
    return {"start": started, "end": time.monotonic(), "usb": values}


def snapshot(link):
    return {**usb_snapshot(link), "ui": decode_ui(link.request(83, []))}


def compile_helper(output):
    packaged = HERE / "cf-kick-usb"
    if packaged.is_file():
        return packaged
    helper = output / "cf-kick-usb"
    subprocess.run(["xcrun", "clang", "-O2", "-Wall", "-Werror", "-framework", "Foundation",
                    "-framework", "CoreAudio", str(HERE / "cf_kick_usb.m"), "-o", str(helper)], check=True)
    return helper


def capture(output, helper, wait_play=120, release=DEFAULT_RELEASE, note=36):
    require(supports_note(release, note), "unsupported release and target note")
    import rtmidi
    link = None
    observer = rtmidi.MidiIn(name="CoralFlower passive drum observer", queue_size_limit=32768)
    recorder = thread = None
    stop = threading.Event()
    expected = FIRMWARE_BY_RELEASE[release]
    events, errors, data = [], [], {"expected_firmware": expected, "target_note": note, "zero_checks": []}

    def listen():
        try:
            while not stop.is_set():
                received = observer.get_message()
                if received:
                    packet, _ = received
                    if len(packet) == 3 and packet[0] == 0x99 and packet[1] == note and packet[2]:
                        events.append([time.monotonic(), *packet])
                    elif packet and packet[0] in (0xfa, 0xfb, 0xfc):
                        events.append([time.monotonic(), *packet])
                else:
                    stop.wait(.0008)
        except Exception as error:
            errors.append(str(error))

    try:
        require(observer.get_ports().count(PORT) == 1, "CoralFlower MIDI input missing or ambiguous")
        observer.ignore_types(sysex=True, timing=False, active_sense=True)
        observer.open_port(observer.get_ports().index(PORT))
        thread = threading.Thread(target=listen)
        thread.start()
        link, info = open_backup(Updater(MidiBackend(), PORT))
        data["firmware"] = info[0]
        if info[0] != expected:
            raise ReleaseMismatch(f"expected {expected}, found {info[0]}")
        ui = decode_ui(link.request(83, []))
        if not ui["transport_flags"] & 8:
            print(f"{expected} is stopped; listening for normal sequencer playback for up to {wait_play:g} s", flush=True)
            until = time.monotonic() + wait_play
            while not ui["transport_flags"] & 8:
                remaining = until - time.monotonic()
                require(remaining > 0, "no sequencer playback within the waiting interval")
                time.sleep(min(1., remaining))
                ui = decode_ui(link.request(83, []))
        data["before"] = snapshot(link)
        require(data["before"]["ui"]["transport_flags"] & 8, "sequencer stopped before capture")
        require(not data["before"]["usb"]["stream_open"], "another client already has the USB stream open")
        previous = meta(link.request(87, []), None if release == "rc24" else 36)
        require(previous["state"] != 1, "a drum trace is already in progress")
        with (output / "coreaudio.log").open("w") as log:
            recorder = subprocess.Popen([str(helper), str(output)], stdout=subprocess.PIPE, stderr=log, bufsize=0)
            readable, _, _ = select.select([recorder.stdout], [], [], 6)
            require(readable and recorder.stdout.readline().strip() == b"recording",
                    "CoreAudio did not confirm the first input callback")
            data["arm_request"] = time.monotonic()
            armed = meta(link.request(87, [1] if note == 36 else [1, note]), note)
            data["arm_reply"] = time.monotonic()
            require(armed["state"] == 1 and armed["generation"] != previous["generation"] and armed["generation"],
                    "capture command did not start a fresh generation")
            deadline = time.monotonic() + 35
            while recorder.poll() is None:
                require(time.monotonic() < deadline, "CoreAudio recording timed out")
                readable, _, _ = select.select([recorder.stdout], [], [], .15)
                if readable:
                    line = recorder.stdout.readline().split()
                    if not line:
                        break
                    require(len(line) == 2 and line[0] == b"zero", "unexpected CoreAudio marker")
                    # Only query counters following observed silence. Cap the extra
                    # traffic when a pathological source alternates silence and audio.
                    if len(data["zero_checks"]) < 32:
                        data["zero_checks"].append({"frame": int(line[1]), **usb_snapshot(link)})
            status = recorder.wait(timeout=3)
            if release != DEFAULT_RELEASE and (output / WAV).is_file():
                (output / WAV).rename(output / wav_name(release))
            require(status == 0, "CoreAudio failed; see coreaudio.log")
        data["after"] = snapshot(link)
        wire = frozen(link, armed["generation"], note)
        write_json(output / "trace-wire.json", wire)
    finally:
        if recorder:
            if recorder.poll() is None:
                recorder.terminate()
                recorder.wait(timeout=5)
            recorder.stdout.close()
        stop.set()
        if thread:
            thread.join()
        observer.close_port()
        if link:
            link.link.close()
        for worker in list(Worker.live):
            worker.close()
        data["observer_errors"] = errors
        write_json(output / "session.json", data)
        write_json(output / "midi.json", events)


def load_pcm(directory, release=DEFAULT_RELEASE):
    f = json.loads((directory / "audio-format.json").read_text())
    require(f["device"] == "CoralFlower In" and f["transport"] == "USB" and not f["malformed"],
            "wrong audio device or malformed buffers")
    with wave.open(str(directory / wav_name(release)), "rb") as wav:
        rate, n = wav.getframerate(), wav.getnframes()
        require(wav.getnchannels() == 2 and wav.getsampwidth() == 2 and f["rate"] == rate and
                rate in (44100, 48000) and n == f["wanted"] == f["frames"] == 24 * rate,
                "wrong WAV format or incomplete duration")
        raw = wav.readframes(n)
        require(len(raw) == 4 * n, "truncated WAV samples")
    with (directory / "audio-callbacks.tsv").open() as timeline:
        callbacks = list(csv.DictReader(timeline, delimiter="\t"))
    require(len(callbacks) == f["callbacks"] and callbacks, "missing CoreAudio timeline")
    origin = int(callbacks[0]["sample_time"])
    end, prev_host = origin, -1
    for cb in callbacks:
        frames, host = int(cb["frames"]), int(cb["host_ticks"])
        require(int(cb["flags"]) & 3 == 3 and int(cb["sample_time"]) == end and frames > 0 and host > prev_host,
                "gap in CoreAudio input sample clock")
        prev_host, end = host, end + frames
    require(end - origin - int(callbacks[-1]["frames"]) < n <= end - origin, "callback extent differs from WAV")
    host_start = int(callbacks[0]["host_ticks"]) * f["mach_numer"] / f["mach_denom"] * 1e-9
    stereo = array.array("h")
    stereo.frombytes(raw)
    if sys.byteorder != "little":
        stereo.byteswap()
    return raw, stereo, rate, host_start


def match(raw, words0, words16, valid):
    if not valid:
        return {"status": "unavailable", "frame": None}
    a, b = (struct.pack("<4I", *words) for words in (words0, words16))
    pos, found = -1, None
    while True:
        pos = raw.find(a, pos + 1)
        if pos < 0:
            break
        if pos % 4 or raw[pos + 64:pos + 80] != b:
            continue
        if found is not None:
            return {"status": "ambiguous", "frame": None}
        found = pos // 4
    return {"status": "matched" if found is not None else "missing", "frame": found}


def band_signal(stereo, rate):
    # Bin-integrate stereo to 4 kHz, then high-pass at 32 Hz, low-pass twice at 1200 Hz.
    # Both templates use exactly the same filter and a continuous pre-roll.
    samples = array.array("d")
    low, a, b = 0., 0., 0.
    hp = 1 - math.exp(-2 * math.pi * 32 / REF_RATE)
    lp = 1 - math.exp(-2 * math.pi * 1200 / REF_RATE)
    n = len(stereo) // 2
    for i in range(n * REF_RATE // rate):
        lo, hi = i * rate // REF_RATE * 2, (i + 1) * rate // REF_RATE * 2
        v = sum(stereo[lo:hi]) / (hi - lo)
        low += hp * (v - low)
        a += lp * ((v - low) - a)
        b += lp * (a - b)
        samples.append(b)
    return samples


def projection(actual, expected):
    cross = sum(a*b for a, b in zip(actual, expected))
    e, v = sum(x*x for x in expected), sum(x*x for x in actual)
    return (cross / e if e else 0., cross / math.sqrt(e*v) if e and v else 0.)


def compare_kick(band, start_s, reference):
    near = round(start_s * REF_RATE)
    attack = reference[:44]
    lo, hi = max(0, near - 24), min(len(band) - len(reference), near + 24)
    if hi < lo:
        return {"result": "outside recording"}
    at = max(range(lo, hi + 1), key=lambda i: projection(band[i:i+44], attack)[1])
    measures = []
    for begin, stop in WINDOWS:
        lo, hi = 4 * begin, 4 * stop
        gain, corr = projection(band[at+lo:at+hi], reference[lo:hi])
        measures.append({"gain": gain, "correlation": corr})
    strength = measures[0]["gain"]
    for m in measures:
        m["relative_gain"] = m["gain"] / strength if strength > 0 else None
    tail = measures[1:]
    if measures[0]["correlation"] < .8 or strength <= 0:
        result = "unmatched attack"
    elif all(abs(w["relative_gain"]) < .28 for w in tail):
        result = "short"
    elif all(w["relative_gain"] > .45 and w["correlation"] > .63 for w in tail):
        result = "sustained"
    else:
        result = "indeterminate"
    return {"result": result, "attack_s": at / REF_RATE, "windows": measures}


def zero_runs(raw, rate):
    # At least 1 ms of simultaneous digital zero (short sign crossings are common).
    needle = bytes(4 * ((rate + 999) // 1000))
    spans, pos = [], 0
    while (offset := raw.find(needle, pos)) != -1:
        aligned = (offset + 3) // 4
        end = aligned
        while raw[end*4:end*4+4] == b"\0"*4:
            end += 1
        if end - aligned >= len(needle)//4:
            spans.append([aligned, end])
        pos = max((aligned + 1)*4, end*4)
    return spans


def load_reference(path):
    reference = json.loads(path.read_text())
    require(reference["schema"] == 1 and reference["band_rate"] == REF_RATE and
            all(len(reference[k]) == 440 and all(math.isfinite(s) for s in reference[k]) for k in ("dry", "physical")),
            "invalid isolated/physical kick templates")
    return reference


def guard_evidence(z, m):
    """Decode the rc22 trigger that actually released this voice."""
    site = z["detail"] >> 16
    value = z["phase_ticks"]
    tick = m["ticks_per_us"]
    trigger = z["trigger_half"]
    target = m["target_us"] * tick
    period = m["half_frames"] * 544 * tick // 24  # FM-1 I2S frame in TIMER4 ticks
    threshold = m["threshold_ticks"]
    reserve = period - threshold
    if site == 12 or 19 <= site <= 21:
        confirmed = site != 12
        spent = value >> 16 if confirmed else None
        before = (value & 65535) * tick if confirmed else value
        wall = trigger["wall_ticks"]
        ok = (wall > target and wall + trigger["lag_ticks"] > threshold
              and before <= min(4 * reserve, wall - target))
        info = {"trigger": "confirmed CPU reserve" if confirmed else "exhausted CPU reserve",
                "available_credit_before_us": before / tick, "work_target_us": m["target_us"]}
        if confirmed:
            blocks = site - 18
            limit = (target // (m["half_frames"] // m["ctl_frames"])) * blocks
            info.update(rendered_blocks=blocks, current_work_us=spent)
            # Firmware reports whole microseconds for the two packed fields.
            ok = ok and (spent + 1) * tick > limit
        return info, ok
    if site == 13:
        return {"trigger": "late entry and previous first-block cost",
                "predicted_publication_us": value / tick}, value >= threshold
    if site == 14:
        return {"trigger": "missed DMA boundary", "missed_halves": value}, value > 0
    if 15 <= site <= 18:
        block = site - 15
        deadline = (m["half_frames"] + block * m["ctl_frames"]) * 544 * tick // 24
        return {"trigger": "DMA publication", "block": block, "elapsed_us": value / tick,
                "deadline_us": deadline / tick, "remaining_us": (deadline - value) / tick}, value >= deadline - reserve
    return {"trigger": "unknown", "site": site}, False


def evidence(directory, refpath, release=DEFAULT_RELEASE, note=36):
    require(supports_note(release, note), "unsupported release and target note")
    session = json.loads((directory / "session.json").read_text())
    identity = FIRMWARE_BY_RELEASE[release]
    if session.get("firmware") != identity:
        raise ReleaseMismatch(f"expected {identity}, capture reports {session.get('firmware')}")
    if session.get("target_note", 36) != note:
        raise IdentityMismatch(f"expected MIDI {note}, session reports MIDI {session.get('target_note', 36)}")
    trace = unpack(json.loads((directory / "trace-wire.json").read_text()), note)
    write_json(directory / "trace.json", trace)
    midi = json.loads((directory / "midi.json").read_text())
    raw, stereo, rate, begin = load_pcm(directory, release)
    nonzero = [len(stereo) // 2 - stereo[i::2].count(0) for i in (0, 1)]
    silent = not any(nonzero)
    compare = note == 36 and not silent
    reference = load_reference(refpath) if compare else None
    band = band_signal(stereo, rate) if compare else None
    holes = [[0, len(stereo)//2]] if silent else zero_runs(raw, rate)
    m, rows = trace["metadata"], trace["rows"]
    require(len(rows) == m["count"] and m["state"] == 2, "incomplete frozen trace")
    issues = []
    if silent:
        issues.append("the entire stereo WAV is digital zero; audible output is inconclusive")
    if m["wrong_pattern_blocks"]:
        issues.append(f"{m['wrong_pattern_blocks']} traced blocks were outside playing pattern A")
    if m["overflow"]:
        issues.append(f"trace capacity exceeded (overflow counter {m['overflow']}); coverage is incomplete")
    if not rows:
        issues.append(f"no MIDI {note} strikes in the device trace")
    if session["observer_errors"]:
        issues.append("MIDI observer failed")
    before, after = (session[s]["ui"] for s in ("before", "after"))
    if any(not u["transport_flags"] & 8 for u in (before, after)):
        issues.append("sequencer not playing at a capture boundary")
    if any(before[key] != after[key] for key in ("button_calls", "encoder_calls")):
        issues.append("panel activity during the capture")
    # A MIDI export timestamp is when the Mac received it, including service jitter.
    # Never use it as a sample-accurate substitute for a missing USB witness.
    note_times = [e[0] - begin for e in midi if len(e) == 4 and e[1] == 0x99 and e[2] == note and e[3]]
    arm_min, arm_max = session["arm_request"] - begin, session["arm_reply"] - begin
    if arm_min < -.1 or arm_max > 6.0:
        issues.append("trace arm has insufficient WAV pre/post roll")
    if any(arm_min <= e[0] - begin <= arm_max + 16.1 and len(e) == 2 and e[1] in (0xfa, 0xfb, 0xfc) for e in midi):
        issues.append("MIDI transport changed in the diagnostic interval")
    # Associate each *whole* silent interval with adjacent CMD80 readings using
    # the host sample clock. Startup priming, long musical silence, a concurrent
    # second gap or a hole overlapping a read cannot establish an underrun.
    samples = [session["before"], *session["zero_checks"], session["after"]]
    zero_evidence = []
    for lo, hi in holes:
        item = {"frames": [lo, hi], "status": "digital silence; cause unknown"}
        for prev, cur in zip(samples, samples[1:]):
            left, right = prev["end"] - begin, cur["end"] - begin
            starts = [a for a, b in holes if left < a/rate <= right]
            delta = (cur["usb"]["underruns"] - prev["usb"]["underruns"]) & 0xffffffff
            if starts != [lo] or lo/rate <= left or hi/rate >= cur["start"]-begin:
                continue
            item.update(counter_interval_s=[left, right], underruns=delta)
            if delta == 1 and 0 < lo and hi-lo <= .02*rate:
                item["status"] = "one device underrun in the matching interval"
            break
        zero_evidence.append(item)
    strikes, used_notes = [], set()
    for z in rows:
        times = {}
        for side in ("start", "end"):
            times[side] = match(raw, z[side + "0"], z[side + "16"], z[side + "_sig_valid"])
        at, end = times["start"]["frame"], times["end"]["frame"]
        span = None
        if at is not None and end is not None:
            expected = (z["end_frame"] - z["start_frame"]) * rate / m["sample_rate"]
            error = (end - at) - expected
            gap = any(i < end and j > at for i, j in holes)
            justified = any(q["frames"][0] < end and q["frames"][1] > at and q["status"].startswith("one device") for q in zero_evidence)
            span = {"received_frames": end-at, "expected_frames": expected, "difference_frames": error,
                    "contains_digital_silence": gap}
            if end < at or (abs(error) > 2 and not justified):
                issues.append(f"row {z['index']} has incompatible synth/USB durations without a counter-supported USB gap")
        signal = {"classification": "all-zero WAV; audible output inconclusive" if silent else "no exact start witness"}
        if at is not None:
            overlaps = [[i, j] for i, j in holes if i < at + .110*rate and j > at - .005*rate]
            verified = bool(overlaps) and all(any(q["frames"] == pair and q["status"].startswith("one device")
                                                  for q in zero_evidence) for pair in overlaps)
            signal = {"USB_zero_spans_frames": overlaps}
            if compare:
                views = {key: compare_kick(band, at / rate, reference[key]) for key in ("dry", "physical")}
                dry, physical = (views[key]["result"] for key in ("dry", "physical"))
                signal.update(classification=dry if dry == physical else "templates differ", templates=views)
            else:
                signal["classification"] = "aligned stereo mix; snare tail unclassified"
            if overlaps:
                signal["classification"] = ("USB underrun overlaps window" if verified else
                                            "digital silence of unknown cause overlaps window")
            if z["reason"] == 8:
                signal["classification"] = "trigger refused; inspect mix for coincident notes"
            elif z["end_frame"] == z["start_frame"] and not z["dry_valid_mask"]:
                signal["classification"] = "slot ended before its first render"
        dry_points = []
        for bit, (block, field) in enumerate(zip(DRY_BLOCKS, ("dry_attack_peak", "dry_24ms_peak", "dry_48ms_peak", "dry_91ms_peak"))):
            age = block * m["ctl_frames"]
            observed = bool(z["dry_valid_mask"] & (1 << bit))
            status = ("measured" if observed else "not admitted" if z["reason"] == 8 else "already ended"
                      if z["end_frame"] != OPEN and z["end_frame"] <= z["start_frame"] + age
                      else "outside window" if z["start_frame"] + age >= m["recorded_frames"] else "unobserved")
            dry_points.append({"age_frames": age, "status": status, "peak": z[field] if observed else None})
        if any(v["status"] == "unobserved" for v in dry_points):
            issues.append(f"row {z['index']} lacks a scheduled per-voice peak while it owned the slot")
        strike = {"index": z["index"], "slot": z["slot"], "start_synth_frame": z["start_frame"],
                  "request_synth_frame": z["request_frame"], "voice_started": z["reason"] != 8,
                  "admission_delay_frames": None if z["reason"] == 8 else z["start_frame"] - z["request_frame"],
                  "end_synth_frame": None if z["end_frame"] == OPEN else z["end_frame"],
                  "duration_ms": None if z["end_frame"] == OPEN else 1000*(z["end_frame"]-z["start_frame"])/44100,
                  "reason": z["reason_name"], "reason_id": z["reason"], "dry_voice": dry_points,
                  "usb": times, "usb_span": span, "mix": signal}
        if note == 38:
            strike["dac_publications"] = z["dac_publications"]
        if z["reason"] == 7:
            issues.append(f"row {z['index']} ended with unresolved voice ownership")
        if z["reason"] in (1, 2):
            previous, trigger = z["older_half"], z["trigger_half"]
            def budget(h, cost):
                margin = h["wall_ticks"] + h["lag_ticks"] - m["threshold_ticks"]
                return {**h, "hook_ticks": cost, "margin_ticks": margin,
                        "part_us": dict(zip(("chord", "bass", "layer", "drums"), (h[f"part{i}_us"] for i in range(4)))),
                        "worker_us": h["worker_ticks"] / m["ticks_per_us"],
                        "main_wait_us": h["wait_ticks"] / m["ticks_per_us"],
                        "nested_irq_us": h["nested_ticks"] / m["ticks_per_us"],
                        "observer_may_cross_threshold": 0 < margin <= cost,
                        "observer_margin_assessment": ("within measured instrumentation cost" if 0 < margin <= cost else
                                "measured hooks alone do not account for excess; other observer costs remain possible" if margin > 0
                                else "threshold not exceeded"), "wall_plus_lag_us": (h["wall_ticks"] + h["lag_ticks"]) / m["ticks_per_us"],
                        "crosses_shed_threshold": h["wall_ticks"] + h["lag_ticks"] > m["threshold_ticks"]}
            strike["load"] = {"two_previous_halves": [budget(previous, z["prior_hook_ticks"]), budget(trigger, z["trigger_hook_ticks"])],
                              "threshold_us": m["threshold_ticks"]/m["ticks_per_us"], "target_us": m["target_us"],
                              "shed_category": z["shed_category"],
                              "shed_category_name": {1:"melodic release", 2:"polyphonic fifth", 3:"held voice",
                                                     4:"extra unison voice", 5:"one-shot"}.get(z["shed_category"]),
                              "budget_units": z["budget_units"],
                              "units_in_use": z["units_in_use"], "decision_phase_ticks": z["phase_ticks"],
                              "level_at_decision": z["level"]}
            strike["load"]["last_whole_dispatch_in_trigger_half"] = (
                {k: z[k] for k in ("predicted_chord_us", "predicted_drums_us", "actual_chord_us", "actual_drums_us")}
                if trigger["whole_part_costs_valid"] else None)
            if z["reason"] == 1 and release in ("rc22", "rc23", "rc24"):
                guard, supported = guard_evidence(z, m)
                strike["load"]["guard"] = {**guard, "supported": supported}
                if not supported:
                    issues.append(f"row {z['index']} lacks evidence for its guard decision")
            elif z["reason"] == 1 and not all(h["wall_ticks"] for h in (previous, trigger)):
                issues.append(f"row {z['index']} decision occurred before two measured halves were available")
            elif z["reason"] == 1 and not all(h["wall_ticks"] + h["lag_ticks"] > m["threshold_ticks"] for h in (previous, trigger)):
                issues.append(f"row {z['index']} lacks both measured threshold crossings")
        site = z["detail"] >> 16
        sites = "none room budget_repayment allocation stealing all_sound_off patch owner muted queue other cancelled".split()
        if release in ("rc22", "rc23", "rc24"):
            sites += ["reserve", "late_entry", "missed_boundary",
                      "dma_block_0", "dma_block_1", "dma_block_2", "dma_block_3",
                      "reserve_after_block_0", "reserve_after_block_1", "reserve_after_block_2"]
        strike["decision"] = {"part": z["detail"] & 255, "note": z["detail"] >> 8 & 255, "site": site,
                              "site_name": sites[site] if site < len(sites) else "unknown"}
        strikes.append(strike)
    # A different kit may have a different waveform. Also compare to independent
    # strikes from THIS take whose isolated drum contribution was measured late.
    # A periodic accompaniment can match a wet template. Label its provenance
    # and require the independent dry lifecycle to support any fallback label.
    controls = []
    for strike in (strikes if compare else []):
        frame = strike["usb"]["start"]["frame"]
        if frame is None or strike["mix"].get("USB_zero_spans_frames"):
            continue
        if not all(p["status"] == "measured" and p["peak"] > 0 for p in strike["dry_voice"]):
            continue
        if strike["duration_ms"] is not None and strike["duration_ms"] < 110:
            continue
        index = round(frame * REF_RATE / rate)
        if index + 440 <= len(band):
            controls.append((strike["index"], band[index:index+440]))
    if len(controls) >= 2:
        for strike in strikes:
            frame = strike["usb"]["start"]["frame"]
            witnesses = [(i, w) for i, w in controls if i != strike["index"]][:8]
            if frame is None or not witnesses or strike["reason_id"] == 8:
                continue
            own = [statistics.median(col) for col in zip(*(w for i, w in witnesses))]
            fitted = compare_kick(band, frame/rate, own)
            fitted["independent_control_rows"] = [i for i, w in witnesses]
            mix = strike["mix"]
            mix["same_capture_with_dry_controls"] = fitted
            duration = strike["duration_ms"]
            dry_sustained = all(p["peak"] for p in strike["dry_voice"])
            dry_cut = (strike["dry_voice"][0]["peak"] and duration is not None and 0 < duration <= 40 and
                       strike["dry_voice"][2]["status"] == "already ended")
            agrees = fitted["result"] == "sustained" and dry_sustained or fitted["result"] == "short" and dry_cut
            if agrees and mix["classification"] in ("unmatched attack", "templates differ", "indeterminate"):
                mix["archive_classification"] = mix["classification"]
                mix["classification"] = fitted["result"]
                mix["classification_basis"] = "same-capture stereo template and independent physical voice lifecycle"
    anchors = [(s["start_synth_frame"], s["usb"]["start"]["frame"]/rate) for s in strikes if s["usb"]["start"]["frame"] is not None]
    if len(anchors) >= 2 and all(y[1] >= x[1] for x, y in zip(anchors, anchors[1:])):
        # Only used for MIDI pairing and interval edges. USB dropouts or discarded ring
        # contents can move the host sample clock relative to the synth at any time.
        def estimate(frame):
            source, wav = min(anchors, key=lambda pair: abs(pair[0] - frame))
            return wav + (frame - source)/44100
        inside = (estimate(0), estimate(m["recorded_frames"]))
        for s in strikes:
            at = s["usb"]["start"]["frame"]
            when = (at/rate - (s["start_synth_frame"]-s["request_synth_frame"])/44100 if at is not None
                    else estimate(s["request_synth_frame"]))
            matches = [j for j, t in enumerate(note_times) if abs(t-when) <= .075]
            s["midi_candidates"] = matches
            if len(matches) == 1 and matches[0] not in used_notes:
                used_notes.add(matches[0])
                s["midi_received_s"] = note_times[matches[0]]
                s["midi_time_basis"] = "exact start sample + synth request offset" if at is not None else "nearest USB anchor + synth-frame interval"
            else:
                issues.append(f"row {s['index']} lacks an unambiguous MIDI {note} note-on")
        extra = [index for index, t in enumerate(note_times) if inside[0]+.075 < t < inside[1]-.075 and index not in used_notes]
        if extra:
            issues.append(f"{len(extra)} unpaired MIDI {note} note-ons inside the traced window")
    else:
        inside = None
        issues.append("not enough ordered, unique stereo signatures to place the trace in the WAV")
    unmatched = [s["index"] for s in strikes if s["usb"]["start"]["status"] != "matched" or
                 (s["end_synth_frame"] is not None and s["usb"]["end"]["status"] != "matched")]
    if unmatched:
        issues.append(f"rows with missing or ambiguous PCM boundaries: {unmatched}")
    for strike in (strikes if not silent else []):
        cls = strike["mix"]["classification"]
        if cls not in ("short", "sustained", "USB underrun overlaps window",
                       "trigger refused; inspect mix for coincident notes", "slot ended before its first render",
                       "no exact start witness", "aligned stereo mix; snare tail unclassified"):
            issues.append(f"row {strike['index']} acoustic outcome: {cls}")
    if compare and m["count"] and not any(s["mix"]["classification"] in ("short", "sustained") for s in strikes):
        issues.append("reference kick could not be identified in the received mix")
    relationship = collections.defaultdict(collections.Counter)
    for strike in strikes:
        cls = strike["mix"]["classification"]
        duration = strike["duration_ms"]
        dry = strike["dry_voice"]
        if cls in ("short", "sustained") and not any(p["peak"] for p in dry):
            issues.append(f"row {strike['index']} matched the mixed waveform but lacks a positive isolated drum sample")
        if cls == "short" and duration is not None and duration <= 22:
            cross = "short in the recorded mix; the voice ended by 22 ms"
        elif cls == "short" and any(p["peak"] for p in dry[2:]):
            cross = "short in the recorded mix; isolated drum contribution still present later"
        elif cls == "sustained" and duration is not None and duration < 70:
            cross = "kick-like component continues in the mix after the voice ended"
        elif cls == "sustained" and dry[3]["peak"]:
            cross = "sustained in the mix and still rendered by the voice at 91 ms"
        else:
            cross = None
        strike["voice_and_output"] = cross
        relationship[strike["reason"]][cls] += 1
    stats = {k:(session["after"]["usb"][k]-session["before"]["usb"][k]) & 0xffffffff
             for k in ("packets", "underruns", "overruns", "missed_usb_frames", "host_holds", "audio_halves", "audio_late", "audio_stale")}
    verified_zeros = sum(q["status"].startswith("one device") for q in zero_evidence)
    if stats["underruns"] > verified_zeros:
        issues.append(f"{stats['underruns']-verified_zeros} device underruns lack a uniquely bracketed digital-zero episode")
    report = {"firmware": identity, "capture": str(directory.resolve()), "status": "partial" if issues else "complete",
               "editor_selected_pattern_before_after": [before["pattern"], after["pattern"]],
              "status_scope": "Acquisition and trace integrity; the acoustic result and incomplete end windows are reported for each strike.",
              "issues": issues, "sample_rate": rate, "metadata": m, "synth_window_in_wav_s_estimated": inside,
              "target_note": note, f"midi_note{note}_total_recorded": len(note_times), "midi_unique_pairs": len(used_notes),
              "audio_evidence": {"nonzero_samples_left_right": nonzero, "all_zero": silent,
                                 "status": ("inconclusive: all-zero stereo WAV" if silent else
                                            "kick template comparison" if compare else "stereo mix; snare tail unclassified")},
              "wav_sha256": hashlib.sha256((directory/wav_name(release)).read_bytes()).hexdigest(), "usb_delta": stats,
              "digital_zero_runs": zero_evidence, "acoustic_reference_sha256": hashlib.sha256(refpath.read_bytes()).hexdigest() if compare else None,
              "overhead": {"max_measured_hook_us_in_one_half": m["hook_max_ticks"]/m["ticks_per_us"],
                           "near_threshold_rows": [s["index"] for s in strikes if s["reason_id"]==1 and
                               any(q["observer_may_cross_threshold"] for q in s["load"]["two_previous_halves"])]},
              "acoustic_windows_ms": WINDOWS if compare else [], "acoustic_classes": dict(collections.Counter(s["mix"]["classification"] for s in strikes)),
              "firmware_reasons": dict(collections.Counter(s["reason"] for s in strikes)),
              "acoustic_classes_by_firmware_reason": {k: dict(v) for k, v in relationship.items()}, "strikes": strikes}
    if note == 38:
        report["publication_evidence_scope"] = (
            "Newest first. Slack is deadline minus elapsed at the DAC store in ticks and microseconds. "
            "Lag and nested interrupt ticks refer to the publication's half. Worker and wait ticks cover dry-voice "
            "jobs for that block. USB queue depth is in host-rate stereo frames at release. "
            "Zero records means no witnessed publication is available for this release.")
    write_json(directory / "result.json", report)
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    config = HERE / "capture-release.txt"
    releases = tuple(FIRMWARE_BY_RELEASE)
    if config.exists():
        selected = config.read_text().strip()
        if selected not in releases:
            parser.error(f"unknown packaged release in {config}")
        releases = (selected,)
    parser.add_argument("--release", choices=releases, default=releases[0],
                        help="exact firmware release (fixed in each distributed capture kit)")
    parser.add_argument("--note", type=int, choices=tuple(DRUM_NAMES), default=36,
                        help="MIDI drum note (36 kick by default, 38 snare on rc24)")
    op = parser.add_mutually_exclusive_group()
    op.add_argument("--analyze", type=Path, help="re-analyze an existing capture, offline")
    op.add_argument("--out", type=Path, help="new directory for one physical capture")
    parser.add_argument("--reference", type=Path, default=HERE/"cf-kick-reference.json", help="dual reference templates")
    parser.add_argument("--wait-play", type=float, default=120, help="maximum passive wait for ordinary playback (seconds)")
    args = parser.parse_args(argv)
    if not supports_note(args.release, args.note):
        parser.error("--note 38 requires rc24")
    if not 0 <= args.wait_play <= 3600:
        parser.error("--wait-play must be between 0 and 3600 seconds")
    drum = DRUM_NAMES[args.note]
    directory = args.analyze or args.out or (Path.cwd() / datetime.datetime.now().astimezone().strftime(f"FM1-{args.release}-{drum}-%Y%m%d-%H%M%S"))
    owns_result = bool(args.analyze and directory.is_dir())
    try:
        if not args.analyze:
            if args.note == 36:
                load_reference(args.reference)
            require(sys.platform == "darwin", "physical capture requires macOS CoreAudio")
            directory.mkdir(parents=True, exist_ok=False)
            owns_result = True
            capture(directory, compile_helper(directory), args.wait_play, args.release, args.note)
        report = evidence(directory, args.reference, args.release, args.note)
        print(f"{report['status']}: {len(report['strikes'])} {drum} strikes; {report['acoustic_classes']}; {directory/'result.json'}")
        for issue in report["issues"]:
            print(issue, file=sys.stderr)
        return 0 if report["status"] == "complete" else 2
    except (InstallError, ImportError, RuntimeError, OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f"{directory}: {error}", file=sys.stderr)
        if owns_result and not (args.analyze and isinstance(error, IdentityMismatch)):
            write_json(directory / "result.json", {"status": "failed", "error": str(error)})
        return 1


if __name__ == "__main__":
    sys.exit(main())
