#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# door-test.sh <libomx-dsp-view.so.0> <meter_view_door.test> <meter-view.json> — the meter view door
# (docs/meter-view-door.md) is what it says: its soname is libomx-dsp-view.so.0, it exports the four symbols of the
# OMXDSP_VIEW_0 node and nothing else, and the law through it is the file's (meter_view_door.test). Exit 0 green.
set -euo pipefail
LIB="${1:?the door}"
BIN="${2:?the test binary}"
VEC="${3:?the vectors}"
NM="${NM:-nm}"
READELF="${READELF:-readelf}"
fail=0
[ -f "$LIB" ] || { echo "FAIL [view_door] the door $LIB was not built"; exit 1; }
soname="$("$READELF" -d "$LIB" | sed -n 's/.*(SONAME).*\[\(.*\)\]/\1/p')"
if [ "$soname" = libomx-dsp-view.so.0 ]; then echo "ok   [view_door] the soname is libomx-dsp-view.so.0"
else echo "FAIL [view_door] the soname is '$soname', not libomx-dsp-view.so.0"; fail=1; fi
want="omxdsp_meter_view_clip omxdsp_meter_view_clip_clear omxdsp_meter_view_size omxdsp_meter_view_step"
got="$("$NM" -D --defined-only "$LIB" | awk '$2 ~ /^[TDBRW]$/ {print $3}' | sed 's/@.*//' | LC_ALL=C sort | paste -sd' ')"
if [ "$got" = "$want" ]; then echo "ok   [view_door] the door exports the four symbols and nothing else"
else echo "FAIL [view_door] the door exports '$got', not '$want'"; fail=1; fi
nodes="$("$NM" -D --defined-only --with-symbol-versions "$LIB" 2>/dev/null | awk '$2 ~ /^[TDBRW]$/ {print $3}' | sed -n 's/^[^@]*@@*//p' | LC_ALL=C sort -u | paste -sd' ')"
if [ "$nodes" = OMXDSP_VIEW_0 ]; then echo "ok   [view_door] every export is in the version node OMXDSP_VIEW_0"
else echo "FAIL [view_door] the exports' version nodes are '$nodes', not OMXDSP_VIEW_0"; fail=1; fi
"$BIN" "$LIB" "$VEC" || fail=1
if [ "$fail" != 0 ]; then echo "view-door-test: FAIL"; exit 1; fi
echo "view-door-test: green"
