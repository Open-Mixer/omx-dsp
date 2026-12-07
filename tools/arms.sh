# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# arms.sh — sourced by a sabotage or perturbation script (needs bash, and $OUT set): its sabotage functions run
# as parallel ARMS instead of one after another (#231). Every arm and its assertion stay exactly as the script
# wrote them; only the order they run in changes.
#
#   . "$PKG/tools/arms.sh"
#   arms_parallel run run_arm        # after the functions are defined: each call below now starts an arm
#   run term '…' ; run floor '…'     # unchanged call sites
#   arms_wait                        # before anything that reads an arm's result and before the closing echo
#
# What an arm gets: ARM_ID, a number unique in the script, so a function that builds in "$OUT/$name" appends
# ".$ARM_ID" and two arms of the same name never share a directory; its own log, "$OUT/.arms/<id>.log". What
# arms_wait does: waits for EVERY arm, prints each log in call order with its arm's label in front of every line,
# then lists every failed arm (never the first alone) and returns 1. The arms of all scripts of one make run
# share ARMS_SLOTS running slots (OMX_JOBS, else the CPUs), taken with flock on files in ARMS_SLOT_DIR, so the
# parallelism is the one make -jN was given and no more; without flock the arms are not bounded.
ARMS_DIR="${OUT:?arms.sh: OUT is not set}/.arms"
ARMS_SLOTS="${ARMS_SLOTS:-${OMX_JOBS:-$(nproc 2>/dev/null || echo 2)}}"
ARMS_SLOT_DIR="${ARMS_SLOT_DIR:-$OUT/../.arm-slots}"
ARMS_N=0; ARMS_PIDS=(); ARMS_LABELS=()
rm -rf "$ARMS_DIR" && mkdir -p "$ARMS_DIR"

arms_slot_take() {
  command -v flock >/dev/null 2>&1 || return 0
  mkdir -p "$ARMS_SLOT_DIR"
  local i fd
  while :; do
    for ((i = 0; i < ARMS_SLOTS; i++)); do
      exec {fd}>"$ARMS_SLOT_DIR/$i"
      if flock -n "$fd"; then return 0; fi   # held until this arm's subshell exits
      exec {fd}>&-
    done
    sleep 0.2
  done
}

arms_spawn() { # $1 = function, then its arguments
  local fn="$1"; shift
  if [ -n "${ARM_ID:-}" ]; then "__arms_orig_$fn" "$@"; return; fi   # an arm calling another: the same arm
  ARMS_N=$((ARMS_N + 1))
  local id=$ARMS_N
  ( ARM_ID=$id; export ARM_ID; arms_slot_take; "__arms_orig_$fn" "$@" ) > "$ARMS_DIR/$id.log" 2>&1 &
  ARMS_PIDS+=("$!"); ARMS_LABELS+=("$fn ${1:-}")
}

arms_parallel() { # the named functions, already defined, become arms
  local fn
  for fn; do
    eval "$(declare -f "$fn" | sed "1s/^$fn /__arms_orig_$fn /")"
    eval "$fn() { arms_spawn $fn \"\$@\"; }"
  done
}

arms_wait() {
  local i failed=() total=${#ARMS_PIDS[@]}
  for i in "${!ARMS_PIDS[@]}"; do
    wait "${ARMS_PIDS[$i]}" || failed+=("${ARMS_LABELS[$i]} (log $ARMS_DIR/$((i + 1)).log)")
    sed "s|^|[${ARMS_LABELS[$i]}] |" "$ARMS_DIR/$((i + 1)).log"
  done
  ARMS_PIDS=(); ARMS_LABELS=()
  [ ${#failed[@]} -eq 0 ] && return 0
  echo "arms: ${#failed[@]} of $total arms FAILED:"
  printf '  %s\n' "${failed[@]}"
  return 1
}
