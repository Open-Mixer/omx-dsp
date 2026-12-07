#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
# arms-check.sh [--self-test] — the sabotage and perturbation arms run in parallel (#231).
#   (no argument)  every test/**/*sabotage*.sh and test/perturb.sh that defines an arm function (run, run_arm,
#                  run_token, sabotage, perturb_one) either sources tools/arms.sh and calls arms_parallel and
#                  arms_wait, or starts its arms itself with `& pids+=($!)`: one that runs them one after another
#                  (the 56 to 95 minute Fedora cell) is named red.
#   --self-test    tools/arms.sh itself, on scratch scripts: two arms that each wait for the other's flag finish
#                  only when they run at once; two arms of ONE name write distinct files and read their own back
#                  (no shared directory); with two slots four arms never run more than two at a time; three arms
#                  of which two fail list BOTH, run the third to its end and make the script exit 1.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
pkg="$(cd "$here/.." && pwd)"

if [ "${1:-}" != --self-test ]; then
  bad=0 n=0
  while IFS= read -r f; do
    grep -qE '^(run|run_arm|run_token|sabotage|perturb_one)\(\) *\{' "$f" || continue
    n=$((n + 1))
    if grep -q 'tools/arms\.sh' "$f"; then
      if grep -qE '^arms_parallel ' "$f" && grep -qE '^arms_wait( |$)' "$f"; then
        # a function (re)defined after its arms_parallel line is the plain one again, and runs unparallel
        late="$(awk '/^arms_parallel /{p=1; for (i = 2; i <= NF; i++) w[$i] = 1; next} p && /^[a-z_]+\(\) *\{/ { n = $1; sub(/\(\).*/, "", n); if (n in w) print n }' "$f")"
        [ -z "$late" ] && continue
        echo "arms-check: $f defines $late after its arms_parallel line: that arm is not parallel" >&2; bad=1; continue
      fi
      echo "arms-check: $f sources tools/arms.sh but has no arms_parallel line and no arms_wait" >&2; bad=1
    elif grep -q '& pids+=(\$!)' "$f"; then continue
    else echo "arms-check: $f runs its arms one after another (source tools/arms.sh, arms_parallel, arms_wait)" >&2; bad=1
    fi
  done < <(cd "$pkg" && ls test/*sabotage*.sh test/*/*sabotage*.sh test/*/sabotage.sh test/perturb.sh 2>/dev/null | sort -u | sed "s|^|$pkg/|")
  [ "$n" -gt 10 ] || { echo "arms-check: FAIL — only $n scripts define an arm function; the scan sees nothing" >&2; exit 1; }
  [ "$bad" -eq 0 ] || exit 1
  echo "arms-check: all $n scripts run their arms in parallel"
  exit 0
fi

mkdir -p "${TMPDIR:-$pkg/build}"
t="$(mktemp -d "${TMPDIR:-$pkg/build}/arms-check.XXXXXX")"; trap 'rm -rf "$t"' EXIT
mk() { # $1 = name, stdin = the body; the script sees OUT and the arms.sh
  { echo 'set -euo pipefail'; echo "OUT=$t/$1.d; mkdir -p \$OUT; ARMS_SLOT_DIR=$t/$1.slots"; echo ". $here/arms.sh"; cat; } > "$t/$1.sh"
}
fail() { echo "arms-check: FAIL — $*" >&2; exit 1; }

mk rendezvous <<'EOS'
meet() { touch "$OUT/$1.flag"; for _ in $(seq 100); do [ -f "$OUT/$2.flag" ] && { echo "$1 met $2"; return 0; }; sleep 0.1; done; echo "$1 never met $2"; return 1; }
ARMS_SLOTS=4; arms_parallel meet
meet a b; meet b a
arms_wait
EOS
bash "$t/rendezvous.sh" > "$t/rendezvous.out" 2>&1 || { cat "$t/rendezvous.out" >&2; fail "two arms that wait for each other did not run at once"; }

mk samedir <<'EOS'
put() { local d="$OUT/$1.$ARM_ID"; mkdir -p "$d"; sleep 0.3; echo "$2" > "$d/x"; sleep 0.3; [ "$(cat "$d/x")" = "$2" ] || { echo "$1 read another arm's file"; return 1; }; echo "$1 $2 ok"; }
ARMS_SLOTS=4; arms_parallel put
put same one; put same two; put same three
arms_wait
EOS
bash "$t/samedir.sh" > "$t/samedir.out" 2>&1 || { cat "$t/samedir.out" >&2; fail "two arms of one name shared a directory"; }
[ "$(grep -c ' ok$' "$t/samedir.out")" = 3 ] || fail "an arm of three did not report"

mk bound <<'EOS'
hold() { echo $$ > "$OUT/live.$1"; n=$(ls "$OUT"/live.* | wc -l); echo "$n" >> "$OUT/peak"; sleep 0.5; rm -f "$OUT/live.$1"; }
ARMS_SLOTS=2; arms_parallel hold
hold 1; hold 2; hold 3; hold 4
arms_wait
EOS
bash "$t/bound.sh" > /dev/null 2>&1 || fail "the slot-bound script failed"
peak="$(sort -n "$t/bound.d/peak" | tail -1)"
[ "$peak" -le 2 ] || fail "with two slots $peak arms ran at once"
[ "$(wc -l < "$t/bound.d/peak")" = 4 ] || fail "not all four arms ran"
[ "$peak" -ge 2 ] || fail "with two slots the arms did not overlap (peak $peak)"

mk failing <<'EOS'
arm() { echo "arm $1 runs"; sleep 0.2; echo "arm $1 ends"; [ "$1" = ok ] || { echo "arm $1: FAIL — the sabotage left it green"; exit 1; }; }
ARMS_SLOTS=4; arms_parallel arm
arm bad1; arm ok; arm bad2
arms_wait
echo "UNREACHED"
EOS
rc=0; bash "$t/failing.sh" > "$t/failing.out" 2>&1 || rc=$?
[ "$rc" = 1 ] || fail "two failing arms: the script exited $rc, not 1"
grep -q '^\[arm ok\] arm ok ends$' "$t/failing.out" || fail "the passing arm did not run to its end"
grep -qE '^  arm bad1 ' "$t/failing.out" && grep -qE '^  arm bad2 ' "$t/failing.out" || fail "the summary does not list both failed arms"
grep -q '^arms: 2 of 3 arms FAILED' "$t/failing.out" || fail "the summary does not count 2 of 3"
grep -q UNREACHED "$t/failing.out" && fail "the script went on past a failed arm"
echo "arms-check: self-test ok (concurrent, own directories, slot-bound, every failure listed)"
