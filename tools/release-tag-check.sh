#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
#
# release-tag-check.sh — a v* tag BUILDS and PUBLISHES, and a push of a branch starts nothing (owner ruling 2026-12-14,
# ops#120 P2: GitHub = push the branch and tag it; devel is built on our own hosts; no staging channel, no promotion):
# release.yml and publish.yml are read as YAML and held to it.
#
#   tools/release-tag-check.sh             the check of the tree's workflows
#   tools/release-tag-check.sh --sabotage  each careless edit below, planted in a copy, must be named red
#
# release.yml: the trigger is the v* tag push (no branch) and a dispatch; the rpm and deb build jobs wait for check, publish on
# a tag alone (publish: github.ref_type == 'tag'), take the matrix input, full unless asked (the matrix input offers
# quick and full, full by default: owner ruling 2026-11-26); a check job holds the tag to `make version` and to main; no
# promote job and no staged, version or commit input remain.
# publish.yml: a tag alone never publishes (owner ruling 2026-12-02: the organisation's npm-publish playbook dispatches it at
# the release tag): no push and no workflow_run trigger, a dispatch whose dry-run input defaults to true, a real publish
# refused off a v* tag ref, a gate that finds the tag's successful release run and refuses one whose rpm or deb jobs
# failed or never published, and a checkout of the dispatched commit.
# Publish only by tagging (Open-Mixer/.github#126; omx-dsp#94, where a dispatch of a tag ref with publish=true attached
# the API reference to the release): no trigger declares a publish input and nothing reads inputs.publish (a dispatch is a
# dry run), and every step that writes to the GitHub release (gh release upload, create or edit) runs under an if, its
# own or its job's, holding both github.event_name == 'push' and startsWith(github.ref, 'refs/tags/').
set -uo pipefail
cd "$(dirname "$0")/.." || exit 2
REL="${RELEASE_YML:-.github/workflows/release.yml}"
PUB="${PUBLISH_YML:-.github/workflows/publish.yml}"

check() { # <release.yml> <publish.yml>: one line per finding, exit 1 on any
  python3 -I - "$1" "$2" <<'PY'
import re, sys, yaml
rel = yaml.load(open(sys.argv[1]), Loader=yaml.BaseLoader)
pub = yaml.load(open(sys.argv[2]), Loader=yaml.BaseLoader)
bad = []
jobs = rel.get("jobs", {})
on = rel.get("on", {})
disp = (on.get("workflow_dispatch") or {}).get("inputs", {})
m = disp.get("matrix", {})
if m.get("options") != ["quick", "full"] and sorted(m.get("options") or []) != ["full", "quick"]:
    bad.append("release.yml: the matrix input does not offer quick and full")
if m.get("default") != "full":
    bad.append("release.yml: the matrix input's default is not full (every package in every cell, owner ruling 2026-11-26; quick is asked for by name)")
if "push" not in on or "v*" not in str((on.get("push") or {}).get("tags")):
    bad.append("release.yml: no v* tag push trigger")
if (on.get("push") or {}).get("branches"):
    bad.append("release.yml: a push of a branch starts the workflow (only the v* tag builds: ops#120 P2)")
for trigger in ("workflow_dispatch", "workflow_call"):
    for k in ("staged", "version", "commit"):
        if k in ((on.get(trigger) or {}).get("inputs") or {}):
            bad.append(f"release.yml: a {k} input under {trigger}: nothing is staged or promoted any more")
if "promote" in jobs or "promote-staged.yml" in open(sys.argv[1]).read():
    bad.append("release.yml: a promote job (promote-staged.yml) remains: a tag builds, it never promotes")
for j in ("rpm", "deb"):
    job = jobs.get(j, {})
    w = job.get("with", {})
    if "if" in job:
        bad.append(f"release.yml: the {j} build has an if ({job.get('if')!r}): the tag builds, a dry run builds, nothing else is asked")
    if str(job.get("needs")) != "check":
        bad.append(f"release.yml: the {j} build does not wait for check")
    if w.get("publish") != "${{ github.ref_type == 'tag' }}":
        bad.append(f"release.yml: the {j} build publishes on {w.get('publish')!r}, not on a tag alone")
    if w.get("matrix") != "${{ inputs.matrix || 'full' }}":
        bad.append(f"release.yml: the {j} build does not take the matrix input, full unless asked")
    if "staged" in w:
        bad.append(f"release.yml: the {j} build passes staged: nothing is staged any more")
    if job.get("secrets") != "inherit":
        bad.append(f"release.yml: the {j} build does not inherit the secrets")
chk = jobs.get("check", {})
if "if" in chk:
    bad.append("release.yml: the check job has an if: its steps hold the tag, so the builds wait for it on every run")
steps = " ".join(s.get("run", "") for s in chk.get("steps", []))
if "make -s version" not in steps:
    bad.append("release.yml: no check job holds the tag to make version")
if "merge-base --is-ancestor" not in steps or "origin/main" not in steps:
    bad.append("release.yml: no check job holds the tag's commit to main")
for s in chk.get("steps", []):
    if s.get("run") and "if" not in s:
        bad.append(f"release.yml: check step '{s.get('name')}' runs on every run, a dry run included: hold it to a tag")
api = jobs.get("api-docs", {})
if "promote" in str(api.get("needs")) or "promote" in api.get("if", ""):
    bad.append("release.yml: api-docs reads a promote job")
# publish only by tagging (omx-dsp#94): a dispatch is a dry run, whatever its inputs say
for trigger in ("workflow_dispatch", "workflow_call"):
    if "publish" in ((on.get(trigger) or {}).get("inputs") or {}):
        bad.append(f"release.yml: a publish input under {trigger} (a dispatch is a dry run: only a tag push publishes)")
if "inputs.publish" in open(sys.argv[1]).read():
    bad.append("release.yml: inputs.publish is read, an input no trigger declares (a dispatch publish is gone)")
TAG_PUSH = ("github.event_name == 'push'", "startsWith(github.ref, 'refs/tags/')")
tag_push = lambda cond: all(t in cond for t in TAG_PUSH)
releasing = 0
for j, job in jobs.items():
    for s in job.get("steps", []) or []:
        verb = re.search(r"gh release (upload|create|edit)", s.get("run", ""))
        if not verb:
            continue
        releasing += 1
        if not (tag_push(s.get("if", "")) or tag_push(job.get("if", ""))):
            bad.append(f"release.yml: job {j} step '{s.get('name') or verb.group(0)}' writes to the release (gh release {verb.group(1)}) under if `{s.get('if') or job.get('if') or ''}`: not held to a tag push ({' and '.join(TAG_PUSH)})")
if not releasing:
    bad.append("release.yml: no step writes to the GitHub release (the API reference is attached by one): nothing for the tag-push law to hold")
pon = pub.get("on", {})
if "push" in pon:
    bad.append("publish.yml: a push trigger publishes npm on the bare tag")
if "workflow_run" in pon:
    bad.append("publish.yml: a workflow_run trigger publishes npm when the tag's release completes, beside the playbook")
dr = ((pon.get("workflow_dispatch") or {}).get("inputs") or {}).get("dry-run") or {}
if dr.get("type") != "boolean" or dr.get("default") != "true":
    bad.append("publish.yml: no dispatch with a dry-run input that defaults to true")
steps = [s for j in pub.get("jobs", {}).values() for s in j.get("steps", [])]
real = lambda name: [s for s in steps if s.get("name") == name and s.get("if") == "${{ !inputs.dry-run }}"]
if not any('[ "$GITHUB_REF_TYPE" = tag ] && [[ "$TAG" == v* ]]' in s.get("run", "") for s in real("A real publish is dispatched at a v* tag")):
    bad.append("publish.yml: a real publish is not refused off a v* tag ref")
gate = " ".join(s.get("run", "") for s in real("The release run built the tag"))
if 'select(.path == \\".github/workflows/release.yml\\" and .head_sha == \\"$SHA\\" and .conclusion == \\"success\\")' not in gate:
    bad.append("publish.yml: the gate does not find the tag's successful release run at its commit")
if "grep -E '^(rpm|deb) / '" not in gate or '$2 != "success" && $2 != "skipped"' not in gate or "Sign and publish" not in gate:
    bad.append("publish.yml: no gate refuses a release run whose rpm or deb jobs did not build and publish")
co = [s for s in pub.get("jobs", {}).get("publish", {}).get("steps", []) if s.get("uses", "").startswith("actions/checkout")]
if not co or "env.SHA" not in co[0].get("with", {}).get("ref", ""):
    bad.append("publish.yml: the publish does not check out the dispatched commit")
print("\n".join(bad))
sys.exit(1 if bad else 0)
PY
}

# shellcheck disable=SC2016  # the planted texts are YAML and awk, single-quoted on purpose
if [ "${1:-}" = --sabotage ]; then
  tmp=$(mktemp -d) || exit 2; trap 'rm -rf "$tmp"' EXIT; rc=0
  plant() { # <name> <file: rel|pub> <python replace old> <new> <expected finding pattern>
    cp "$REL" "$tmp/rel.yml"; cp "$PUB" "$tmp/pub.yml"
    python3 -I -c 'import sys; p,o,n=sys.argv[1:4]; s=open(p).read(); assert o in s, "the plant matched nothing: "+o; open(p,"w").write(s.replace(o,n,1))' "$tmp/$2.yml" "$3" "$4" || { echo "FAIL sabotage $1: nothing to plant"; rc=1; return; }
    out=$(check "$tmp/rel.yml" "$tmp/pub.yml") && { echo "FAIL sabotage $1: still green"; rc=1; return; }
    grep -qE "$5" <<< "$out" || { echo "FAIL sabotage $1: red, but not by name: $out"; rc=1; return; }
    echo "ok   sabotage $1: $(grep -m1 -E "$5" <<< "$out")"
  }
  plant "the devel push trigger back" rel "    tags: ['v*']
  workflow_dispatch:" "    tags: ['v*']
    branches: [devel]
  workflow_dispatch:" 'push of a branch starts'
  plant "the rpm build gated off the tag" rel "  rpm:
    needs: check" "  rpm:
    if: github.ref_type != 'tag'
    needs: check" 'rpm build has an if'
  plant "the deb build never publishes" rel "      binary-names: libomxdsp-dev omx-dsp-rt-gate omx-dsp-contract libomx-dsp-view0
      publish: \${{ github.ref_type == 'tag' }}" "      binary-names: libomxdsp-dev omx-dsp-rt-gate omx-dsp-contract libomx-dsp-view0
      publish: false" 'deb build publishes on'
  plant "the rpm build quick on a tag" rel "      matrix: \${{ inputs.matrix || 'full' }}
      package-name: omx-dsp
      binary-names: omx-dsp-devel" "      matrix: quick
      package-name: omx-dsp
      binary-names: omx-dsp-devel" 'rpm build does not take the matrix input'
  plant "a promote job back" rel "  # the generated C API reference" "  promote:
    needs: check
    uses: Open-Mixer/.github/.github/workflows/promote-staged.yml@openmixer-v1

  # the generated C API reference" 'promote job'
  plant "a staged input back" rel "      matrix:
        description:" "      staged:
        type: boolean
      matrix:
        description:" 'staged input under workflow_dispatch'
  plant "quick by default" rel "        options: [quick, full]
        default: full" "        options: [quick, full]
        default: quick" "default is not full"
  plant "the rpm build not waiting for check" rel "  rpm:
    needs: check" "  rpm:" 'rpm build does not wait for check'
  plant "the check job skipped off a tag" rel "    name: The tag is the version, on main
" "    name: The tag is the version, on main
    if: github.ref_type == 'tag'
" 'check job has an if'
  plant "no on-main step" rel "git merge-base --is-ancestor" "git merge-base" 'commit to main'
  plant "the build secrets dropped" rel "      binary-names: omx-dsp-devel omx-dsp-rt-gate omx-dsp-view
      publish: \${{ github.ref_type == 'tag' }}
      needs-mod-host: false
      runner: \${{ inputs.runner || 'ubuntu-latest' }}
      channel-deps: true
    secrets: inherit" "      binary-names: omx-dsp-devel omx-dsp-rt-gate omx-dsp-view
      publish: \${{ github.ref_type == 'tag' }}
      needs-mod-host: false
      runner: \${{ inputs.runner || 'ubuntu-latest' }}
      channel-deps: true" 'rpm build does not inherit'
  plant "the API reference attached on a dispatch of a tag ref (omx-dsp#94)" rel "        if: \${{ github.ref_type == 'tag' && (github.event_name == 'push' && startsWith(github.ref, 'refs/tags/')) }}" "        if: \${{ github.ref_type == 'tag' && (github.event_name == 'push' || inputs.publish == true) }}" "step 'Attach to the release' writes to the release .* not held to a tag push"
  plant "a publish dispatch input" rel "      matrix:
        description:" "      publish:
        description: 'Sign and publish'
        type: boolean
        default: false
      matrix:
        description:" 'publish input under workflow_dispatch'
  plant "a read of inputs.publish" rel "          name: omx-dsp-api-docs
          path: omx-dsp-api-docs-*.tar.gz" "          name: omx-dsp-api-docs
          path: omx-dsp-api-docs-*.tar.gz
          retention-days: \${{ inputs.publish && 90 || 2 }}" 'inputs.publish is read'
  plant "the attach step moved out of its if" rel "        if: \${{ github.ref_type == 'tag' && (github.event_name == 'push' && startsWith(github.ref, 'refs/tags/')) }}
        env:" "        env:" "step 'Attach to the release' writes to the release .* under if .*: not held to a tag push"
  plant "npm on the bare tag" pub "on:
  workflow_dispatch:" "on:
  push:
    tags: ['v*']
  workflow_dispatch:" 'push trigger publishes npm'
  plant "npm on release completing" pub "on:
  workflow_dispatch:" "on:
  workflow_run:
    workflows: [release]
    types: [completed]
  workflow_dispatch:" 'workflow_run trigger publishes npm'
  plant "a dispatch publishes by default" pub "        type: boolean
        default: true" "        type: boolean
        default: false" 'dry-run input that defaults to true'
  plant "a real publish off a tag" pub '[ "$GITHUB_REF_TYPE" = tag ] && ' '' 'not refused off a v\* tag ref'
  plant "any release run of the tag" pub ' and .conclusion == \"success\"' '' "successful release run"
  plant "the gate on a dry run only" pub "      - name: The release run built the tag
        if: \${{ !inputs.dry-run }}" "      - name: The release run built the tag
        if: \${{ inputs.dry-run }}" 'no gate refuses'
  plant "another commit checked out" pub "          ref: \${{ env.SHA }}" "          ref: main" 'check out the dispatched commit'
  plant "a failed build passes the gate" pub '$2 != "success" && $2 != "skipped"' '$2 == "none"' 'no gate refuses'
  plant "the publish job not required" pub 'Sign and publish' 'Anything' 'no gate refuses'
  plant "no rpm and deb gate" pub "grep -E '^(rpm|deb) / '" "grep -E '^(anything) / '" 'no gate refuses'
  [ $rc = 0 ] && echo "release-tag-check --sabotage: every planted edit named"; exit $rc
fi

out=$(check "$REL" "$PUB"); rc=$?
[ -n "$out" ] && printf '%s\n' "$out"
[ $rc = 0 ] && echo "release-tag-check: a tag builds and publishes, a branch push starts nothing; npm follows the release" || echo "release-tag-check: FAIL"
exit $rc
