#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# automix-sabotage.sh <dir> — the automix and loudness-rider arms (test/kernels/mix_automix.c,
# test/kernels/mix_loudness_rider.c), proven able to SEE their own defects. Each sabotage is applied to a
# COPY of the include tree placed ahead of the real one, the suite is built against it with only those two
# arms, and must go red on the arm named:
#   unity     — every auto member at 1 (the stub the arm was first run red against): mix_automix;
#   amplitude — the share without its square root, g = w p / sum (two equal talkers at -6 dB): mix_automix;
#   release   — the detector releases on the attack pole (one time constant): mix_automix;
#   floor     — the sum counts a member's bare power, not max(p, floor): mix_automix;
#   hold      — idle hold spreads 1/sqrt(N) instead of keeping the last gains: mix_automix;
#   gate-shared — a gate group's playing member takes its share of the group (g = 1/sqrt(live)): mix_automix;
#   gate-fall — a resting member falls on the attack's glide, not the release's: mix_automix;
#   gate-hold — a gate group's idle hold dropped, so a stopped section falls: mix_automix;
#   gate      — the rider's gate dropped, so a pause rides the gain: mix_loudness_rider;
#   span      — the window counts blocks straddling the pause again: mix_loudness_rider;
#   deadband  — the walk ignores the deadband (a slew to every want): mix_loudness_rider;
#   range     — the boost unclamped: mix_loudness_rider.
# The tree is never edited. A sed that matches nothing is a failure, not a skip, and a red that printed no
# FAIL line of the arm named (a compile error, a crash) is not a red arm.
# Usage: CC=… CFLAGS=… automix-sabotage.sh <scratch-dir>
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PKG="$(cd "$HERE/.." && pwd)"
OUT="${1:?scratch dir}"
CC="${CC:-cc}"
CFLAGS="${CFLAGS:--Wall -Wextra -Werror -O2}"
: "${CONTRACT_INC:=$(sh "$PKG/tools/contract-include.sh")}"   # make exports it
rm -rf "$OUT" && mkdir -p "$OUT"
# the two arms alone, in the generator's format, into the scratch dir (never build/)
{
  echo "/* automix-sabotage.sh: the automix and loudness-rider arms alone */"
  echo "#include \"$PKG/test/kernels/mix_automix.c\""
  echo "#include \"$PKG/test/kernels/mix_loudness_rider.c\""
  echo "static void (*const OMXDSP_ARMS[])(void) = {arm_mix_automix, arm_mix_loudness_rider};"
  echo "#define OMXDSP_ARM_COUNT ((int)(sizeof(OMXDSP_ARMS) / sizeof(OMXDSP_ARMS[0])))"
} > "$OUT/kernels-suite.inc.c"

build_run() { # dir: the suite against <dir>'s include tree; its output in <dir>/out, its exit status echoed
  # (only two arms: the harness helpers the others use are unused here)
  local d=$1 rc=0
  # shellcheck disable=SC2086 # CFLAGS is a word list
  $CC $CFLAGS -Wno-unused-function -ffp-contract=off -I"$d" -I"$PKG/include" -isystem "$CONTRACT_INC" -DOMX_CONTRACTS \
    -I"$OUT" -o "$d/suite" "$PKG/test/omxdsp_suite.c" "$PKG"/src/*.c -lm
  "$d/suite" > "$d/out" 2>&1 || rc=$?
  echo "$rc"
}

# the arms are green on the tree as it is: a sabotage is only red against a green control
mkdir -p "$OUT/control"
cp -r "$PKG/include/omx-dsp" "$OUT/control/"
rc=$(build_run "$OUT/control")
if [ "$rc" -ne 0 ]; then
  echo "automix-sabotage.sh: FAIL — the two arms are red on the unsabotaged tree"
  grep '^FAIL' "$OUT/control/out" | head -5
  exit 1
fi

sabotage() { # name header (relative to include/omx-dsp) arm sed-expression
  local name=$1 hdr=$2 arm=$3 expr=$4 d="$OUT/$1${ARM_ID:+.$ARM_ID}" rc n
  mkdir -p "$d"
  cp -r "$PKG/include/omx-dsp" "$d/"
  sed -i "$expr" "$d/omx-dsp/$hdr"
  if cmp -s "$PKG/include/omx-dsp/$hdr" "$d/omx-dsp/$hdr"; then
    echo "automix-sabotage.sh: FAIL — sabotage '$name' changed nothing; the line it targets is gone"
    return 1
  fi
  rc=$(build_run "$d")
  if [ "$rc" -eq 0 ]; then
    echo "automix-sabotage.sh: FAIL — sabotage '$name' left the arms GREEN; $arm cannot see the defect"
    return 1
  fi
  n=$(grep -c "^FAIL \[$arm\]" "$d/out" || true)
  if [ "$n" -eq 0 ]; then
    echo "automix-sabotage.sh: FAIL — sabotage '$name' went red (rc=$rc) with no FAIL line of $arm"
    tail -5 "$d/out"
    return 1
  fi
  echo "automix-sabotage.sh: sabotage '$name': $arm went red on $n checks"
}

. "$PKG/tools/arms.sh"
arms_parallel sabotage
sabotage unity mix/automix.h mix_automix 's|    g = sqrtf(q < 1.0f ? q : 1.0f);|    g = 1.0f + 0.0f * q;|'
sabotage amplitude mix/automix.h mix_automix 's|    g = sqrtf(q < 1.0f ? q : 1.0f);|    g = q < 1.0f ? q : 1.0f;|'
sabotage release mix/automix.h mix_automix 's|kr = 1.0f - k->release;|kr = 1.0f - k->attack;|'
sabotage floor mix/automix.h mix_automix 's|  s->wp += w \* (p > floor_p ? p : floor_p);|  s->wp += w * (p > 0.0f ? p : 1e-30f);|'
sabotage hold mix/automix.h mix_automix 's|(last >= 0.0f \&\& last <= 1.0f ? last : 1.0f)|(0.0f * last + 1.0f / sqrtf((float)s->members))|'
sabotage gate-shared mix/automix.h mix_automix 's|    g = db >= 0.0f ? 1.0f : powf(|    g = db >= 0.0f ? 1.0f / sqrtf((float)(s->live ? s->live : 1u)) : powf(|'
sabotage gate-fall mix/automix.h mix_automix 's|: db - gl->fall_db \* (float)n;|: db - gl->rise_db * (float)n;|'
sabotage gate-hold mix/automix.h mix_automix 's|  if (s->live == 0u \&\& idle == OMX_AUTOMIX_IDLE_HOLD) g = l;|  if (s->live == 0u \&\& idle == -1) g = l;|'
sabotage gate mix/loudness_rider.h mix_loudness_rider 's|  const int open = omx_loudness_momentary_ms(&r->meter) > gate;|  const int open = omx_loudness_momentary_ms(\&r->meter) > 0.0 * gate;|'
sabotage span mix/loudness_rider.h mix_loudness_rider 's|r->meter.subs - r->open_since, NULL)|OMX_LOUDNESS_SHORT_TERM, NULL)|'
sabotage deadband mix/loudness_rider.h mix_loudness_rider 's|r->boost, r->hold, r->step_db)|r->boost, 0.0f, r->step_db)|'
sabotage range mix/loudness_rider.h mix_loudness_rider 's|r->cut, r->boost, r->hold|r->cut, 24.0f, r->hold|'
arms_wait
echo "automix-sabotage.sh: the automix and rider arms see all twelve sabotages"
