#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# bad_sample-perturb.sh: test/fx/bad_sample.test.c sees each way a bad word gets past the faces. Each sabotage is
# applied to a COPY of the include directory placed ahead of the real one, and the oracle built against it must go
# red in the named arm:
#   word       omx_sample_clean gives back whatever it takes: arm S;
#   bound      a word counts as sound up to 3e38: arms S and L;
#   door       the in-place faces run their kernel on the block as it came: arm S;
#   engaged    so do the faces that ask omx_instance_through_engaged: arm S;
#   key        the gate's key reaches its filter and detector as it came: arm S;
#   reference  so does the bleed suppressor's reference: arm S;
#   bypass     a bypassed face cleans the block it should hand on: arm B;
#   idle       the in-place faces never run their kernel: arm C.
# The tree is never edited; a sed that matches nothing is a failure, not a skip.
# Usage: CC=... CFLAGS=... bad_sample-perturb.sh <scratch-dir>
set -euo pipefail
PKG="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:?scratch dir}"
CC="${CC:-cc}"
CFLAGS="${CFLAGS:--Wall -Wextra -Werror -O2 -ffp-contract=off}"
: "${CONTRACT_INC:=$(sh "$PKG/tools/contract-include.sh")}"   # make exports it
rm -rf "$OUT" && mkdir -p "$OUT"
pids=()

sabotage() { # <name> <header under include/omx-dsp> <sed expression> <arm>...
  local name="$1" hdr="$2" expr="$3" d="$OUT/$1"
  shift 3
  mkdir -p "$d"
  cp -r "$PKG/include/omx-dsp" "$d/"
  sed -i "$expr" "$d/omx-dsp/$hdr"
  if cmp -s "$PKG/include/omx-dsp/$hdr" "$d/omx-dsp/$hdr"; then
    echo "bad_sample-perturb: FAIL: sabotage '$name' matched nothing in $hdr"; exit 1
  fi
  # shellcheck disable=SC2086 # CFLAGS is a flag list
  $CC -I"$d" -I"$PKG/include" -isystem "$CONTRACT_INC" -I"$PKG/test/fx" $CFLAGS -DOMX_CONTRACTS -pthread \
    -o "$d/oracle" "$PKG/test/fx/bad_sample.test.c" "$PKG"/src/*.c -lm
  if "$d/oracle" >"$d/oracle.log" 2>&1; then echo "bad_sample-perturb: FAIL: sabotage '$name' left the oracle green"; exit 1; fi
  local arm n
  for arm in "$@"; do
    n=$(grep -c "^FAIL \[$arm @" "$d/oracle.log" || true)
    [ "$n" -gt 0 ] || { echo "bad_sample-perturb: FAIL: sabotage '$name' did not turn arm $arm red"; head -5 "$d/oracle.log"; exit 1; }
    echo "bad_sample-perturb: sabotage '$name' turned arm $arm red ($n checks)"
  done
}
run() { sabotage "$@" & pids+=($!); }

run word sample.h 's/fabsf(x) <= OMX_SAMPLE_MAX ? x : 0.0f;/x;/' S
run bound sample.h 's|^#define OMX_SAMPLE_MAX .*$|#define OMX_SAMPLE_MAX 3.0e38f|' S L
run door fx/instance_io.h 's|^    omx_instance_clean((out_l), (out_r), (n)); |    |' S
run engaged fx/instance_io.h 's|^  omx_instance_clean(out_l, out_r, n);$||' S
run key gate.h 's|^        omx_sample_clean_block(g->sk, m);$||' S
run reference fx/debleed_instance.h 's|^        omx_sample_clean_block(s->fref\[r\] + s->pos, m);$||' S
run bypass fx/instance_io.h 's/^  if (!omx_instance_copy_through(in_l, in_r, out_l, out_r, n) || !engaged) return 0;$/  if (!omx_instance_copy_through(in_l, in_r, out_l, out_r, n)) return 0;\n  if (!engaged) { omx_instance_clean(out_l, out_r, n); return 0; }/' B
run idle fx/instance_io.h 's|^    if (!(s)->atom.enabled) { |    if (n) { |' C
failed=0
for p in "${pids[@]}"; do wait "$p" || failed=1; done
[ "$failed" = 0 ] || { echo "bad_sample-perturb: FAIL: a sabotage was not seen"; exit 1; }
echo "bad_sample-perturb: the bad-sample oracle sees all ${#pids[@]} sabotages"
