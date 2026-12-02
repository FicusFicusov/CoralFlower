#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Read the current boot's reset report once over USB MIDI and print JSON."""
import argparse
import json
import sys

from fm1_install import BackupError, InstallError, MidiBackend, Updater, bk_r32, open_backup

COMMAND = 86
FIELDS = (
    "hardware", "p3_rst_src_raw", "rst_src_raw", "p3_read_ok", "previous_path",
    "previous_stage_raw", "previous_stage_valid", "boot_mode", "counted_as_failed_boot",
    "fault_record_valid", "fault_vector", "fault_pc", "guard_class_at_boot", "uptime_ms_at_read",
)
P3_BITS = (
    "power-on", "VDDIO low", "watchdog", "VCM", "long press", "1.2 V low",
    "P33 software reset", "unclassified P33 bit 7",
)
PATHS = ("unavailable", "running", "intentional reset requested", "fatal exception handler")
MODES = ("normal", "safe", "uboot")
CLASSES = ("other", "power-on", "watchdog", "software")
STAGES = {
    1: "loop input", 2: "loop draw", 9: "loop idle", 10: "boot guard", 11: "flash probe",
    12: "user sounds", 13: "FM6 bank", 14: "VA store", 15: "FM6 store", 16: "settings",
    17: "update cleanup", 18: "LCD", 19: "splash", 20: "input", 21: "sounds",
    22: "audio", 23: "USB", 24: "UART", 25: "IRQs", 26: "calibration", 27: "UI init",
    28: "UI settings", 29: "loops", 30: "core 1",
}


def decode(data):
    if (len(data) != 2 + 5 * len(FIELDS) or tuple(data[:2]) != (1, len(FIELDS))
            or any(b > 127 for b in data)):
        raise BackupError("unsupported or incomplete CoralFlower reset report schema")
    r = {k: bk_r32(data, 2 + 5*i) for i, k in enumerate(FIELDS)}
    if (r["p3_rst_src_raw"] > 255 or r["previous_path"] >= len(PATHS) or r["boot_mode"] >= len(MODES)
            or r["guard_class_at_boot"] >= len(CLASSES)
            or any(r[k] > 1 for k in ("hardware", "p3_read_ok", "previous_stage_valid",
                                       "counted_as_failed_boot", "fault_record_valid"))):
        raise BackupError("invalid fields in CoralFlower reset report")
    signals = [name for bit, name in enumerate(P3_BITS) if r["p3_read_ok"] and r["p3_rst_src_raw"] & (1 << bit)]
    if r["rst_src_raw"] & 0x20:
        signals.append("core software reset")
    r["reset_signals"] = signals
    r["source"] = "hardware" if r.pop("hardware") else "simulation"
    r["previous_app_path"] = PATHS[r.pop("previous_path")]
    r["boot_mode"] = MODES[r["boot_mode"]]
    r["guard_class_at_boot"] = CLASSES[r["guard_class_at_boot"]]
    r["previous_stage"] = STAGES.get(r["previous_stage_raw"], "unknown stage") if r["previous_stage_valid"] else None
    if not r["fault_record_valid"]:
        r["fault_vector"] = r["fault_pc"] = None
    return r


def read(link, info):
    if info[1] != "coralflower":
        raise BackupError("reset report requires CoralFlower")
    try:
        data = link.request(COMMAND, [])
    except BackupError as error:
        raise BackupError(f"{info[0]} did not return a reset report (command 86): {error}") from error
    return {"firmware": info[0], **decode(data)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="MIDI port name filter")
    args = parser.parse_args()
    link = None
    try:
        link, info = open_backup(Updater(MidiBackend(), args.port))
        print(json.dumps(read(link, info), indent=2))
        return 0
    except (InstallError, TimeoutError, OSError) as error:
        print(str(error), file=sys.stderr)
        return 1
    finally:
        if link:
            link.link.close()


if __name__ == "__main__":
    sys.exit(main())
