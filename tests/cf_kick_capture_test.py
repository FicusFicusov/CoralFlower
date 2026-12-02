#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Exercise the release-specific host capture paths without opening any device."""
import array
import contextlib
import copy
import io
import json
import math
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
from unittest.mock import patch
import wave

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/"tools"))
import cf_kick_capture as c
from fm1_install import bk_u32
from cf_usb_audio_stats import NAMES
from cf_ui_stats import NAMES as UI_NAMES


def reply(kind, words):
    return [1, kind, len(words), *(b for x in words for b in bk_u32(x))]


def wire_stats(names, vals):
    return [1, len(names), *(b for n in names for b in bk_u32(vals.get(n, 0)))]


def fixture(path, release="rc20", note=36):
    rate = 44100
    total = rate * 24
    arm = 2 * rate
    base = 1000
    reasons = [1, 2, 3, 4, 5, 6, 8, 0]
    widths = [16, 17, 24, 18, 275, 275, 0, None]
    starts = [(i*2*rate+3200)//32*32 for i in range(7)] + [16*rate-512]
    samples = array.array("h")
    # Unique, quiet, deterministic stereo accompaniment, including between all kicks.
    rnd = 0x12345678
    for i in range(total):
        rnd = (1664525*rnd+1013904223) & 0xffffffff
        samples.extend(((rnd >> 16) % 141 - 70, (rnd & 65535) % 117 - 59))
    for frame, width in zip(starts, widths):
        at = arm + frame
        duration = min((width * 32 if width is not None else rate), rate//3)
        for j in range(duration):
            t = j/rate
            snd = round(8000*math.exp(-t/.11)*math.sin(2*math.pi*(56*t+5*(1-math.exp(-t/.025)))))
            samples[2*(at+j)] += snd
            samples[2*(at+j)+1] += snd
    # One digital silence placed *after* a short kick's end marker, overlapping
    # its acoustic comparison window. One real-time notification will query CMD80.
    gap = arm + starts[2] + round(.041*rate)
    samples[2*gap:2*(gap+221)] = array.array("h", [0]) * 442
    pcm = samples.tobytes()
    with wave.open(str(path/c.WAV), "wb") as w:
        w.setparams((2,2,rate,total,"NONE","PCM"))
        w.writeframes(pcm)
    quantum = 512
    info = dict(device="CoralFlower In", transport="USB", rate=rate, channels=2, malformed=0,
                frames=total, wanted=total, callbacks=(total+quantum-1)//quantum, mach_numer=1, mach_denom=1)
    c.write_json(path/"audio-format.json",info)
    with (path/"audio-callbacks.tsv").open("w") as out:
        out.write("host_ticks\tsample_time\tframes\tflags\n")
        for i in range(0,total,quantum):
            out.write(f"{int((base+i/rate)*1e9)}\t{i}\t{quantum}\t7\n")
    def prefix(frame, offset):
        return struct.unpack_from("<4I",pcm,(arm+frame+offset)*4)
    rows = []
    for ix,(f,r,n) in enumerate(zip(starts,reasons,widths)):
        end = f + 32*n if n is not None else c.OPEN
        h = [59129,170,1021,7322,554,674,0,721,364,65|(4<<8)|(8<<16)|(12<<24)]
        dry_mask = sum(1<<j for j,b in enumerate(c.DRY_BLOCKS) if (n is None or b < n) and f+b*32<16*rate)
        peaks = [2100,1548,1100,541]
        site = 12 if release in ("rc22", "rc23", "rc24") and r == 1 else 1
        data = [13,ix,f,end,r,2,(site<<16)|(note<<8)|3,4096,1,int(end!=c.OPEN)]
        for off in (0,16):
            for pos in (f,end):
                data.extend(prefix(pos,off) if pos!=c.OPEN else [0,0,0,0])
        trigger=h[:];trigger[0]=59020
        data += h+trigger+[16,17,5,0,dry_mask,*[a if dry_mask>>j&1 else 0 for j,a in enumerate(peaks)],56,60,700,400,680,405,f]
        rows.append(reply(1,data))
    m = [13,2,16*rate,48,len(rows),0,44100,24,59160,2379,128,32,61,note,0]
    arrival = [base + (arm+s)/rate + .009 for s in starts]
    bands = c.band_signal(samples,rate)
    at = round((arm+starts[5])*c.REF_RATE/rate)
    good = list(bands[at:at+440])
    c.write_json(path/"ref.json",dict(schema=1,band_rate=4000,dry=good,physical=good))
    return m, rows, arrival, base, gap


def publication_page(row, index):
    end = c.bk_r32(row, 3 + 5 * c.HEAD.index("end_frame"))
    reason = c.bk_r32(row, 3 + 5 * c.HEAD.index("reason"))
    count = 0 if reason in (0, 8) else 4
    words = [13, index, 38, count, 192 if count else 0, 221 if count else 0]
    for age in range(count):
        frame = end - 32 * (age + 1)
        block = frame // 32 % 4
        deadline = (128 + 32 * block) * 544
        slack = -17 if age == 0 else 83 + age
        words.extend((frame, block, deadline - slack, deadline, 1180, 320, 357, 81, 1))
    return reply(2, words + [0] * ((4 - count) * 9))


def replace_word(payload, index, value):
    payload[3 + 5 * index:3 + 5 * (index + 1)] = bk_u32(value)


def exercise(work, release, note=36):
    wrong_releases = [other for other in c.FIRMWARE_BY_RELEASE if other != release]
    identity = c.FIRMWARE_BY_RELEASE[release]
    src = work/"source"; src.mkdir()
    m, rows, arrival, base, gap = fixture(src, release, note)
    arm_args = [1] if note == 36 else [1, 38]
    output = work/"capture"
    script = work/"fake-recorder.py"
    script.write_text("#!"+sys.executable+"\n"+'''
from pathlib import Path
import shutil,sys,time
work=Path(__file__).parent
for file in (work/"source").iterdir():
    if file.name!="ref.json": shutil.copy2(file,Path(sys.argv[1])/file.name)
print("recording",flush=True)
for i in range(500):
    if (work/"armed").exists(): break
    time.sleep(.01)
else: sys.exit(3)
(work/"zero-detected").touch()
print("zero GAP_FRAME",flush=True)
time.sleep(.14)
(work/"complete").touch()
'''.replace("GAP_FRAME",str(gap)))
    script.chmod(0o755)
    audio = {"channels":2,"packets":0,"sample_rate":44100}
    ui = {"transport_flags":8,"pattern":3,"hardware_counters":1}
    cmdlog = []
    sleeps = []
    class Link:
        generation = 12
        first_ui = True
        link = SimpleNamespace(close=lambda: None)
        def request(self,cmd,args):
            cmdlog.append((cmd, args))
            if cmd==80:
                audio["underruns"]=int((work/"zero-detected").exists())
                return wire_stats(NAMES,audio)
            if cmd==83:
                if self.first_ui:
                    self.first_ui=False
                    return wire_stats(UI_NAMES,{**ui,"transport_flags":0})
                return wire_stats(UI_NAMES,ui)
            assert cmd==87
            if args==arm_args:
                self.generation=13
                (work/"armed").touch()
                audio["packets"]=24000
                armed = m[:]; armed[1:3]=[1,0];armed[4]=0
                return reply(0,armed)
            if not args:
                if self.generation==13:return reply(0,m)
                prev=m[:];prev[:3]=[12,0,0];prev[4]=0
                if release == "rc24":
                    prev[c.META.index("target_note")] = 38 if note == 36 else 36
                return reply(0,prev)
            assert (work/"complete").exists()
            if args[0]==3:
                assert note==38
                return publication_page(rows[args[1]], args[1])
            assert args[0]==2
            return rows[args[1]]
    class Observer:
        ix = 0
        sent_other = False
        def get_ports(self): return [c.PORT]
        def open_port(self,ix): assert ix==0
        def ignore_types(self,**opts): assert opts['sysex']
        def close_port(self): pass
        def get_message(self):
            if not (work/"armed").exists() or self.ix==len(arrival):return None
            if not self.sent_other:
                self.sent_other=True
                return ([0x99,38 if note==36 else 36,100],.01)
            self.ix+=1
            return ([0x99,note,100],.01)
    observer=Observer()
    def now():
        if threading.current_thread() is not threading.main_thread():
            return arrival[observer.ix-1]
        if (work/"complete").exists(): return base+24.3
        if (work/"zero-detected").exists(): return base+(gap+221)/44100+.02
        return base+2
    clock=SimpleNamespace(monotonic=now, sleep=sleeps.append)
    link=Link()
    with patch.dict(sys.modules,rtmidi=SimpleNamespace(MidiIn=lambda **opts:observer)), \
         patch.object(c,"time",clock),patch.object(c,"open_backup",return_value=(link,(identity,"coralflower"))), \
         patch.object(c,"compile_helper",return_value=script), patch.object(c,"MidiBackend",lambda:None), \
         patch.object(c.sys,"platform","darwin"):
        for wrong_release in wrong_releases:
            wrong = work/("wrong-"+wrong_release)
            with contextlib.redirect_stderr(io.StringIO()):
                assert c.main(["--release",wrong_release,"--out",str(wrong),"--reference",str(src/"ref.json")])==1
            assert cmdlog == [] and not (work/"armed").exists() and not list(wrong.glob("*.wav"))
            assert json.loads((wrong/"session.json").read_text())["firmware"]==identity
        args = (["--release",release] if release!="rc20" else [])
        ref = src/"ref.json"
        if note == 38:
            args.extend(["--note","38"])
            ref = src/"absent-kick-reference.json"
        assert c.main([*args,"--out",str(output),"--reference",str(ref)])==0
    assert sleeps==[1.]
    assert [op for op in cmdlog if op[0]==87 and op[1][:1]==[1]]==[(87,arm_args)]
    assert [op for op in cmdlog if op[0]==87 and op[1][:1]==[2]]==[(87,[2,i]) for i in range(len(rows))]
    assert [op for op in cmdlog if op[0]==87 and op[1][:1]==[3]]==(
        [(87,[3,i]) for i in range(len(rows))] if note==38 else [])
    report=json.loads((output/"result.json").read_text())
    assert report["firmware"]==identity and (output/c.wav_name(release)).is_file()
    assert all(not (output/c.wav_name(other)).exists() for other in wrong_releases)
    assert json.loads((output/"session.json").read_text())["firmware"]==identity
    original = [(output/name).read_bytes() for name in ("trace.json","result.json")]
    for wrong_release in wrong_releases:
        with contextlib.redirect_stderr(io.StringIO()):
            assert c.main(["--release",wrong_release,"--analyze",str(output),"--reference",str(src/"ref.json")])==1
        assert original==[(output/name).read_bytes() for name in ("trace.json","result.json")]
    assert len(report["strikes"])==len(rows) and report['midi_unique_pairs']==len(rows)
    assert {e[2] for e in json.loads((output/"midi.json").read_text())}=={note}
    assert report["target_note"]==note and report[f"midi_note{note}_total_recorded"]==len(rows)
    assert not report["audio_evidence"]["all_zero"] and min(report["audio_evidence"]["nonzero_samples_left_right"])>0
    assert [x['reason_id'] for x in report['strikes']]==[1,2,3,4,5,6,8,0]
    assert report['strikes'][2]['mix']['classification']=='USB underrun overlaps window'
    assert report['strikes'][0]['load']['last_whole_dispatch_in_trigger_half']['actual_drums_us']==405
    if note==36:
        assert [x['mix']['classification'] for x in report['strikes'][:2]]==['short','short']
        assert report['strikes'][5]['mix']['classification']=='sustained'
    else:
        check_snare(output, report, original)
    assert report['strikes'][0]['dry_voice'][2]['status']=='already ended'
    assert report['strikes'][5]['dry_voice'][2]['status']=='measured'
    assert report['strikes'][0]['load']['two_previous_halves'][0]['crosses_shed_threshold']
    assert report['strikes'][0]['load']['two_previous_halves'][1]['observer_may_cross_threshold']
    # A real wire mutation with a missing word must never be accepted.
    try:c.row(rows[0][:-1],dict(zip(c.META,m)),0)
    except c.EvidenceError:pass
    else:raise AssertionError("truncated reply accepted")
    # A stale generation must never be joined to the current take.
    bad=rows[0][:];bad[3]=12
    try:c.row(bad,dict(zip(c.META,m)),0)
    except c.EvidenceError:pass
    else:raise AssertionError("stale generation accepted")
    # Change one exact stereo signature. The other evidence is still saved but
    # this strike must not be presented as an acoustic confirmation.
    wire=json.loads((output/"trace-wire.json").read_text())
    if release=="rc24":
        check_silent_wav(output, args, report, note)
    word=len(c.HEAD)+8
    replace_word(wire["pages"][0],word,c.bk_r32(wire["pages"][0],3+5*word)^0x100)
    replace_word(wire["pages"][1],c.HEAD.index('reason'),7)
    replace_word(wire["pages"][2],c.HEAD.index('reason'),1)
    replace_word(wire["pages"][2],len(c.HEAD)+16+len(c.HALF),10)
    replace_word(wire["header"],c.META.index('overflow'),4)
    replace_word(wire["header"],c.META.index('wrong_pattern_blocks'),1)
    # A random run of digital zeros without the corresponding counter increment
    # must not inherit the positive diagnosis of the preceding run.
    sess=json.loads((output/"session.json").read_text())
    for shot in [*sess["zero_checks"],sess["after"]]:
        shot['usb']['underruns']=0
    c.write_json(output/"session.json",sess)
    c.write_json(output/"trace-wire.json",wire)
    with contextlib.redirect_stderr(io.StringIO()):
        assert c.main([*args,"--analyze",str(output),"--reference",str(src/"ref.json")])==2
    bad_result=json.loads((output/"result.json").read_text())
    assert bad_result["strikes"][0]["mix"]["classification"]=="no exact start witness"
    assert bad_result["strikes"][0]["usb"]["end"]["status"]=="matched"
    assert len(bad_result["issues"])==6, bad_result["issues"]
    assert c.match(bytes(1000),[0]*4,[0]*4,1)['status']=='ambiguous'
    # Corrupt input continuity, keep WAV identical. Fail before inference.
    path=output/"audio-callbacks.tsv"
    callback=path.read_text().splitlines();dc=callback[2].split('\t');dc[1]=str(int(dc[1])+1);callback[2]='\t'.join(dc)
    path.write_text('\n'.join(callback)+'\n')
    with contextlib.redirect_stderr(io.StringIO()):
        assert c.main([*args,"--analyze",str(output),"--reference",str(src/"ref.json")])==1
    assert json.loads((output/"result.json").read_text())["status"]=="failed"
    print(f"PASS {release} MIDI {note} firmware identity, WAV, result and mismatch rejection before arming;")
    print("PASS single-arm/24s PCM + frozen rows + distinct causes + deadline context + selected MIDI alignment;")
    print("PASS broken generation, truncated page, altered/ambiguous anchors, overflow, unexplained ownership, missing budget crossing, broken input clock")


def check_snare(output, report, original):
    strike = report["strikes"][0]
    history = strike["dac_publications"]
    assert history["count"] == 4 and history["release_after_publish_us"] == 8
    assert history["usb_buffer_frames"] == 221
    first = history["records"][0]
    assert first["slack_ticks"] == -17 and first["slack_us"] == -17/24
    assert first["publication_frame"] == strike["end_synth_frame"] - 32
    assert [first[k] for k in ("lag_ticks", "nested_ticks", "worker_ticks", "wait_ticks", "layout")] == [1180, 320, 357, 81, 1]
    assert history["records"][1]["slack_ticks"] == 84
    assert report["strikes"][-1]["dac_publications"]["records"] == []
    assert strike["load"]["guard"]["supported"] and strike["decision"]["site_name"] == "reserve"
    assert report["acoustic_reference_sha256"] is None and report["acoustic_windows_ms"] == []
    assert strike["mix"]["classification"] == "aligned stereo mix; snare tail unclassified"
    assert all("templates" not in s["mix"] and "same_capture_with_dry_controls" not in s["mix"] for s in report["strikes"])
    # A request to analyze a different note must preserve the existing successful result.
    with contextlib.redirect_stderr(io.StringIO()):
        assert c.main(["--release", "rc24", "--analyze", str(output)]) == 1
    assert original == [(output/name).read_bytes() for name in ("trace.json", "result.json")]
    wire = json.loads((output/"trace-wire.json").read_text())
    def rejected(bad):
        try:
            c.unpack(bad, 38)
        except c.EvidenceError:
            return
        raise AssertionError("invalid frozen snare history accepted")

    def mutate(index, value, page=0):
        bad = copy.deepcopy(wire)
        replace_word(bad["publication_pages"][page], index, value)
        return bad

    for field, value in (("generation", 12), ("index", 1), ("target_note", 36), ("count", 5),
                         ("usb_buffer_frames", 513)):
        rejected(mutate(c.PUB_HEAD.index(field), value))
    offset = len(c.PUB_HEAD)
    for field, value in (("publication_frame", strike["end_synth_frame"]), ("block", (first["block"]+1)%4),
                         ("publication_frame", first["publication_frame"]-128), ("layout", 128),
                         ("deadline_ticks", first["deadline_ticks"]+1), ("elapsed_ticks", first["lag_ticks"]-1),
                         ("nested_ticks", first["elapsed_ticks"])):
        rejected(mutate(offset + c.PUB_FIELDS.index(field), value))
    rejected(mutate(offset + len(c.PUB_FIELDS), first["publication_frame"] - 5*32))
    rejected(mutate(offset, 1, page=7))  # nonzero unused records
    rejected(mutate(c.PUB_HEAD.index("release_after_publish_ticks"), 1, page=7))
    rejected(mutate(c.PUB_HEAD.index("usb_buffer_frames"), 1, page=6))  # queue cancellation
    for edit in (lambda w: w["publication_pages"].pop(), lambda w: w["publication_pages"][0].pop(),
                 lambda w: w["publication_pages"][0].__setitem__(1, 1),
                 lambda w: replace_word(w["header"], c.META.index("target_note"), 36),
                 lambda w: replace_word(w["pages"][0], c.HEAD.index("detail"), (12 << 16) | (36 << 8) | 3)):
        bad = copy.deepcopy(wire)
        edit(bad)
        rejected(bad)
    # An actual release in the trace's first block can have a queue reading but no publication yet.
    no_history = copy.deepcopy(wire)
    for field in ("start_frame", "end_frame"):
        replace_word(no_history["pages"][0], c.HEAD.index(field), 0)
    replace_word(no_history["pages"][0], c.ROW_WORDS-1, 0)  # request_frame
    no_history["publication_pages"][0] = reply(2, [13, 0, 38, 0, 0, 37] + [0]*36)
    decoded = c.unpack(no_history, 38)["rows"][0]["dac_publications"]
    assert decoded["release_after_publish_us"] is None and decoded["usb_buffer_frames"] == 37 and not decoded["records"]
    # Truncating a complete trail to three perfectly ordered, properly padded entries must fail.
    truncated = copy.deepcopy(wire)
    replace_word(truncated["pages"][0], c.HEAD.index("end_frame"), 50304)
    complete = publication_page(truncated["pages"][0], 0)
    truncated["publication_pages"][0] = complete
    assert c.unpack(truncated, 38)["rows"][0]["dac_publications"]["count"] == 4
    replace_word(complete, c.PUB_HEAD.index("count"), 3)
    for i in range(c.PUB_WORDS - len(c.PUB_FIELDS), c.PUB_WORDS):
        replace_word(complete, i, 0)
    rejected(truncated)
    # A still-running generation must never be queried for either page type.
    header = wire["header"][:]
    replace_word(header, c.META.index("state"), 1)
    def read(cmd, args):
        assert cmd == 87 and args == []
        return header
    try:
        c.frozen(SimpleNamespace(request=read), 13, 38)
    except c.EvidenceError:
        pass
    else:
        raise AssertionError("live publication history accepted")
    print("PASS snare exact DAC history, signed margins, queue depth, dry evidence and rejection of malformed/future/stale pages")


def check_silent_wav(output, args, original, note):
    wav = output/c.wav_name("rc24")
    saved = wav.read_bytes()
    with wave.open(str(wav), "rb") as src:
        fmt = src.getparams()
    try:
        with wave.open(str(wav), "wb") as dst:
            dst.setparams(fmt)
            dst.writeframes(bytes(fmt.nframes*fmt.sampwidth*fmt.nchannels))
        with contextlib.redirect_stderr(io.StringIO()), patch.object(c, "compare_kick", side_effect=AssertionError):
            assert c.main([*args, "--analyze", str(output), "--reference", str(output/"absent.json")]) == 2
        silent = json.loads((output/"result.json").read_text())
    finally:
        wav.write_bytes(saved)
    assert silent["status"]=="partial" and silent["audio_evidence"]["all_zero"]
    assert silent["audio_evidence"]["nonzero_samples_left_right"]==[0,0]
    assert "inconclusive" in silent["audio_evidence"]["status"]
    assert silent["midi_unique_pairs"]==0 and silent[f"midi_note{note}_total_recorded"]==len(original["strikes"])
    assert silent["firmware_reasons"]==original["firmware_reasons"] and silent["usb_delta"]==original["usb_delta"]
    for before, after in zip(original["strikes"],silent["strikes"]):
        for field in ("duration_ms","reason_id","dry_voice","decision","load","dac_publications"):
            assert after.get(field)==before.get(field)
        assert "inconclusive" in after["mix"]["classification"] and after["voice_and_output"] is None
        assert after["usb_span"] is None
    print(f"PASS all-zero MIDI {note} retains device lifecycle, timing and USB counters; audible result is inconclusive")


def check_guard_decisions():
    m = {"ticks_per_us": 24, "target_us": 2379, "half_frames": 128, "ctl_frames": 32,
         "threshold_ticks": 2466 * 24}
    def valid(site, value, wall=2500*24):
        z = {"detail": site << 16, "phase_ticks": value, "trigger_half": {"wall_ticks": wall, "lag_ticks": 0}}
        return c.guard_evidence(z, m)[1]
    assert valid(12, 100*24) and not valid(12, 150*24)
    assert not valid(12, 0, 2000*24)
    assert valid(13, 2466*24) and not valid(13, 2400*24)
    assert valid(14, 1) and not valid(14, 0)
    for block in range(4):
        floor = (128 + block*32)*544 - (128*544 - 2466*24)
        assert valid(15+block, floor) and not valid(15+block, floor-1)
    for block in range(3):
        minimum = ((2379*24//4)*(block+1))//24
        assert valid(19+block, (minimum << 16) | 27)
        assert not valid(19+block, ((minimum-1) << 16) | 27)
    assert not valid(22, 0)
    print("PASS rc22 reserve, fresh block costs, predicted entry, skipped boundary and all four publication deadlines")


if __name__=="__main__":
    check_guard_decisions()
    for release in ("rc20", "rc21", "rc22", "rc23", "rc24"):
        with tempfile.TemporaryDirectory() as temp:
            exercise(Path(temp),release)
    with tempfile.TemporaryDirectory() as temp:
        exercise(Path(temp),"rc24",38)
