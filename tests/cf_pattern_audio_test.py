"""Exercise the four-part take reviewer with isolated failures on a playing mix."""
import json
import sys
import tempfile
import unittest
import wave
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from cf_pattern_audio import review


class PatternTakeTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.take = Path(temp.name)
        self.score = [[4, 0, 1, 0, 0, 0], [1, 0, 1, 0, 0, 0], [1, 0, 1, 0, 0, 0]]
        self.write('score', self.score)
        self.snare = {
            'metadata': {'target_note': 38, 'state': 2, 'overflow': 0, 'wrong_pattern_blocks': 0,
                         'sample_rate': 44100, 'count': 1},
            'rows': [{'index': 0, 'start_frame': 32, 'end_frame': 4410,
                      'reason_name': 'natural decay', 'dry_valid_mask': 15, 'dry_attack_peak': 2457}],
        }
        self.write('snare', self.snare)
        events = [[0.01, 0x90, note, 100] for note in (53, 57, 60, 66)]
        events += [[0.015, status, note, 100] for status, note in ((0x91, 36), (0x92, 60), (0x99, 38))]
        events += [[0.12, 0x80, note, 0] for note in (53, 57, 60, 66)]
        self.measure = {'midi': events, 'before': {'render': {'ms': 50, 'updates': 1}},
                        'after': {'render': {'ms': 200, 'updates': 5}}}
        self.write('measurement', self.measure)
        self.write('passive', {'dry': [10] * 4, 'pitches': [0, 0, 0, 0, 4],
                               'ui_long_frames': 0, 'underruns': 0, 'overruns': 0})
        self.write('audio-format', {'malformed': 0, 'frames': 9600, 'mach_numer': 1, 'mach_denom': 1})
        (self.take / 'audio-callbacks.tsv').write_text('host samples frames\n0 0 4800\n100000000 4800 4800\n')
        self.pcm = np.tile(np.array([110, -110], dtype='<i2'), (9600, 1))
        self.write_wave()

    def write(self, name, obj):
        (self.take / (name + '.json')).write_text(json.dumps(obj))

    def write_wave(self):
        with wave.open(str(self.take / 'capture.wav'), 'wb') as wav:
            wav.setparams((2, 2, 48000, 0, 'NONE', 'not compressed'))
            wav.writeframes(self.pcm.tobytes())

    def assert_defect(self, description):
        result = review(self.take)
        self.assertEqual(result['status'], 'FAIL', result)
        self.assertTrue(any(description in issue for issue in result['defects']), result)

    def test_clean_control(self):
        self.assertEqual(review(self.take)['status'], 'NO_DETECTED_DEFECT')

    def test_each_missing_pitch_while_ensemble_continues(self):
        for i, part in enumerate(('chord', 'bass', 'layer')):
            with self.subTest(part=part):
                rows = [row.copy() for row in self.score]
                rows[i][1] = 1
                self.write('score', rows)
                self.assert_defect(part + ':')

    def test_snare_loses_tail_after_onset(self):
        self.snare['rows'][0].update(reason_name='deadline', end_frame=480)
        self.write('snare', self.snare)
        self.assert_defect('deadline after 10.16 ms')

    def test_frozen_animation_with_no_completed_long_frame(self):
        self.measure['after']['render']['updates'] = 1
        self.write('measurement', self.measure)
        self.assert_defect('no frames')

    def test_usb_gap_while_notes_held(self):
        self.pcm[1000:1048] = 0
        self.write_wave()
        self.assert_defect('48 consecutive silent stereo frames')

    def test_missing_voice_probe_is_inconclusive(self):
        (self.take / 'score.json').unlink()
        self.assertEqual(review(self.take)['status'], 'INCOMPLETE')


if __name__ == '__main__':
    unittest.main()
