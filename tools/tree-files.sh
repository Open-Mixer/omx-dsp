#!/usr/bin/env sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# tree-files.sh — every file of a source tree, for the checks that read the whole tree (no-backcompat-check,
# contract-include-selftest's pins scan). The one list of what is not the tree lives here and nowhere else:
#   .git            the repository
#   build           make's output
#   node_modules    installed packages
#   .omx-preflight  the preflight's copy of the shared actions and its plans (git-excluded, never tracked)
# A checker that walks the whole tree reads this list through this script; it never keeps a prune list of its own.
#
# In a git checkout the tree is what git would commit: the tracked files and the untracked ones no ignore rule names
# (a scratch directory a CI runner keeps inside the checkout and ignores is not this repository's code); the list above
# still holds there. Outside a checkout (a tarball, a self-test's plant) the directories above are pruned.
#
#   tools/tree-files.sh DIR   prints DIR/<path> for every regular file of the tree
set -eu
[ "$#" -eq 1 ] && [ -d "$1" ] || { echo "usage: tools/tree-files.sh DIR" >&2; exit 2; }
if git -C "$1" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
  git -C "$1" ls-files -co --exclude-standard | grep -vE '(^|/)(build|node_modules|\.omx-preflight)/' |
    while IFS= read -r f; do [ -f "$1/$f" ] && printf '%s\n' "$1/$f"; done
else
  find "$1" \( -name .git -o -name build -o -name node_modules -o -name .omx-preflight \) -prune -o -type f -print
fi
