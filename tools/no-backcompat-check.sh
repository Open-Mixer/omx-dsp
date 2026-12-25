#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas
#
# no-backcompat-check.sh — no old-release machinery in this tree. The library is a static archive shipped with its
# headers, and its tests judge today's data, so none of these exist:
#   - the patch-release API gate (patch-names check, its sabotage, its proofs list),
#   - proofs pinned to the library's first release or an old commit (the v0.1.3 header, the after-pin lists, the
#     gap-names test),
#   - a read of an old omx-contract release fixture, of the frozen limits sheet, or of the engine definitions frozen at
#     an old commit (test/fixtures/omx-contract-2.*, openmixer-6ee8a9bde101, frozen-limits-sheet.json, limits-0.1.3),
#   - a Breaks or Replaces line on omx-dsp-contract or omx-dsp-wasm in debian/control, except the one pair the owner
#     approved (below).
# The approved pair (owner ruling 2026-12-20, "yes, approve and narrow the check"): omx-dsp-contract and omx-dsp-wasm ship
# files libomxdsp-dev shipped before 0.36.2, and libomxdsp-dev 0.34.12 (public) and 0.35.1-2 (staging) are still installed,
# so a package may carry `Replaces: libomxdsp-dev (<< V)` AND `Breaks: libomxdsp-dev (<< V)`, both present, V being
# ${binary:Version} or the literal version of debian/changelog's first entry. A Breaks alone, a Replaces alone, another
# package name, an unbounded or `<=` bound stays refused. Recorded here and in BUILDING.md ("Upgrading from libomxdsp-dev").
# The rpm spec needs nothing: it has no Obsoletes/Conflicts on libomxdsp-dev (omx-dsp-devel) for these files.
# The omx-contract change that deletes those fixtures can only merge once nothing here reads them.
#
#   tools/no-backcompat-check.sh [DIR]      the check over DIR (default this checkout); exit 1 names every hit
#   tools/no-backcompat-check.sh --self-test  plants each old thing in a scratch tree and requires red, then a clean tree green
# The history files (debian/changelog, the spec's %changelog) record what happened and are not read.
# In a git checkout the files read are the ones git would commit (tracked, and untracked ones no ignore rule names): a tool's
# scratch that the checkout ignores (a CI runner's own directory beside the tree) is not this repository's code.
set -u
SELF=tools/no-backcompat-check.sh
PATTERN='patch-names-check|patch-names-sabotage|patch-count-proofs|contract-gap|after-pin|PIN_TAG|READS_PIN|ALIAS_REMOVAL|MOVED_AFTER_PIN|v0\.1\.3|omx-contract-2\.[0-9]|openmixer-6ee8a9bde101|frozen-limits-sheet|limits-0\.1\.3'


scan() {
  local d=$1 rc=0 f rel out
  while IFS= read -r f; do
    rel=${f#"$d"/}
    [ "$rel" = "$SELF" ] && continue
    [ "$rel" = debian/changelog ] && continue
    if [ "$rel" = packaging/omx-dsp.spec ]; then
      out=$(sed '/^%changelog/,$d' "$f" | grep -nE "$PATTERN")
    else
      out=$(grep -nIE "$PATTERN" "$f")
    fi
    if [ -n "$out" ]; then printf '%s\n' "$out" | sed "s|^|$rel:|"; rc=1; fi
  done < <(sh "$(dirname "$0")/tree-files.sh" "$d")
  if [ -f "$d/debian/control" ]; then
    ver=$(sed -n '1s/^[^(]*(\([^)]*\)).*/\1/p' "$d/debian/changelog" 2>/dev/null)
    awk -v ver="$ver" '
      function flush(   i, ok) {
        ok = (nb == 1 && nr == 1 && okb && okr)
        if (!ok && (pkg == "omx-dsp-contract" || pkg == "omx-dsp-wasm")) for (i = 1; i <= n; i++) { print "debian/control:" ln[i] ": " tx[i]; bad = 1 }
        n = 0; nb = nr = 0; okb = okr = 1
      }
      function good(line, rel,   v) {
        v = line; sub("^" rel ":[ \t]*", "", v); sub("[ \t]+$", "", v)
        return v == "libomxdsp-dev (<< ${binary:Version})" || (ver != "" && v == "libomxdsp-dev (<< " ver ")")
      }
      BEGIN { okb = okr = 1 }
      /^Package:/ { flush(); pkg = $2 }
      /^(Breaks|Replaces):/ {
        n++; ln[n] = FNR; tx[n] = $0
        if ($0 ~ /^Breaks:/) { nb++; if (!good($0, "Breaks")) okb = 0 }
        else { nr++; if (!good($0, "Replaces")) okr = 0 }
      }
      END { flush(); exit bad }' "$d/debian/control" || rc=1
  fi
  return $rc
}

if [ "${1:-}" = --self-test ]; then
  T=$(mktemp -d "${TMPDIR:-/tmp}/no-backcompat.XXXXXX"); trap 'rm -rf "$T"' EXIT
  fail=0
  fresh() { rm -rf "$T/t"; mkdir -p "$T/t/test" "$T/t/tools" "$T/t/debian" "$T/t/packaging"
    printf 'import x\n' > "$T/t/test/a.test.mjs"
    printf 'Package: omx-dsp-contract\nArchitecture: all\nDepends: x\n' > "$T/t/debian/control"
    printf 'Name: x\n%%changelog\n- patch-names-check once existed\n' > "$T/t/packaging/omx-dsp.spec"
    printf 'omx-dsp (0.1.3) unstable\n' > "$T/t/debian/changelog"; }
  fresh
  scan "$T/t" > /dev/null || { echo "no-backcompat-check --self-test: FAIL, a clean tree is red"; fail=1; }
  plant() { fresh; eval "$2"; if scan "$T/t" > /dev/null; then echo "no-backcompat-check --self-test: FAIL, $1 is not caught"; fail=1; fi; }
  plant "a read of an old release fixture" "echo \"readFileSync('test/fixtures/omx-contract-2.4.0/x.h')\" >> $T/t/test/a.test.mjs"
  plant "the frozen engine definitions" "echo 'test/fixtures/openmixer-6ee8a9bde101/e.h' >> $T/t/test/a.test.mjs"
  plant "the frozen limits sheet" "echo 'test/fixtures/frozen-limits-sheet.json' >> $T/t/test/a.test.mjs"
  plant "the v0.1.3 limits" "echo 'test/fixtures/limits-0.1.3/x' >> $T/t/test/a.test.mjs"
  plant "the v0.1.3 pin" "echo \"const PIN_TAG = 'v0.1.3';\" > $T/t/tools/p.mjs"
  plant "the after-pin lists" "echo \"import './after-pin.mjs'\" > $T/t/tools/p.mjs"
  plant "the patch-names check" "echo 'bash tools/patch-names-check.sh' > $T/t/tools/m.mk"
  plant "the patch-count proofs list" "echo 'x' > $T/t/tools/patch-count-proofs.txt; echo patch-count-proofs > $T/t/tools/n"
  PAIR="Replaces: libomxdsp-dev (<< \${binary:Version})\nBreaks: libomxdsp-dev (<< \${binary:Version})"
  ctl() { fresh; printf "$1\n" >> "$T/t/debian/control"; }
  ctl "$PAIR"
  scan "$T/t" > /dev/null || { echo "no-backcompat-check --self-test: FAIL, the approved Breaks+Replaces pair on libomxdsp-dev is red"; fail=1; }
  ctl "Replaces: libomxdsp-dev (<< 0.36.3-1)\nBreaks: libomxdsp-dev (<< 0.36.3-1)"; printf 'omx-dsp (0.36.3-1) unstable\n' > "$T/t/debian/changelog"
  scan "$T/t" > /dev/null || { echo "no-backcompat-check --self-test: FAIL, the pair bounded at the literal version is red"; fail=1; }
  refuse() { ctl "$2"; if scan "$T/t" > /dev/null; then echo "no-backcompat-check --self-test: FAIL, $1 is not caught"; fail=1; fi; }
  refuse "a Breaks alone on omx-dsp-contract" "Breaks: libomxdsp-dev (<< \${binary:Version})"
  refuse "a Replaces alone on omx-dsp-contract" "Replaces: libomxdsp-dev (<< \${binary:Version})"
  refuse "the pair on another package name" "Replaces: omx-rt-gate (<< \${binary:Version})\nBreaks: omx-rt-gate (<< \${binary:Version})"
  refuse "an unbounded pair" "Replaces: libomxdsp-dev\nBreaks: libomxdsp-dev"
  refuse "a <= bound" "Replaces: libomxdsp-dev (<= \${binary:Version})\nBreaks: libomxdsp-dev (<= \${binary:Version})"
  refuse "a bound that is not the package's own version" "Replaces: libomxdsp-dev (<< 9.9)\nBreaks: libomxdsp-dev (<< 9.9)"
  refuse "two packages' worth in one line" "Replaces: libomxdsp-dev (<< \${binary:Version}), other\nBreaks: libomxdsp-dev (<< \${binary:Version})"
  plant "the old thing above the spec's %changelog" "sed -i '1i BuildRequires: patch-names-check' $T/t/packaging/omx-dsp.spec"
  # a git checkout: a hit in a directory the checkout ignores is not read; one in an untracked file nothing ignores is
  fresh; git -C "$T/t" init -q; echo '/.runner-scratch/' >> "$T/t/.git/info/exclude"
  mkdir -p "$T/t/.runner-scratch"; echo 'test/fixtures/omx-contract-2.10.0/limits.h' > "$T/t/.runner-scratch/x.sh"
  scan "$T/t" > /dev/null || { echo "no-backcompat-check --self-test: FAIL, a hit in an ignored directory of a checkout is red"; fail=1; }
  echo 'test/fixtures/omx-contract-2.10.0/limits.h' > "$T/t/tools/new.sh"
  if scan "$T/t" > /dev/null; then echo "no-backcompat-check --self-test: FAIL, an untracked file of a checkout is not read"; fail=1; fi
  # The preflight's copy of the shared actions (.omx-preflight/, never tracked) quotes old fixtures: not this tree.
  fresh; mkdir -p "$T/t/.omx-preflight/dotgithub"
  echo 'green x test/fixtures/omx-contract-2.10.0/limits.h' > "$T/t/.omx-preflight/dotgithub/check.sh"
  scan "$T/t" > /dev/null || { echo "no-backcompat-check --self-test: FAIL, a planted .omx-preflight/ copy is read as this tree"; fail=1; }
  [ "$fail" -eq 0 ] && echo "no-backcompat-check --self-test: each old thing planted is red, a clean tree is green"
  exit "$fail"
fi

DIR=${1:-.}
DIR=${DIR%/}
if scan "$DIR"; then echo "no-backcompat-check: none of the old-release machinery is in $DIR"; else
  echo "no-backcompat-check: the lines above are old-release machinery; remove them (no compatibility mechanism without the owner's approval)" >&2; exit 1; fi
