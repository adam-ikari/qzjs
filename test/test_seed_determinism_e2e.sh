#!/bin/bash
# Deterministic random source e2e (brain/pages/qzvm-qzjs-layering.md constraint 3) --
# runs a real ISOLATED build and verifies `--seed=N` travels from the **host process**
# all the way to **the engine**.
#
# Why a separate one: under ISOLATED, JS runs in the spawned qzjs-rt child, and mainRT's
# qz_config_t can only travel via argv (host -> rt_host.c builds argv -> rt_main.c parses ->
# rt->config -> qz_runtime_init -> JS_SetRandomSeed). Wherever that chain breaks, the
# symptom is "the seed silently fails": `qz_create` still succeeds, the script still runs,
# only Math.random() differs on every run. Unit tests (THREAD build, qz_config_t passed
# directly) cannot see this stretch: they never cross a process boundary.
#
# Three assertions:
#   1. same seed twice -> stdout byte-identical
#   2. different seeds -> stdout differs (the seed is really used, not ignored as a constant)
#   3. no seed twice -> stdout differs (the default is still clock seeding, not quietly pinned to a constant)
#
# Usage: bash test/test_seed_determinism_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build/qzjs}"

fail() { echo "FAIL: $1"; [ -n "${2:-}" ] && { echo "--- got:"; echo "$2"; }; exit 1; }

[ -x "$AM" ] || fail "qzjs not found/executable at '$AM'"

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

# Take a run of Math.random() per invocation: only the sequence matters, not the wall clock.
# Take several numbers to avoid the "two runs happen to be equal" fluke (QuickJS's
# random_state is xorshift64star: the same seed necessarily gives the same sequence, and
# different seeds colliding on the first few values is practically impossible).
cat > "$TMP/seed.js" <<'JS'
const out = [];
for (let i = 0; i < 8; i++) out.push(Math.random());
console.log(JSON.stringify(out));
JS

run() {  # run <args...> -> stdout (strip any debug/log noise, keep only the last line)
    "$AM" "$@" "$TMP/seed.js" 2>/dev/null | tail -n 1
}

A1="$(run --seed=20261015)"
A2="$(run --seed=20261015)"
B="$(run --seed=424242)"
[ -n "$A1" ] || fail "empty output (seed=20261015)"

[ "$A1" = "$A2" ] || fail "same seed gave different output -- the seed did not cross the process boundary" "$A1
vs
$A2"
[ "$A1" != "$B" ] || fail "different seeds gave the same output -- the seed was ignored (degenerate constant)" "$A1"

C1="$(run)"
C2="$(run)"
[ "$C1" != "$C2" ] || fail "two runs without a seed gave the same output -- default clock seeding was broken" "$C1"

echo "PASS: deterministic random source -- --seed takes effect across the ISOLATED process boundary (same seed reproducible / different seeds differ / default still clock-seeded)"
