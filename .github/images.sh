#!/usr/bin/env bash
# Which firmware images this CI run builds (.github/workflows/build.yml, job "images").
#
# knob_starter: always. rev_probe and coproc_sleep are projects of their own (nothing outside
# their folder goes into them), so they build only when they may have changed:
#   - push / pull request: their folder or this CI changed since the commit compared with
#     (the push's previous head, the pull request's base); not known: built.
#   - release (a pushed v* tag, or Run workflow with a version): changed since the previous
#     release, or that release lacks the image: built. Else that release's image is attached
#     again, so every release carries all of them.
#   - Run workflow without a version: everything.
# The flasher zips carry the committed copies in firmware/ whenever an image isn't built.
#
# In: EVENT, BEFORE (push), PR_BASE (pull request), KNOB_VERSION (release), REPO, GH_TOKEN.
# Out ($GITHUB_OUTPUT): build=[{project,target}], reuse=[{project,tag}]; a summary line each.
set -euo pipefail

declare -A TARGET=([knob_starter]=esp32s3 [rev_probe]=esp32s3 [coproc_sleep]=esp32)
OPTIONAL=(rev_probe coproc_sleep)
CI_FILES=(.github/workflows/build.yml .github/images.sh)

out() { echo "$1" >> "${GITHUB_OUTPUT:-/dev/stdout}"; }
say() { echo "$1"; [[ -n "${GITHUB_STEP_SUMMARY:-}" ]] && echo "- $1" >> "$GITHUB_STEP_SUMMARY"; return 0; }

base="" prev=""
if [[ -n "${KNOB_VERSION:-}" ]]; then
  # the release before this one (the latest published that isn't this one)
  prev=$(gh api "repos/$REPO/releases?per_page=20" \
           --jq "[.[] | select(.draft | not) | select(.tag_name != \"$KNOB_VERSION\")][0].tag_name // empty" || true)
  if [[ -n "$prev" ]] && git fetch -q --depth=1000 origin "refs/tags/$prev:refs/tags/$prev" 2>/dev/null; then
    base="refs/tags/$prev"
  fi
elif [[ "${EVENT:-}" == pull_request ]]; then
  base="${PR_BASE:-}"
elif [[ "${EVENT:-}" == push ]]; then
  base="${BEFORE:-}"
fi
[[ "$base" =~ ^0+$ ]] && base=""                       # a new branch: nothing to compare with
if [[ -n "$base" ]] && ! git cat-file -e "$base^{commit}" 2>/dev/null; then
  git fetch -q --depth=1000 origin "$base" 2>/dev/null || true
  git cat-file -e "$base^{commit}" 2>/dev/null || base=""   # rewritten history: not known
fi

has_asset() {   # has_asset <tag> <file>
  gh api "repos/$REPO/releases/tags/$1" --jq '.assets[].name' 2>/dev/null | grep -qx "$2"
}

build=('{"project":"knob_starter","target":"esp32s3"}') reuse=()
say "knob_starter: built (always)"
for p in "${OPTIONAL[@]}"; do
  if [[ -z "$base" ]]; then
    why="built (nothing to compare with)"
  elif ! git diff --quiet "$base" HEAD -- "$p" "${CI_FILES[@]}"; then
    why="built (changed since ${prev:-${base:0:7}})"
  elif [[ -n "${KNOB_VERSION:-}" ]]; then
    if has_asset "$prev" "$p.bin"; then
      reuse+=("{\"project\":\"$p\",\"tag\":\"$prev\"}")
      say "$p: unchanged since $prev, its image attached again"
      continue
    fi
    why="built ($prev has no $p.bin)"
  else
    say "$p: skipped (unchanged since ${base:0:7})"
    continue
  fi
  build+=("{\"project\":\"$p\",\"target\":\"${TARGET[$p]}\"}")
  say "$p: $why"
done
join() { local IFS=,; echo "[$*]"; }
out "build=$(join "${build[@]}")"
out "reuse=$(join "${reuse[@]+"${reuse[@]}"}")"
