#!/usr/bin/env python3
"""Review one FM-1 four-part qualification take. Exit 1 for a defect, 2 for missing evidence."""
import argparse
import json
import wave
from pathlib import Path

import numpy as np


def chord_windows(events):
    """Stable four-note intervals. Note-offs and short arpeggios are excluded."""
    held = set()
    start = None
    windows = []
    for time, status, note, velocity in events:
        if status not in (0x80, 0x90):
            continue
        if status == 0x90 and velocity:
            held.add(note)
        else:
            held.discard(note)
        if len(held) >= 4 and start is None:
            start = time
        if len(held) < 4 and start is not None:
            if time - start > 0.05:
                windows.append((start, time))
            start = None
    return windows


def review(folder):
    defects, missing = [], []
    def read(name):
        path = folder / name
        if path.is_file():
            return json.loads(path.read_text())
        missing.append(name)
        return None

    passive, measurement = read('passive.json'), read('measurement.json')
    fmt = read('audio-format.json')
    if passive and measurement and fmt:
        events = measurement['midi']
        for channel in (0, 1, 2, 9):
            if not any(s == 0x90 + channel and v for _, s, _, v in events):
                missing.append(f'MIDI note-on on channel {channel + 1}')
        windows = chord_windows(events)
        if not windows:
            missing.append('sustained four-note MIDI chords')
        # This lower bound can reject old takes, but cannot certify any one chord.
        observed = sum(passive['pitches'][4:])
        if observed < len(windows):
            defects.append(f'{len(windows)} distinct four-note holds, only {observed} four-pitch observations in the entire take')
        if 'dry' in passive and len(passive['dry']) == 4:
            if any(s == 0x99 and v for _, s, _, v in events) and passive['dry'][3] == 0:
                defects.append('drum track produced no dry PCM despite MIDI triggers')
        else:
            missing.append('four dry track counters')
        if passive['ui_long_frames']:
            defects.append(f"HOME gaps over 100 ms: {passive['ui_long_frames']}")
        for key in ('underruns', 'overruns'):
            if key not in passive or passive[key] < 0:
                missing.append(f'continuous USB {key} counter')
            elif passive[key]:
                defects.append(f"USB {key} during the take: {passive[key]}")
        if 'before' in measurement and 'after' in measurement:
            before = measurement['before']['render']
            after = measurement['after']['render']
            if after['ms'] <= before['ms']:
                missing.append('continuous HOME clock')
            elif after['updates'] == before['updates']:
                defects.append('HOME animation produced no frames during playback')
            elif after['updates'] < before['updates']:
                missing.append('continuous HOME frame counter')
        else:
            missing.append('HOME frame counter over the take')
        times = np.loadtxt(folder/'audio-callbacks.tsv', skiprows=1, ndmin=2)
        with wave.open(str(folder/'capture.wav')) as wav:
            rate = wav.getframerate()
            if (wav.getnchannels(), wav.getsampwidth(), rate) != (2, 2, 48000):
                raise ValueError('expected 48 kHz stereo PCM16 from the FM-1')
            raw = np.frombuffer(wav.readframes(wav.getnframes()), '<i2').reshape(-1, 2)
        if not events or not len(raw) or len(times)<2 or fmt['malformed'] or len(raw)!=fmt['frames'] or times[:,2].sum()<len(raw):
            raise ValueError('incomplete USB or MIDI capture')
        host_time = times[:,0] * fmt['mach_numer'] / fmt['mach_denom'] / 1e9
        offsets = np.r_[0, np.cumsum(times[:-1,2])]
        if events[0][0] < host_time[0] or events[-1][0] > host_time[-1]+times[-1,2]/rate+0.05:
            missing.append('matching MIDI and USB time ranges')
        if np.any(np.diff(times[:,1]) != times[:-1,2]):
            defects.append('discontinuous CoreAudio sample timestamps')
        lo, hi = np.interp([events[0][0],events[-1][0]],host_time,offsets).astype(int)
        silent = np.all(raw[lo:hi] == 0, axis=1)
        edges = np.diff(np.r_[False,silent,False].astype('i1'))
        starts, ends = np.flatnonzero(edges==1), np.flatnonzero(edges==-1)
        for start,end in zip(starts, ends):
            if end-start>=48:
                defects.append(f'USB mix at {(lo+start)/rate:.6f} s: {end-start} consecutive silent stereo frames')
    score = read('score.json')
    if score is not None:
        if len(score)!=3 or any(len(row)!=6 for row in score):
            raise ValueError('invalid melodic voice probe schema')
        for name,(wanted,lost,blocks,silent,first,note) in zip(('chord','bass','layer'),score):
            if not wanted or not blocks:
                missing.append(f'{name} expected notes')
            if lost:
                defects.append(f'{name}: {lost}/{wanted} expected pitch observations absent from PCM, first MIDI {note} in block {first}')
            if silent:
                defects.append(f'{name}: {silent}/{blocks} sampled blocks silent during held notes')
    trace=read('snare.json')
    if trace is not None:
        meta=trace['metadata']; rows=trace['rows']
        if (meta['target_note']!=38 or meta['state']!=2 or meta['overflow'] or meta['wrong_pattern_blocks']
                or len(rows)!=meta['count'] or not rows):
            missing.append('complete snare trace for pattern A')
        for row in rows:
            if row['reason_name'] in ('deadline','voice budget / eviction','slot replacement','state / owner loss','trigger not admitted'):
                duration=(row['end_frame']-row['start_frame'])*1000/meta['sample_rate']
                defects.append(f"snare hit {row['index']} at frame {row['start_frame']}: {row['reason_name']} after {duration:.2f} ms")
            elif row['reason_name'] not in ('window ended','same-lane retrigger','natural decay','explicit mute / stop'):
                missing.append(f"unclassified snare hit {row['index']}")
            if not (row['dry_valid_mask']&1) or not row['dry_attack_peak']:
                missing.append(f"snare hit {row['index']}: no measured attack")
    return {'take':folder.name,'status':'FAIL' if defects else 'INCOMPLETE' if missing else 'NO_DETECTED_DEFECT',
            'defects':defects,'missing':missing}


if __name__ == '__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder',type=Path)
    args=parser.parse_args()
    try:
        result=review(args.folder)
    except (OSError,KeyError,ValueError,TypeError,wave.Error) as e:
        result={'take':str(args.folder),'status':'INCOMPLETE','error':str(e)}
    print(json.dumps(result,indent=2,ensure_ascii=False))
    raise SystemExit({'FAIL':1,'INCOMPLETE':2,'NO_DETECTED_DEFECT':0}[result['status']])
