# SPDX-License-Identifier: GPL-3.0-only
"""Decode the reply produced by cf_reset_report_test.c and check rejected replies."""
from pathlib import Path
import sys
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from cf_reset_report import BackupError, decode, read
from fm1_install import bk_u32

frame = Path(sys.argv[1]).read_bytes()
assert frame[:5] == bytes([0xf0, 0x7d, 0x46, 0x4c, 86]) and frame[-1] == 0xf7
payload = frame[5:-1]
link = Mock()
link.request.return_value = payload
report = read(link, ("CoralFlower model", "coralflower"))
link.request.assert_called_once_with(86, [])
assert report["source"] == "simulation" and report["reset_signals"] == ["P33 software reset"]
assert report["previous_app_path"] == "fatal exception handler" and report["previous_stage"] == "loop draw"
assert report["fault_pc"] is None and report["guard_class_at_boot"] == "software"
assert report["uptime_ms_at_read"] > 30000
for data in (bytes([2]) + payload[1:], payload[:-1], payload + b'\0', b'', bytes([1, 11]) + payload[2:],
             payload[:6] + b'\x7f' + payload[7:]):
    try:
        decode(data)
    except BackupError:
        pass
    else:
        raise AssertionError("invalid report accepted")
link.request.side_effect = BackupError("no answer to backup command 86")
try:
    read(link, ("CoralFlower 0.7.2-rc17", "coralflower"))
except BackupError as error:
    assert "rc17 did not return a reset report" in str(error)
else:
    raise AssertionError("invented reset report for old firmware")

def words(values):
    return bytes([1, len(values)] + [b for value in values for b in bk_u32(value)])

mixed = decode(words([1, 0x47, 0x80000020, 1, 0, 9, 0, 0, 0, 0, 0, 0, 2, 64074]))
assert mixed["reset_signals"] == ["power-on", "VDDIO low", "watchdog", "P33 software reset", "core software reset"]
assert mixed["previous_stage"] is None
assert decode(words([1, 4, 0x20, 0, 0, 9, 0, 0, 0, 0, 0, 0, 2, 64074]))["reset_signals"] == ["core software reset"]
print("PASS host decodes real reply, mixed flags, P33 timeout, older firmware, malformed/unknown schema")
