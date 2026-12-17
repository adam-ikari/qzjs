#!/bin/bash
# CI nightly scheduling (02:00 local time): hosted by the long-running hub
# process when cron/systemd is unavailable. Each trigger starts a headless omp
# session (--auto-approve) that advances one fix from docs/CI_FIX_BACKLOG.md;
# session logs go to /tmp/qzjs-ci-nightly/nightly-<date>.log.
set -u
cd "$(dirname "$0")/.."
LOGDIR=/tmp/qzjs-ci-nightly
mkdir -p "$LOGDIR"

PROMPT='Read docs/CI_FIX_BACKLOG.md, take the first unfinished item from the "remaining" list, and carry it through completely: diagnose the root cause, fix it, verify locally (ON build_citest + ctest -L offline; use the matching config directory when sanitizers or engine config are involved), commit (conventional commit), push, re-verify with gh run watch and compare against the previous failure surface. Update the completed list in the backlog. Advance only one item per session and stop when it is done. Do not loosen checks or delete tests just to turn CI green. If the list is complete, print CI-ALL-GREEN and stop.'

while :; do
  now=$(date +%s)
  next=$(date -d 'tomorrow 02:00' +%s)
  if [ "$(date +%H:%M)" \< '02:00' ]; then next=$(date -d 'today 02:00' +%s); fi
  sleep $((next - now))
  log="$LOGDIR/nightly-$(date +%Y%m%d).log"
  echo "[$(date -Is)] nightly start" >> "$log"
  omp -p --auto-approve --max-time=45m "$PROMPT" >> "$log" 2>&1
  echo "[$(date -Is)] nightly end rc=$?" >> "$log"
done
