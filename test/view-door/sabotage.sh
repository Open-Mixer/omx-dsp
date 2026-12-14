#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# sabotage.sh <dir> <meter_view_door.test> <cflags> <link flags> — the meter view door's test (door-test.sh) is not
# blind. The door is built from a SABOTAGED COPY of its source, its version script or the view header, once per
# sabotage, and door-test.sh must fail on each:
#   per-change  the marker falls only when the live fill changes, not by elapsed time (omx_meter_view.h);
#   clip        the clip word not sticky: it shows this tick's clip only (omx_meter_view.h);
#   args        the fall and the floor swapped at the door (omxdsp_meter_view_door.c);
#   export      a fifth symbol exported (omx-dsp-view.map and the source);
#   soname      the soname's major 1, not 0 (the link flags).
# The tree is never edited; a sed that matches nothing is a failure, not a skip. The real door, built and tested by
# `make view-door-test`, is the control.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PKG="$(cd "$HERE/../.." && pwd)"
OUT="${1:?scratch dir}"
BIN="${2:?the test binary}"
CFLAGS_DOOR="${3:?the door cflags}"
LINK="${4:?the door link flags}"
CC="${CC:-cc}"

one() { # $1 = name, $2 = copy dir, $3 = file under the copy, $4 = sed expression
  sed -i "$4" "$2/$3"
  if cmp -s "$PKG/$3" "$2/$3"; then
    echo "view-door-sabotage: FAIL — the $1 sabotage of $3 matched nothing; the line it targets is gone"
    exit 1
  fi
}

run() { # $1 = name, then pairs of (file under the copy, sed expression); SAB_LINK overrides the link flags
  local name="$1" dir="$OUT/$1${ARM_ID:+.$ARM_ID}"
  shift
  rm -rf "$dir" && mkdir -p "$dir"
  cp -r "$PKG/include" "$PKG/door" "$dir/"
  while [ $# -ge 2 ]; do one "$name" "$dir" "$1" "$2"; shift 2; done
  local link="${SAB_LINK:-$LINK}"
  link="${link//door\/omx-dsp-view.map/$dir/door/omx-dsp-view.map}"
  # the copy's include ahead of the real one, so a header sabotage is the one compiled
  # shellcheck disable=SC2086
  $CC -I"$dir/include" $CFLAGS_DOOR $link -o "$dir/libomx-dsp-view.so.0" "$dir/door/omxdsp_meter_view_door.c" -lm
  if bash "$HERE/door-test.sh" "$dir/libomx-dsp-view.so.0" "$BIN" "$PKG/vectors/meter-view.json" > "$dir/test.log" 2>&1; then
    echo "view-door-sabotage: FAIL — the door's test passed with the $name sabotage"
    exit 1
  fi
  echo "view-door-sabotage: $name — $(grep -c '^FAIL \[view_door\]' "$dir/test.log") door checks fail, as they must"
}

V=include/omx-dsp/mix/meter_view.h
D=door/omxdsp_meter_view_door.c
. "$PKG/tools/arms.sh"
arms_parallel run
run per-change "$V" 's|  v->elapsed_s += dt_s > 0.0 ? dt_s : 0.0;|  v->elapsed_s += (dt_s > 0.0 \&\& f != v->live) ? dt_s : 0.0;|'
run clip "$V" 's|  v->clip = v->clip \|\| clip;|  v->clip = clip;|'
run args "$D" 's|return omx_meter_view_step(v, fill, dt_s, fall_db_per_s, floor_db);|return omx_meter_view_step(v, fill, dt_s, -floor_db, -fall_db_per_s);|'
run export door/omx-dsp-view.map 's|^    omxdsp_meter_view_clip_clear;$|&\n    omxdsp_meter_view_clamp;|' \
  "$D" 's|^OMXDSP_VIEW_API void omxdsp_meter_view_clip_clear(struct omx_meter_view \*v) {$|OMXDSP_VIEW_API double omxdsp_meter_view_clamp(double x);\nOMXDSP_VIEW_API double omxdsp_meter_view_clamp(double x) { return omx_meter_view_clamp(x); }\n&|'
SAB_LINK="${LINK//libomx-dsp-view.so.0/libomx-dsp-view.so.1}" run soname
arms_wait
# the export arm's log is its own, named with its arm number
grep -q '^FAIL \[view_door\] the door exports' "$OUT"/export.*/test.log || { echo "view-door-sabotage: FAIL — the fifth symbol was not named"; exit 1; }
echo "view-door-sabotage: all five sabotages are caught"
