#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# CoralFlower: build and run the headless native emulator (tools/emu/cf_headless.c) on a script.
#   sh tools/emu/cf_headless.sh SCRIPT [OUTDIR]     (shots: OUTDIR/*.ppm and *.png)
# CF_BLE_UI_HEADLESS=1 enables the test radio fixture and script command ble mac|long|unknown.
set -e
case "${CF_EVENT_DIAG:-0}" in 0|1) ;; *) echo 'CF_EVENT_DIAG must be 0 or 1'; exit 1;; esac
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
OUT=${2:-build/cf-run}
mkdir -p build/host "$OUT"
set -- "$1" "$OUT"
case "${CF_BLE_UI_HEADLESS:-0}" in
    0) ;;
    1) set -- "$@" -DCF_BLE_UI_HEADLESS=1 '-DCF_BLE_UI_FIXTURE="../../tests/cf_ble_ui_fixture.h"' ;;
    *) echo 'CF_BLE_UI_HEADLESS must be 0 or 1'; exit 1 ;;
esac
SCRIPT=$1
OUT=$2
shift 2
cc "$@" -O2 -g -w -std=gnu11 -Itools/emu/web/compat -Ibuild/gen -Ifirmware/src -DEMU_WEB \
   "-DCF_EVENT_DIAG=${CF_EVENT_DIAG:-0}" \
   '-DFELUCCA_VERSION="CoralFlower dev"' -o build/host/cf_headless tools/emu/web/emu_web.c tools/emu/cf_headless.c
build/host/cf_headless "$SCRIPT" "$OUT"
python3 - "$OUT" <<'PY' 2>/dev/null || true
import sys, glob
from PIL import Image
for f in glob.glob(sys.argv[1] + "/*.ppm"):
    Image.open(f).resize((480, 480), Image.NEAREST).save(f[:-4] + ".png")
PY
