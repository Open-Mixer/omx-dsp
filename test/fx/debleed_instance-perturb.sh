#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# debleed_instance-perturb.sh — test/fx/debleed_instance.test.c sees each defect of the bleed suppressor. Each
# sabotage is applied to a COPY of the include directory placed ahead of the real one, and the oracle built against it
# must go red in the named arm:
#   window — a Hann, not a sqrt-Hann, on each side: the overlap-add is no longer unity: arm B;
#   silence — no predicted bleed no longer means unity: an onset after digital silence is cut: arm B;
#   floor — the cut runs past depthDb: arm D;
#   detector — the model learns while the own source plays: arm D;
#   mix — mixPct is ignored: arm D;
#   hold — hold is ignored: arm E;
#   reset — the reset edge is ignored: arm E;
#   resetting — reset held on still learns: arm E;
#   cancel — the canceller never runs: arm F;
#   block — the block choice is ignored: arm A;
#   bypass — a steady bypass hands out the processed output: arm A;
#   crossfade — a bypass edge switches hard, no crossfade: arm A;
# The tree is never edited; a sed that matches nothing is a failure, not a skip.
# Usage: CC=… CFLAGS=… debleed_instance-perturb.sh <scratch-dir>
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
    echo "debleed_instance-perturb: FAIL — sabotage '$name' matched nothing in $hdr"; exit 1
  fi
  # shellcheck disable=SC2086 # CFLAGS is a flag list
  $CC -I"$d" -I"$PKG/include" -isystem "$CONTRACT_INC" -I"$PKG/test/fx" $CFLAGS -DOMX_CONTRACTS -pthread \
    -o "$d/oracle" "$PKG/test/fx/debleed_instance.test.c" "$PKG"/src/*.c -lm \
    -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free
  if "$d/oracle" >"$d/oracle.log" 2>&1; then echo "debleed_instance-perturb: FAIL — sabotage '$name' left the oracle green"; exit 1; fi
  local arm n
  for arm in "$@"; do
    n=$(grep -c "^FAIL \[$arm @" "$d/oracle.log" || true)
    [ "$n" -gt 0 ] || { echo "debleed_instance-perturb: FAIL — sabotage '$name' did not turn arm $arm red"; head -5 "$d/oracle.log"; exit 1; }
    echo "debleed_instance-perturb: sabotage '$name' turned arm $arm red ($n checks)"
  done
}

sabotage window fx/debleed_instance.h 's|(float)sqrt(0.5 - 0.5 \* cos(2.0 \* M_PI|(float)(0.5 - 0.5 * cos(2.0 * M_PI|' B &
pids+=($!)
sabotage silence fx/debleed_instance.h 's|    if (s->pb\[b\] > 1e-30) {|    if (1) {|' B &
pids+=($!)
sabotage floor fx/debleed_instance.h 's|    double g = pow(s->floor, x);|    double g = pow(0.5 * s->floor, x);|' D &
pids+=($!)
sabotage detector fx/debleed_instance.h 's|    s->gate\[b\] = (uint8_t)(act \&\& rs < s->erl\[b\] \* s->freeze);|    s->gate[b] = (uint8_t)(act);|' D &
pids+=($!)
sabotage mix fx/debleed_instance.h 's|  s->depth = (double)mx \* 0.01;|  s->depth = 1.0 + 0.0 * mx;|' D &
pids+=($!)
sabotage hold fx/debleed_instance.h 's|  s->mu = s->hold ? 0.0 : (double)lsp;|  s->mu = (double)lsp;|' E &
pids+=($!)
sabotage reset fx/debleed_instance.h 's|s->reset_was != (int)OMX_DEBLEED_RESETS_ON) omx_debleed_instance_forget(s);|s->reset_was != (int)OMX_DEBLEED_RESETS_ON) (void)0;|' E &
pids+=($!)
sabotage cancel fx/debleed_instance.h 's|  s->cancel = cn == (int)OMX_DEBLEED_CANCELS_ON;|  s->cancel = 0 * cn;|' F &
pids+=($!)
sabotage block fx/debleed_instance.h 's|  if ((uint32_t)bk != s->block_id) omx_debleed_instance_arm(s, (uint32_t)bk);|  (void)bk;|' A &
pids+=($!)
sabotage bypass fx/debleed_instance.h 's|        out\[o + i\] = s->enabled ? wet : raw;|        out[o + i] = wet;|' A &
pids+=($!)
sabotage crossfade fx/debleed_instance.h 's|  if ((!bypass) != s->enabled) s->fade = s->block;|  if ((!bypass) != s->enabled) s->fade = 0u;|' A &
pids+=($!)
sabotage resetting fx/debleed_instance.h 's|  if (learning \&\& s->mu > 0.0 \&\& !s->resetting) {|  if (learning \&\& s->mu > 0.0) {|' E &
pids+=($!)
failed=0
for p in "${pids[@]}"; do wait "$p" || failed=1; done
[ "$failed" = 0 ] || exit 1
echo "debleed_instance-perturb: the oracle sees all 12 sabotages"
