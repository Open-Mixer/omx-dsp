#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# selftest.sh — omx-dsp-rt-gate judged over its planted fixtures, red first, then the clean twins green,
# then the load refusals.
#
#   tools/rt-gate/selftest.sh GATE TABLES [--graphs DIR --tags FILE] [--cflags "FLAGS"]
#
# Each fixture is built the way a distribution builds, -O2 -Werror -D_FORTIFY_SOURCE=2
# -fstack-protector-strong (the gate takes the optimisation, the fortification and the stack
# protector's guard call out of its input). Each fixtures/*.c names what it binds and what the
# gate must say about it:
#   // abi: lv2|clap|... [...]    the --abi it binds, one word each (lv2 omx-clap-core binds both)
#   // tags: <file>               a thread-tag file the run reads
#   // needs: graphs              judged only when --graphs is given (omx-dsp's shipped graphs)
#   // expect: 0|1                the gate's exit code
#   // expect-red: <line>         every red the gate prints, exactly: no more, no fewer
#   // without-graphs-red: <line> the reds the same unit reads when the shipped graphs are left out
#   // roots: <line>              a ROOTS line the gate prints: a field, its role and how many functions it judged there
# Every fixture is judged twice: where it lies, and from a directory whose path is over 200 characters, where it must
# read the same reds and the same roots.
# fixtures/asm holds a function in assembler with its own plants, each refused by the words beside it, its callers, and
# the same callers judged from the graphs the gate wrote.
# A planted fixture judged green, a clean twin judged red, a red at another place or through another
# path, a missing red or an extra one: FAIL. Then every load refusal: a waiver-shaped row (a site, a
# field, a function of ours), a class outside the closed set (known-red, cannot-prove), a row without
# a reason or without the arm that measured it, a duplicate, a row for a forbidden symbol, an empty
# forbidden list and a per-consumer list beside the shipped ones must each exit 2 with REFUSED.
# Exit 0 when every case holds, 1 otherwise.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
GATE="$1"
TABLES="$2"
shift 2
GRAPHS=""; TAGS=""; EXTRA=""
while [ $# -gt 0 ]; do
  case "$1" in
    --graphs) GRAPHS="$2"; shift 2 ;;
    --tags) TAGS="$2"; shift 2 ;;
    --cflags) EXTRA="$2"; shift 2 ;;
    *) echo "selftest: unknown argument $1" >&2; exit 2 ;;
  esac
done
CC="${CC:-cc}"
SCRATCH="$(mktemp -d "${TMPDIR:-/tmp}/omx-rt-gate-selftest.XXXXXX")"
trap 'rm -rf "$SCRATCH"' EXIT
fail=0
cases=0

# a source directory with a path no fixed buffer of a sensible size holds
LONG="$SCRATCH/$(printf 'd%.0s' {1..120})/$(printf 'e%.0s' {1..120})"
mkdir -p "$LONG"

meta() { sed -n "s|^// $1: ||p" "$2"; }

judge() { # judge <fixture> <graphs?> <want-exit> <want-reds-file> <label>: where it lies, then from $LONG
  judge_at "$1" "$1" "$2" "$3" "$4" "$5"
  cp "$HERE/$1" "$LONG/"
  sed "s| at $1:| at $LONG/${1##*/}:|" "$4" > "$SCRATCH/long.reds"
  judge_at "$1" "$LONG/${1##*/}" "$2" "$3" "$SCRATCH/long.reds" "$5, from a long path"
}

judge_at() { # judge_at <fixture> <the unit's path> <graphs?> <want-exit> <want-reds-file> <label>
  local f="$1" unit="$2" g="$3" want="$4" reds="$5" label="$6" abi tags out rc args=()
  abi=$(meta abi "$HERE/$f")
  tags=$(meta tags "$HERE/$f")
  args=(--tables "$TABLES" --work "$SCRATCH/work.$cases")
  for a in $abi; do args+=(--abi "$a"); done
  [ -n "$tags" ] && args+=(--tags "$tags")
  if [ "$g" = yes ]; then args+=(--graphs "$GRAPHS" --tags "$TAGS"); fi
  out="$SCRATCH/out.$cases"
  # shellcheck disable=SC2086 # EXTRA is a flag list
  (cd "$HERE" && "$GATE" "${args[@]}" -- "$CC" -Wall -Wextra -Werror -O2 -Wp,-D_FORTIFY_SOURCE=2 -fstack-protector-strong -Ifixtures $EXTRA "$unit") \
    > "$out" 2> "$out.err"
  rc=$?
  cases=$((cases + 1))
  grep '^RT-' "$out" | sort > "$out.got"
  sort "$reds" > "$out.want"
  meta roots "$HERE/$f" | sort > "$out.roots.want"
  grep '^ROOTS ' "$out" | grep -xFf "$out.roots.want" | sort > "$out.roots.got"
  if [ "$rc" != "$want" ] || ! cmp -s "$out.got" "$out.want" || ! cmp -s "$out.roots.got" "$out.roots.want"; then
    echo "selftest: FAIL $label: exit $rc (want $want)"
    diff "$out.want" "$out.got" | sed 's/^/selftest:   /'
    diff "$out.roots.want" "$out.roots.got" | sed 's/^/selftest:   /'
    grep -v '^RT-\|^SUMMARY' "$out" | head -5 | sed 's/^/selftest:   /'
    tail -3 "$out.err" | sed 's/^/selftest:   /'
    fail=1
  else
    echo "selftest: ok   $label: exit $rc, $(wc -l < "$out.got") red"
  fi
}

# the planted fixtures first, then their clean twins
for f in $(cd "$HERE" && ls fixtures/*.c | grep -v '\.clean\.c$') $(cd "$HERE" && ls fixtures/*.clean.c); do
  needs=$(meta needs "$HERE/$f")
  if [ "$needs" = graphs ] && [ -z "$GRAPHS" ]; then continue; fi
  meta expect-red "$HERE/$f" > "$SCRATCH/reds"
  judge "$f" "$([ "$needs" = graphs ] && echo yes || echo no)" "$(meta expect "$HERE/$f")" "$SCRATCH/reds" "$f"
  if [ "$needs" = graphs ] && grep -q '^// without-graphs-red: ' "$HERE/$f"; then
    meta without-graphs-red "$HERE/$f" > "$SCRATCH/reds"
    judge "$f" no 1 "$SCRATCH/reds" "$f without the shipped graphs"
  fi
done

# a function of ours in assembler (fixtures/asm/abi_guard.S): its body is read, so the unit that calls it is green with it
# and red without; each of its plants is refused by its words; and a shipped graph is judged as its sources were
asm_case() { # asm_case <label> <want-exit> <want-line, one an output line must hold, "" for none> <want-reds-file> <gate arguments...>
  local label="$1" want="$2" line="$3" reds="$4" out="$SCRATCH/out.$cases" rc
  shift 4
  (cd "$HERE" && "$GATE" --tables "$TABLES" --work "$SCRATCH/work.$cases" "$@") > "$out" 2>&1
  rc=$?
  cases=$((cases + 1))
  grep '^RT-' "$out" | sort > "$out.got"
  if [ "$rc" = "$want" ] && sort "$reds" | cmp -s - "$out.got" && { [ -z "$line" ] || grep '^REFUSED ' "$out" | grep -qF -- "$line"; }; then
    echo "selftest: ok   $label: exit $rc, $(wc -l < "$out.got") red"
  else
    echo "selftest: FAIL $label: exit $rc (want $want${line:+, with \"$line\"})"
    sort "$reds" | diff - "$out.got" | sed 's/^/selftest:   /'
    grep -v '^RT-\|^SUMMARY\|^ROOTS ' "$out" | tail -4 | sed 's/^/selftest:   /'
    fail=1
  fi
}
ASM=fixtures/asm
# shellcheck disable=SC2206 # EXTRA is a flag list
BUILT=("$CC" -Wall -Wextra -Werror -O2 -Wp,-D_FORTIFY_SOURCE=2 -Ifixtures $EXTRA)
: > "$SCRATCH/none"
asm_case "a call through the assembler function, its body read" 0 "" "$SCRATCH/none" \
  --abi lv2 -- "${BUILT[@]}" $ASM/joined.c $ASM/guard.c $ASM/abi_guard.S
printf 'RT-EXTERNAL %s at fixtures/asm/guard.c:%s:3 via run[audio] -> guard_call\n' omx_abi_call6 17 omx_abi_call6d 18 > "$SCRATCH/unread"
asm_case "the same call, the assembler unit not given" 1 "" "$SCRATCH/unread" \
  --abi lv2 -- "${BUILT[@]}" $ASM/joined.c $ASM/guard.c
sed -n 's/^ \* plant: //p' "$HERE/$ASM/abi_guard.S" > "$SCRATCH/plants"
if [ "$(cut -d' ' -f1 "$SCRATCH/plants" | sort)" != "$(grep '^#' "$HERE/$ASM/abi_guard.S" | grep -o 'PLANT_[A-Z_]*' | sort -u)" ]; then
  echo "selftest: FAIL the plants $ASM/abi_guard.S lists are not the ones it builds"; fail=1
fi
while read -r plant words; do
  asm_case "assembler: $plant" 2 "$words" "$SCRATCH/none" --abi lv2 -- "${BUILT[@]}" "-D$plant" $ASM/joined.c $ASM/guard.c $ASM/abi_guard.S
done < "$SCRATCH/plants"
cp "$HERE/$ASM/abi_guard.S" "$SCRATCH/other_guard.S"
asm_case "assembler: a ruled name in another file" 2 "\`omx_abi_call6\` is no ruled assembler function of other_guard.S" "$SCRATCH/none" \
  --abi lv2 -- "${BUILT[@]}" $ASM/joined.c $ASM/guard.c "$SCRATCH/other_guard.S"
asm_case "assembler: a body that is refused writes no graph" 2 "a second call" "$SCRATCH/none" \
  --write-graphs "$SCRATCH/g.bad" -- "${BUILT[@]}" -DPLANT_SECOND_CALL $ASM/abi_guard.S
asm_case "the graphs of the caller and of the assembler function" 0 "" "$SCRATCH/none" \
  --write-graphs "$SCRATCH/g.ship" -- "${BUILT[@]}" $ASM/guard.c $ASM/abi_guard.S
asm_case "the caller judged from its shipped graphs" 0 "" "$SCRATCH/none" --abi lv2 --graphs "$SCRATCH/g.ship" -- "${BUILT[@]}" $ASM/joined.c
asm_case "the graph of a caller that saves the signal mask" 0 "" "$SCRATCH/none" \
  --write-graphs "$SCRATCH/g.mask" -- "${BUILT[@]}" -DSAVES_MASK $ASM/guard.c $ASM/abi_guard.S
echo "RT-EXTERNAL __sigsetjmp at fixtures/asm/guard.c:13:7 via run[audio] -> guard_call" > "$SCRATCH/mask"
asm_case "the signal mask saved in a shipped graph" 1 "" "$SCRATCH/mask" --abi lv2 --graphs "$SCRATCH/g.mask" -- "${BUILT[@]}" $ASM/joined.c
# a graph without the calls' text: red, although guard.c lies at the path the graph names
cp -r "$SCRATCH/g.ship" "$SCRATCH/g.mute"
sed -i 's/ *text: "[^"]*"//' "$SCRATCH/g.mute/guard.ci"
printf '%s at fixtures/asm/guard.c:%s via run[audio] -> guard_call\n' "RT-EXTERNAL __sigsetjmp" 15:7 "RT-BLOCK syscall" 19:3 > "$SCRATCH/mute"
asm_case "a shipped graph that does not show the calls' text" 1 "" "$SCRATCH/mute" --abi lv2 --graphs "$SCRATCH/g.mute" -- "${BUILT[@]}" $ASM/joined.c

# the load refusals: the shipped tables load; each planted row is refused, exit 2
refused() { # refused <label> <file> <row>
  local t="$SCRATCH/tables.$cases" rc
  cp -r "$TABLES" "$t"
  if [ "$2" = forbidden.tbl ] && [ "$3" = EMPTY ]; then : > "$t/forbidden.tbl"; else printf '%s\n' "$3" >> "$t/$2"; fi
  "$GATE" --tables "$t" --check-tables > "$t.out" 2>&1
  rc=$?
  cases=$((cases + 1))
  if [ "$rc" = 2 ] && grep -q '^REFUSED ' "$t.out"; then
    echo "selftest: ok   refused at load: $1 ($(grep -m1 '^REFUSED ' "$t.out" | sed 's/^REFUSED [^ ]*: //'))"
  else
    echo "selftest: FAIL $1 was not refused at load (exit $rc)"
    sed 's/^/selftest:   /' "$t.out" | head -5
    fail=1
  fi
}
if "$GATE" --tables "$TABLES" --check-tables > "$SCRATCH/tables.out" 2>&1; then
  echo "selftest: ok   the shipped tables load"
else
  echo "selftest: FAIL the shipped tables do not load"; sed 's/^/selftest:   /' "$SCRATCH/tables.out"; fail=1
fi
refused "a waiver naming a site" classes.tbl "fixtures/alloc-run.c:15 maths externals-arm:sinf planted"
refused "a waiver naming a field" classes.tbl "p->on_block maths externals-arm:sinf planted"
refused "a waiver naming a file" classes.tbl "alloc-run.c maths externals-arm:sinf planted"
refused "a waiver naming a function of ours" classes.tbl "omx_biquad_run maths externals-arm:sinf planted"
refused "a known-red row" classes.tbl "snprintf known-red externals-arm:snprintf planted"
refused "a cannot-prove row" classes.tbl "snprintf cannot-prove externals-arm:snprintf planted"
refused "a row without a reason" classes.tbl "cosf maths externals-arm:cosf"
refused "a row without the arm that measured it" classes.tbl "cosf maths"
refused "a duplicate row" classes.tbl "$(grep -m1 '^[a-z_]* maths ' "$TABLES/classes.tbl")"
refused "a row for a forbidden symbol" classes.tbl "malloc bulk-memory externals-arm:malloc planted"
refused "a host-buffer row for an unruled host call" classes.tbl "jack_port_register host-buffer externals-arm:jack_port_register planted"
refused "a host-buffer row for an unruled PipeWire call" classes.tbl "pw_stream_trigger_process host-buffer externals-arm:pw_stream_trigger_process planted"
refused "a thread-identity row for an unruled pthread call" classes.tbl "pthread_getattr_np thread-identity externals-arm:pthread_getattr_np planted"
refused "a cpu-identity row for an unruled call" classes.tbl "sched_getaffinity cpu-identity externals-arm:sched_getaffinity planted"
refused "a context-save row for an unruled call" classes.tbl "_setjmp context-save externals-arm:_setjmp planted"
refused "a forbidden row outside the closed codes" forbidden.tbl "snprintf RT-MAYBE planted"
refused "an empty forbidden list" forbidden.tbl EMPTY
refused "a per-consumer list" consumer.tbl "snprintf maths externals-arm:snprintf a consumer's own"
refused "a duplicate ABI role" lv2.abi "plugin LV2_Descriptor run audio"

if [ "$fail" = 0 ]; then
  echo "selftest: green, $cases cases"
else
  echo "selftest: RED"
fi
exit "$fail"
