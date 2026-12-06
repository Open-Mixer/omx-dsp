#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# ovs-latency-declared-check.sh [--self-test] — the contract's DETECTOR_OVERSAMPLE_LATENCY_SAMPLES (data/kernels/comp.json,
# rendered into include/omxdsp/omxdsp_definitions.h) is the number the oversampler's half-band stages cost,
# OMX_OVS_LATENCY_4X, which include/omxdsp/omx_oversampler.h derives from the stages. The C never reads the declared
# number (a moved declaration cannot change what the filters cost); this check holds the published number honest on
# the committed render. --self-test plants a declared number one sample off in a scratch copy of the render and
# wants the check red. Needs CC and CONTRACT_INC (make exports it).
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
CC="${CC:-cc}"
: "${CONTRACT_INC:=$(sh "$HERE/tools/contract-include.sh")}"
probe() { # <include dir searched first, or ''>: compile the assertion
  local first=${1:-} t; t=$(mktemp -d); trap 'rm -rf "$t"' RETURN
  printf '#include <omxdsp/omx_oversampler.h>\nOMXDSP_STATIC_ASSERT(OMX_DETECTOR_OVERSAMPLE_LATENCY_SAMPLES == OMX_OVS_LATENCY_4X,\n  "DETECTOR_OVERSAMPLE_LATENCY_SAMPLES is not what the half-band stages cost (OMX_OVS_LATENCY_4X)");\n' > "$t/p.c"
  "$CC" -std=c11 -fsyntax-only ${first:+-I"$first"} -I"$HERE/include" -isystem "$CONTRACT_INC" "$t/p.c"
}
if [ "${1:-}" = --self-test ]; then
  t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
  mkdir -p "$t/omxdsp"
  sed -E 's/^(#define OMX_DETECTOR_OVERSAMPLE_LATENCY_SAMPLES )([0-9]+)/echo "\1$((\2 - 1))"/e' \
    "$HERE/include/omxdsp/omxdsp_definitions.h" > "$t/omxdsp/omxdsp_definitions.h"
  cmp -s "$HERE/include/omxdsp/omxdsp_definitions.h" "$t/omxdsp/omxdsp_definitions.h" \
    && { echo "ovs-latency-declared-check: FAIL the self-test planted nothing (no OMX_DETECTOR_OVERSAMPLE_LATENCY_SAMPLES define)" >&2; exit 1; }
  if probe "$t" 2>/dev/null; then echo "ovs-latency-declared-check: FAIL a declared latency one sample off passed" >&2; exit 1; fi
  echo "ovs-latency-declared-check: self-test ok, a declared latency one sample off is refused"; exit 0
fi
probe "" || { echo "ovs-latency-declared-check: FAIL the declared DETECTOR_OVERSAMPLE_LATENCY_SAMPLES is not OMX_OVS_LATENCY_4X" >&2; exit 1; }
echo "ovs-latency-declared-check: the declared 4x latency is the one the half-band stages cost"
