#!/usr/bin/env bash
# Continuous deployment, pulled by the server: deploy origin/main when it moves
# and its CI is green, and go back to the previous commit if the deploy fails.
#
#   scripts/auto-deploy.sh      run by the autodeploy@ systemd timer, every 2 min
#
# Pulled rather than pushed because the server has no open port and the
# repository is public: a self-hosted Actions runner would let a pull request
# run code here.
#
# One tick:
#   1. nothing new on origin/main, or that commit already failed  → exit
#   2. a check failed                                              → remember it, exit
#   3. checks still running                                        → exit, next tick,
#      unless the commit is a merge whose content its pull request already passed
#      them all with (tested_in_pull_request below): then no need to wait
#   4. fast-forward, run scripts/deploy.sh (build, restart, health gate)
#   5. on failure: back to the previous commit, deploy.sh again, exit 1
#
# A commit that failed is not retried; push a fix and the new commit is tried.
# Each attempt is recorded as a GitHub deployment (repository → Deployments).
# Checks named in AUTODEPLOY_IGNORE (space separated) are neither waited for nor
# read: publish-image pushes an image to the registry that no deploy uses, since
# deploy.sh builds its own.
# This file is the same in every repository that deploys this way.
set -euo pipefail
cd "$(dirname "$0")/.."

BRANCH="${AUTODEPLOY_BRANCH:-main}"
DEPLOY="${AUTODEPLOY_CMD:-scripts/deploy.sh}"
IGNORE="${AUTODEPLOY_IGNORE-publish-image}"
STATE="$(git rev-parse --absolute-git-dir)"
FAILED_FILE="$STATE/autodeploy-failed"

log() { echo "[autodeploy] $*"; }
short() { git rev-parse --short "$1"; }

exec 9>"$STATE/autodeploy.lock"
flock -n 9 || exit 0

git fetch --quiet origin "$BRANCH" 2>/dev/null || {
  log "git fetch failed (offline?), next tick"
  exit 0
}
current="$(git rev-parse HEAD)"
target="$(git rev-parse FETCH_HEAD)"
[[ "$target" == "$current" ]] && exit 0
[[ "$(cat "$FAILED_FILE" 2>/dev/null)" == "$target" ]] && exit 0

# ── Is this checkout in a state to deploy? ───────────────────────────────────
branch="$(git rev-parse --abbrev-ref HEAD)"
if [[ "$branch" != "$BRANCH" ]]; then
  log "on branch '$branch', not '$BRANCH': not deploying $(short "$target")"
  exit 0
fi
if ! git diff --quiet || ! git diff --cached --quiet; then
  log "uncommitted changes to tracked files: not deploying $(short "$target")"
  exit 0
fi
if ! git merge-base --is-ancestor "$current" "$target"; then
  log "origin/$BRANCH ($(short "$target")) is not ahead of $(short "$current"): not deploying"
  exit 0
fi

# ── CI gate ──────────────────────────────────────────────────────────────────
repo="$(git remote get-url origin | sed -E 's#^(git@github\.com:|https://github\.com/)##; s#\.git$##')"
# The checks of a commit, one "<status> <conclusion> <name>" per line, without
# the ignored ones. Fails when GitHub does not answer.
checks_of() {
  local all
  all="$(gh api "repos/$repo/commits/$(git rev-parse "$1")/check-runs?per_page=100" \
    --jq '.check_runs[] | "\(.status) \(.conclusion) \(.name)"' 2>/dev/null)" || return 1
  awk -v ignore="$IGNORE" '
    BEGIN { n = split(ignore, names, " "); for (i = 1; i <= n; i++) skip[names[i]] = 1 }
    { name = $0; sub(/^[^ ]+ [^ ]+ /, "", name); if (name != "" && !(name in skip)) print }
  ' <<<"$all"
}

# Did the pull request merged by commit $1 already pass the checks listed in $2,
# on exactly this content? Only when all of these hold:
#   - $1 is a merge of two parents, main then the pull request's head;
#   - the head contains that main, so a pull request to main ran its CI on the
#     head's own content (GitHub tests the head merged into its base). One
#     retargeted from another branch may not have: push to it before merging;
#   - the merge has the same git tree as the head: not one byte differs;
#   - every check run of the head is a success, re-runs and duplicates included
#     (skipped is not enough), and every check of $2 is among them.
# Anything else, an error included, is a no: the caller then waits for $1's CI.
tested_in_pull_request() {
  local parents main head done_there name
  read -r -a parents <<<"$(git rev-list --parents -n 1 "$1")"
  [[ ${#parents[@]} -eq 3 ]] || return 1
  main="${parents[1]}"
  head="${parents[2]}"
  git merge-base --is-ancestor "$main" "$head" || return 1
  [[ "$(git rev-parse "$1^{tree}")" == "$(git rev-parse "$head^{tree}")" ]] || return 1
  done_there="$(checks_of "$head")" || return 1
  [[ -n "$done_there" ]] || return 1
  if grep -qv '^completed success ' <<<"$done_there"; then return 1; fi
  while read -r _ _ name; do
    grep -qxF "completed success $name" <<<"$done_there" || return 1
  done <<<"$2"
}

checks="$(checks_of "$target")" || {
  log "GitHub unreachable, next tick"
  exit 0
}
if [[ -z "$checks" ]]; then
  # GitHub runs one CI at a time on main: that of a merge made while the previous
  # one runs lists no check until it ends. Its pull request still counts, once the
  # run is there, if it passed every check that the previous commit of main lists.
  waiting="$(gh api "repos/$repo/actions/runs?head_sha=$target&event=push" \
    --jq '[.workflow_runs[] | select(.status != "completed")] | length' 2>/dev/null)" || waiting=0
  previous="$(checks_of "$target^1")" || previous=""
  if [[ ! "$waiting" =~ ^[1-9][0-9]*$ || -z "$previous" ]] ||
    ! tested_in_pull_request "$target" "$previous"; then
    log "$(short "$target"): no CI run yet"
    exit 0
  fi
  log "$(short "$target"): its CI waits its turn, but its pull request passed the same content"
fi
bad="$(grep '^completed ' <<<"$checks" | grep -Ev '^completed (success|skipped|neutral) ' || true)"
if [[ -n "$bad" ]]; then
  echo "$target" >"$FAILED_FILE"
  log "$(short "$target"): CI failed, not deploying:"
  log "$bad"
  exit 0
fi
if [[ -n "$checks" ]] && grep -qv '^completed ' <<<"$checks"; then
  if ! tested_in_pull_request "$target" "$checks"; then
    log "$(short "$target"): CI still running"
    exit 0
  fi
  log "$(short "$target"): same content as its pull request, whose CI is green"
fi

# ── Deploy, and roll back if it fails ────────────────────────────────────────
# Best effort: a deploy must not depend on GitHub recording it.
deployment="$(gh api -X POST "repos/$repo/deployments" --input - --jq .id 2>/dev/null <<JSON || true
{"ref": "$target", "environment": "production", "auto_merge": false, "required_contexts": []}
JSON
)"
report() {
  [[ -n "$deployment" ]] || return 0
  gh api -X POST "repos/$repo/deployments/$deployment/statuses" \
    -f state="$1" -f description="$2" >/dev/null 2>&1 || true
}

# A line the deploy command may leave about its result, added to the status.
export DEPLOY_NOTE="$STATE/autodeploy-note"
rm -f "$DEPLOY_NOTE"
noted() { if [[ -s "$DEPLOY_NOTE" ]]; then printf ' (%.90s)' "$(head -1 "$DEPLOY_NOTE")"; fi; }

log "deploying $(short "$current") → $(short "$target")"
report in_progress "deploying"
git merge --quiet --ff-only "$target"
if DEPLOY_NO_PULL=1 "$DEPLOY"; then
  rm -f "$FAILED_FILE"
  report success "deployed $(short "$target")$(noted)"
  log "✓ deployed $(short "$target")"
  exit 0
fi

echo "$target" >"$FAILED_FILE"
log "✗ deploy of $(short "$target") failed, rolling back to $(short "$current")"
why="$(noted)"
git reset --quiet --keep "$current"
if DEPLOY_NO_PULL=1 "$DEPLOY"; then
  report failure "deploy failed$why, rolled back to $(short "$current")"
  log "rolled back to $(short "$current")"
  exit 1
fi
report error "deploy failed, and so did the rollback to $(short "$current")"
log "✗ rollback to $(short "$current") failed too: the stack needs a hand"
exit 2
