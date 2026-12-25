#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# fuzz-lines-check.sh — a line number written beside a fuzz check is the line the check is on. A check is known by its
# comment in the harness (fuzz/checks.awk reads it), which moves with it; the number beside it is derived from that:
#   - docs/fuzz-checks.md: a row's `<harness>:<line>` from its Property (or Reason) column, and each `<file>:<line>` of
#     its Breakage column from the check's own records; every check has a row and every row a check
#   - fuzz/sabotage/*.patch: the line of `Breaks the check of fuzz/fuzz_<harness>.c:<line>` from its `Its property:` line
# The fuzz job runs on a dispatch alone, so a harness that gains a line would leave these stale until then: part of make
# checks, which reads text and builds nothing.
#
#   tools/fuzz-lines-check.sh              red on each stale number, naming the file and the row
#   tools/fuzz-lines-check.sh --write      writes the numbers the harnesses have now
#   tools/fuzz-lines-check.sh --self-test  a line added to a harness turns it red, and --write turns it green
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"

# read <tree>: C lines (file, abort line, text) and R lines (file, abort line, path, line, ...) of every check
read_checks() {
  local f
  for f in "$1"/fuzz/fuzz.h "$1"/fuzz/fuzz_*.c; do
    awk '{ print NR "|0|" $0 }' "$f" | awk -v file="${f##*/}" -v texts=1 -f "$HERE/fuzz/checks.awk" | sed 's/^/C\t/'
    awk '{ print NR "|0|" $0 }' "$f" | awk -v file="${f##*/}" -v records=1 -f "$HERE/fuzz/checks.awk" | sed 's/^/R\t/'
  done
}

# rewrite <tree> <file> <checks>: the file with the numbers the checks have; a row or patch of no check on stderr, exit 1
rewrite() {
  awk -v name="${2#"$1"/}" '
    FNR == NR {
      split($0, f, "\t")
      if (f[1] == "C") { t = key(f[4]); AT[f[2], t, ++N[f[2], t]] = f[3]; ALL[f[2] ":" f[3]] = t }
      else REC[f[2], f[3], ++NR_[f[2], f[3]]] = f[4] ":" f[5]
      next
    }
    # the text a check and its row share: a stop that is no property by its reason, up to a colon
    function key(t) { if (sub(/^not a property: /, "", t)) sub(/:.*/, "", t); return t }
    function bad(why) { print "fuzz-lines-check: " name ":" FNR ": " why > "/dev/stderr"; red = 1 }
    /^\| `fuzz[a-z_.]*:[0-9]+` \| / {
      split($0, col, " \\| ")
      h = col[1]; sub(/^\| `/, "", h); sub(/:.*/, "", h)
      t = col[2]; sub(/ \|$/, "", t)
      if (!((h, t, 1) in AT)) sub(/:.*/, "", t)
      l = AT[h, t, ++SEEN[h, t]]
      if (l == "") { bad("no check of " h " says: " col[2]); print; next }
      delete ALL[h ":" l]
      rest = $0; sub(/:[0-9]+`/, "", rest)
      out = "| `" h ":" l "`"; rest = substr(rest, length("| `" h) + 1)
      for (r = 1; match(rest, /`[a-z0-9_\/]+\.[ch]:[0-9]+` `/); r++) {
        p = REC[h, l, r]; sub(/^include\/omx-dsp\//, "", p)
        was = substr(rest, RSTART + 1, RLENGTH - 4)
        q = p; sub(/:.*/, "", q); w = was; sub(/:.*/, "", w)
        if (q != w) { bad("record " r " of the check names " (p == "" ? "nothing" : p) ", the row " was); p = was }
        out = out substr(rest, 1, RSTART) p "` `"; rest = substr(rest, RSTART + RLENGTH)
      }
      if (r - 1 != NR_[h, l] + 0) bad("the row has " r - 1 " breakages, the check " NR_[h, l] + 0 " records")
      print out rest
      next
    }
    /^Breaks the check of fuzz\// { head = $0; next }
    /^Caught by the seed input / && head != "" { seed = $0; next }
    head != "" {
      h = head; sub(/^Breaks the check of fuzz\//, "", h); sub(/:.*/, "", h)
      t = $0
      if (!sub(/^Its property: /, "", t)) bad("no `Its property:` line under the check and the seed")
      else if (N[h, t] != 1) bad("no one check of " h " says: " t)
      else sub(/:[0-9]+ /, ":" AT[h, t, 1] " ", head)
      print head; print seed; print; head = ""
      next
    }
    { print }
    END {
      if (name ~ /\.md$/) for (c in ALL) { print "fuzz-lines-check: " name ": no row for " c ": " ALL[c] > "/dev/stderr"; red = 1 }
      exit red
    }' "$3" "$2"
}

# run <tree> <write 0|1>
run() {
  local f rc=0
  local checks="$tmp/checks" new="$tmp/new"
  read_checks "$1" > "$checks"
  for f in "$1"/docs/fuzz-checks.md "$1"/fuzz/sabotage/*.patch; do
    rewrite "$1" "$f" "$checks" > "$new" || { rc=1; continue; }
    cmp -s "$f" "$new" && continue
    if [ "$2" = 1 ]; then cat "$new" > "$f"; echo "fuzz-lines-check: ${f#"$1"/} written"; continue; fi
    diff "$f" "$new" | sed -n "s|^< |fuzz-lines-check: ${f#"$1"/} is stale: |p" | cut -c1-200
    rc=1
  done
  return $rc
}

tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
case "${1:-}" in
  --self-test)
    t="$tmp/tree"; mkdir -p "$t/docs"; cp -r "$HERE/fuzz" "$t/"; cp "$HERE/docs/fuzz-checks.md" "$t/docs/"
    run "$t" 0 > /dev/null || { echo "fuzz-lines-check: self-test: the tree is not green"; exit 1; }
    sed -i '1i /* one line more */' "$t/fuzz/fuzz_fx.c"
    out=$(run "$t" 0 2>&1) && { echo "fuzz-lines-check: self-test: a harness one line longer went unnamed"; exit 1; }
    for want in "docs/fuzz-checks.md is stale" "fuzz/sabotage/fx-init-rate.patch is stale"; do
      grep -qF "$want" <<<"$out" || { echo "fuzz-lines-check: self-test: not named: $want"; exit 1; }
    done
    run "$t" 1 > /dev/null && run "$t" 0 || { echo "fuzz-lines-check: self-test: --write did not turn it green"; exit 1; }
    sed -i 's/Two inits at one rate answer the same/Two inits agree/' "$t/fuzz/fuzz_fx.c"
    out=$(run "$t" 0 2>&1) && { echo "fuzz-lines-check: self-test: a row of no check went unnamed"; exit 1; }
    grep -qF "no row for" <<<"$out" || { echo "fuzz-lines-check: self-test: a check without a row went unnamed"; exit 1; }
    echo "fuzz-lines-check: self-test green" ;;
  --write) run "$HERE" 1 ;;
  "") run "$HERE" 0 || { echo "fuzz-lines-check: RED; tools/fuzz-lines-check.sh --write puts the numbers right"; exit 1; }
      echo "fuzz-lines-check: every line beside a fuzz check is the check's own" ;;
  *) echo "usage: fuzz-lines-check.sh [--write | --self-test]" >&2; exit 2 ;;
esac
