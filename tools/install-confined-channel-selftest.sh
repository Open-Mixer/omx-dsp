#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# install-confined-channel-selftest.sh — install-confined.sh installs omx-contract from the channel the build reads, never a
# fixed released one. With stub podman, dnf and pkg-config on the PATH and a FAKE channel .repo file declared:
#   outer: the podman run mounts the declared file as the container's channel repo;
#   inner: with that file present, the openmixer-release rpm (the released channel) is NOT installed;
#   control: with none declared, the released rpm is the fallback.
set -u
HERE=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT; mkdir "$t/bin"
printf '#!/bin/sh\necho "$@" >> "%s/podman.log"\nexit 0\n' "$t" > "$t/bin/podman"
printf '#!/bin/sh\necho "$@" >> "%s/dnf.log"\nexit 0\n' "$t" > "$t/bin/dnf"
printf '#!/bin/sh\nexit 1\n' > "$t/bin/pkg-config"
chmod +x "$t/bin/"*
echo '[fake-channel]' > "$t/fake.repo"
# The caller's environment is not the test's: the CI job exports OMX_INSTALL_CONFINED_INNER=1 for the whole job, which would skip
# the outer (podman) branch, and a declared channel there would leak into the control. Each call below sets what it tests.
unset OMX_INSTALL_CONFINED_INNER OMX_INSTALL_CONFINED_REPO OMX_INSTALL_CONFINED_CHANNEL_REPO
fail=0; ck() { if eval "$2"; then echo "ok: $1"; else echo "FAIL: $1"; fail=1; fi; }
PATH="$t/bin:$PATH" OMX_INSTALL_CONFINED_REPO="$t/fake.repo" bash "$HERE/tools/install-confined.sh" >/dev/null 2>&1
ck "outer mounts the declared channel repo" 'grep -q -- "-v $t/fake.repo:/etc/yum.repos.d/openmixer-channel.repo:ro" "$t/podman.log"'
rm -f "$t/dnf.log"
PATH="$t/bin:$PATH" OMX_INSTALL_CONFINED_INNER=1 OMX_INSTALL_CONFINED_CHANNEL_REPO="$t/fake.repo" bash "$HERE/tools/install-confined.sh" >/dev/null 2>&1
ck "inner with a declared channel never installs the released rpm" '! grep -q openmixer-release "$t/dnf.log"'
rm -f "$t/dnf.log"
PATH="$t/bin:$PATH" OMX_INSTALL_CONFINED_INNER=1 OMX_INSTALL_CONFINED_CHANNEL_REPO="$t/none.repo" bash "$HERE/tools/install-confined.sh" >/dev/null 2>&1
ck "control: no declared channel falls back to the released rpm" 'grep -q openmixer-release "$t/dnf.log"'
exit $fail
