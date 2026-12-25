#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# amp_instance-perturb.sh — test/fx/amp_instance.test.c sees each moved declaration of the amp and each defect of its
# word, one or more per control. Each sabotage is applied to a COPY of the include directory placed ahead of the real
# one, and the oracle built against it must go red in the named arm:
#   gain — gainDb reaches the stages at 0.9 of itself: arm F;
#   bass — the bass and mid knobs reach each other's pot: arm D;
#   treble — the treble knob turns its pot to 0.9 of its place: arm D;
#   network — AMP_TONESTACK_C's bass capacitor moved from 20 to 22 nF: arm C;
#   presence — AMP_PRESENCE_HZ moved from 3500 to 3000: arm E;
#   presence-step — AMP_PRESENCE_DB_PER_STEP moved from 1.2 to 1.0: arm E;
#   sag — sagPct never reaches the power stage: arm I;
#   release — AMP_SAG_RELEASE_MS moved from 120 to 200: arm I;
#   master — masterDb reaches the power stage at half itself: arm F;
#   cabinet — a cabinet id plays the next cabinet's response: arm J;
#   cab-model — the 2x12's low-pass moved from 5000 to 5500 Hz: arm J;
#   mic — AMP_MIC_TILT_DB_PER_OCT moved from 3 to 2: arm K;
#   output — outputDb half a dB high: arm B (a ratio of two levels cancels it, the reference does not);
#   oversample — the preamp and power stage at 1x: arm H;
#   bias — AMP_STAGE_BIAS moved from 0.4 to 0: arm G;
#   unity — the tone stack's noon loss left in: arm B;
#   bypass — a bypass still runs the amp: arm A;
#   clear — the engage edge clears nothing: arm L.
# The tree is never edited; a sed that matches nothing is a failure, not a skip.
# Usage: CC=… CFLAGS=… amp_instance-perturb.sh <scratch-dir>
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
    echo "amp_instance-perturb: FAIL — sabotage '$name' matched nothing in $hdr"; exit 1
  fi
  # shellcheck disable=SC2086 # CFLAGS is a flag list
  $CC -I"$d" -I"$PKG/include" -isystem "$CONTRACT_INC" -I"$PKG/test/fx" $CFLAGS -DOMX_CONTRACTS -pthread \
    -o "$d/oracle" "$PKG/test/fx/amp_instance.test.c" "$PKG"/src/*.c -lm \
    -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free
  if "$d/oracle" >"$d/oracle.log" 2>&1; then echo "amp_instance-perturb: FAIL — sabotage '$name' left the oracle green"; exit 1; fi
  local arm n
  for arm in "$@"; do
    n=$(grep -c "^FAIL \[$arm @" "$d/oracle.log" || true)
    [ "$n" -gt 0 ] || { echo "amp_instance-perturb: FAIL — sabotage '$name' did not turn arm $arm red"; head -5 "$d/oracle.log"; exit 1; }
    echo "amp_instance-perturb: sabotage '$name' turned arm $arm red ($n checks)"
  done
}

H=fx/amp_instance.h
D=definitions.h
sabotage gain $H 's|omx_db_to_lin(gd / (float)OMX_AMP_PREAMP_STAGES)|omx_db_to_lin(0.9f * gd / (float)OMX_AMP_PREAMP_STAGES)|' F &
pids+=($!)
sabotage bass $H 's|(double)md \* 0.1, (double)bs \* 0.1, fo|(double)bs * 0.1, (double)md * 0.1, fo|' D &
pids+=($!)
sabotage treble $H 's|omx_amp_tonestack_design((double)tb \* 0.1,|omx_amp_tonestack_design((double)tb * 0.09,|' D &
pids+=($!)
sabotage network $D 's|^#define OMX_AMP_TONESTACK_C_INIT { 0.25f, 20, 20 }$|#define OMX_AMP_TONESTACK_C_INIT { 0.25f, 22, 20 }|' C &
pids+=($!)
sabotage presence $D 's|^#define OMX_AMP_PRESENCE_HZ 3500$|#define OMX_AMP_PRESENCE_HZ 3000|' E &
pids+=($!)
sabotage presence-step $D 's|^#define OMX_AMP_PRESENCE_DB_PER_STEP_DOUBLE 1.2$|#define OMX_AMP_PRESENCE_DB_PER_STEP_DOUBLE 1.0|' E &
pids+=($!)
sabotage sag $H 's|s->sag_k = (float)OMX_AMP_SAG_DEPTH \* sg \* 0.01f;|s->sag_k = 0.0f * sg;|' I &
pids+=($!)
sabotage release $D 's|^#define OMX_AMP_SAG_RELEASE_MS 120$|#define OMX_AMP_SAG_RELEASE_MS 200|' I &
pids+=($!)
sabotage master $H 's|s->master = omx_db_to_lin(ms);|s->master = omx_db_to_lin(0.5f * ms);|' F &
pids+=($!)
sabotage cabinet $H 's|const float \*win = g->ring + g->w + 1u, \*h = s->ir\[s->cab - 1\];|const float *win = g->ring + g->w + 1u, *h = s->ir[s->cab % 4];|' J &
pids+=($!)
sabotage cab-model $D 's|^#define OMX_AMP_CABINET_MODELS_CLOSED2X12_LP_HZ 5000$|#define OMX_AMP_CABINET_MODELS_CLOSED2X12_LP_HZ 5500|' J &
pids+=($!)
sabotage mic $D 's|^#define OMX_AMP_MIC_TILT_DB_PER_OCT 3$|#define OMX_AMP_MIC_TILT_DB_PER_OCT 2|' K &
pids+=($!)
sabotage output $H 's|s->out = omx_db_to_lin(ot);|s->out = omx_db_to_lin(ot + 0.5f);|' B &
pids+=($!)
sabotage oversample $H 's|^#define OMX_AMP_INSTANCE_FACTOR OMX_OVS_MAX_FACTOR$|#define OMX_AMP_INSTANCE_FACTOR 1u|' H &
pids+=($!)
sabotage bias $D 's|^#define OMX_AMP_STAGE_BIAS 0.4f$|#define OMX_AMP_STAGE_BIAS 0.0f|' G &
pids+=($!)
sabotage unity $H 's|pow(slope, (double)OMX_AMP_PREAMP_STAGES) \* noon)|pow(slope, (double)OMX_AMP_PREAMP_STAGES) * (1.0 + 0.0 * noon))|' B &
pids+=($!)
sabotage bypass $H 's|  s->enabled = !bypass;|  s->enabled = !bypass \|\| 1;|' A &
pids+=($!)
sabotage clear $H 's|  if (s->enabled \&\& !was) omx_amp_instance_clear(s);|  (void)was;|' L &
pids+=($!)
failed=0
for p in "${pids[@]}"; do wait "$p" || failed=1; done
[ "$failed" = 0 ] || exit 1
echo "amp_instance-perturb: the oracle sees all 18 sabotages"
