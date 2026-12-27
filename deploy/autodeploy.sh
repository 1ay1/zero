#!/usr/bin/env bash
# Self-deploy driver for zero.xibe.ai. Run by the webhook (instant, on a push
# or a release) and by the systemd timer (30-minute backstop). Safe to run any
# time and concurrently: one deploy at a time, a burst of triggers is folded
# into one follow-up run, and nothing is built when nothing changed.
#
# The checkout it deploys from is its own (default ~/.cache/zero-site/repo) and
# is reset to origin/main on every run, so never edit in it.
#
# All of it sits inside main(), called on the last line: git reset rewrites
# this very file, and bash must not read the rest of a script that changed
# under it.
set -uo pipefail

main() {
  local PROJECT="${ZERO_SITE_CHECKOUT:-$HOME/.cache/zero-site/repo}"
  local REMOTE="${ZERO_SITE_REMOTE:-git@github.com:1ay1/zero.git}"
  local BRANCH=main
  local STATE="$HOME/.cache/zero-site/last-built"
  local MAX_SKIP_HOURS="${MAX_SKIP_HOURS:-12}"
  local LOGDIR="$HOME/.cache/zero-site"; mkdir -p "$LOGDIR"
  # (in a folder that's ours: a name in /tmp is anyone's to make first)
  local LOCK="$LOGDIR/autodeploy.lock"
  local LOG="$LOGDIR/autodeploy.log"
  log() { echo "[$(date -u +%Y-%m-%dT%H:%M:%SZ)] $*" | tee -a "$LOG"; }

  exec 9>"$LOCK"
  if ! flock -n 9; then
    log "deploy in progress: requesting a follow-up run"
    touch "$LOCK.rerun"
    return 0
  fi

  once() {
    if [ ! -d "$PROJECT/.git" ]; then
      log "cloning $REMOTE"
      mkdir -p "$(dirname "$PROJECT")"
      git clone --quiet "$REMOTE" "$PROJECT" || { log "clone failed"; return 1; }
    fi
    cd "$PROJECT" || return 1
    git fetch --quiet --tags --force origin "$BRANCH" || { log "git fetch failed"; return 1; }
    local sha tag
    sha=$(git rev-parse "origin/$BRANCH")
    git reset --hard --quiet "origin/$BRANCH" || { log "git reset failed"; return 1; }
    tag=$(git describe --tags --abbrev=0 2>/dev/null || echo none)

    local last_sha="" last_tag="" last_epoch=0
    # shellcheck disable=SC1090
    [ -r "$STATE" ] && . "$STATE"
    last_sha="${LAST_SHA:-}"; last_tag="${LAST_TAG:-}"; last_epoch="${LAST_EPOCH:-0}"
    local age_h=$(( ($(date -u +%s) - last_epoch) / 3600 ))

    if [ "${FORCE:-0}" != "1" ] && [ "$sha" = "$last_sha" ] && [ "$tag" = "$last_tag" ] \
       && [ "$age_h" -lt "$MAX_SKIP_HOURS" ]; then
      log "no change (${sha:0:7}, $tag, built ${age_h}h ago): skipping"
      return 0
    fi
    log "building ${sha:0:7} ($tag)"
    if bash "$PROJECT/deploy/deploy.sh" >>"$LOG" 2>&1 || { log "deploy failed, retrying once"; bash "$PROJECT/deploy/deploy.sh" >>"$LOG" 2>&1; }; then
      log "deploy OK: https://zero.xibe.ai is at ${sha:0:7} ($tag)"
      printf 'LAST_SHA=%s\nLAST_TAG=%s\nLAST_EPOCH=%s\n' "$sha" "$tag" "$(date -u +%s)" > "$STATE"
    else
      log "deploy FAILED twice (see $LOG)"
      return 1
    fi
  }

  local rc=0
  once || rc=1
  if [ -f "$LOCK.rerun" ]; then
    rm -f "$LOCK.rerun"
    log "follow-up run requested during the build"
    FORCE=1 once || rc=1
  fi
  return $rc
}

main "$@"
exit $?
