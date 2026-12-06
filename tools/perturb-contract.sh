#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# perturb-contract.sh — `make perturb-contract OMX_CONTRACT_INC=<dir>`: build and test omx-dsp against a contract
# whose declared values were MOVED somewhere else, and go red where the code restates one (R-094; owner 2026-12-06:
# every default is a declaration in our contracts, never a literal).
#
# <dir> is one include directory: <dir>/omxcontract/ (omx-contract's headers, omx_contract_limits.h moved) and
# <dir>/omxdsp/omxdsp_definitions.h (omx-dsp's own definitions, moved). Nothing here moves a value: the move is made
# once, by openmixer's rule table (harness/declaration-perturbation-native.sh --render-out <dir>), and its nightly
# (harness/declaration-perturbation-nightly.sh) runs this target twice, on an unmoved directory (the control) and on
# the moved one. A red on the moved directory alone names a copy here.
#
# The tree is never edited: it is copied (without build/ and .git) into <BUILD>/perturb-contract/tree, the moved
# omxdsp_definitions.h replaces the copy's include/omxdsp/omxdsp_definitions.h (the committed render the C reads
# first, through -Iinclude), and the copy's make runs PERTURB_CONTRACT_TESTS with OMX_CONTRACT_INC=<dir> (so
# tools/contract-include.sh hands <dir> to every compile). The tests are the C that reads declared values: the suite
# (every primitive's arm at every declared rate), the negative and consumer arms, the kernels' oracles and the
# analysis oracles. Not the golden digests (a moved default renders other bytes, which is not a copy), not `checks`
# (the committed render against data/ is the tree's own consistency, which a moved header breaks by design).
#
# Usage: OMX_CONTRACT_INC=<dir> BUILD=<build> PERTURB_CONTRACT_TESTS="<targets>" OMX_JOBS=<n> tools/perturb-contract.sh
# Exit: 0 the code follows the moved declaration, 1 a test went red, 2 no usable OMX_CONTRACT_INC (one line, stderr).
set -uo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
INC="${OMX_CONTRACT_INC:-}"
[ -n "$INC" ] || { echo "perturb-contract: OMX_CONTRACT_INC is unset: name the include directory of a (moved) contract render" >&2; exit 2; }
[ -f "$INC/omxcontract/omx_contract_limits.h" ] || { echo "perturb-contract: OMX_CONTRACT_INC=$INC has no omxcontract/omx_contract_limits.h" >&2; exit 2; }
INC="$(cd "$INC" && pwd)"
BUILD_DIR="${BUILD:-build}"
case "$BUILD_DIR" in /*) ;; *) BUILD_DIR="$HERE/$BUILD_DIR" ;; esac
OUT="$BUILD_DIR/perturb-contract"
TREE="$OUT/tree"
TESTS="${PERTURB_CONTRACT_TESTS:-suite negative consumer fx-oracles analysis-oracles}"
rm -rf "$OUT" && mkdir -p "$TREE" || exit 1
tar -C "$HERE" --exclude=./build --exclude=./.git -cf - . | tar -C "$TREE" -xf - || { echo "perturb-contract: the tree could not be copied" >&2; exit 1; }
DEFS=include/omxdsp/omxdsp_definitions.h
if [ -f "$INC/omxdsp/omxdsp_definitions.h" ]; then
  cp "$INC/omxdsp/omxdsp_definitions.h" "$TREE/$DEFS" || exit 1
  cmp -s "$HERE/$DEFS" "$TREE/$DEFS" && echo "perturb-contract: omxdsp_definitions.h: the render's equals the tree's" \
    || echo "perturb-contract: omxdsp_definitions.h: the render's replaces the tree's ($(diff "$HERE/$DEFS" "$TREE/$DEFS" | grep -c '^>') lines moved)"
fi
echo "perturb-contract: OMX_CONTRACT_INC=$INC, tests: $TESTS"
# shellcheck disable=SC2086
if make -C "$TREE" --no-print-directory -j"${OMX_JOBS:-2}" -k \
     OMX_CONTRACT_INC="$INC" $TESTS; then
  echo "perturb-contract: green: the code follows the declaration in $INC"
  exit 0
fi
echo "perturb-contract: RED: a test failed against the declaration in $INC; a value the code restates instead of reading it is a copy" >&2
exit 1
