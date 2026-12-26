#!/bin/bash
# CI nightly (triggered by cron at 02:00): start a headless omp session that advances
# one CI fix from docs/CI_FIX_BACKLOG.md. Logs in /tmp/qzjs-ci-nightly/.
export PATH=/home/gem/.bun/bin:/home/gem/.local/bin:/home/gem/.local/share/pnpm:/usr/local/bin:/usr/bin:/bin
export HOME=/home/gem
LOGDIR=/tmp/qzjs-ci-nightly
mkdir -p "$LOGDIR"
cd /home/gem/project/qzjs || exit 1
log="$LOGDIR/nightly-$(date +%Y%m%d).log"
echo "[$(date -Is)] nightly start" >> "$log"
/home/gem/.bun/bin/omp -p --auto-approve --max-time=45m \
  'Read docs/CI_FIX_BACKLOG.md, take the first unfinished item from the "remaining" list, and carry it through completely: diagnose the root cause, fix it, verify locally (ON build_citest + ctest -L offline; use the matching config directory when sanitizers or engine config are involved), commit (conventional commit), push, re-verify with gh run watch and compare against the previous failure surface. Update the completed list in the backlog. Advance only one item per session and stop when it is done. Do not loosen checks or delete tests just to turn CI green. If the list is complete, print CI-ALL-GREEN and stop.' \
  >> "$log" 2>&1
echo "[$(date -Is)] nightly end rc=$?" >> "$log"
