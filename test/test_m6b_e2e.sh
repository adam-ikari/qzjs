#!/usr/bin/env bash
# M6b in-module guest primitive e2e aggregate: QZ contract surface (113 primitives) verified family by family.
# Usage: test/test_m6b_e2e.sh [build-dir]
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/.." && pwd)"
BUILD="${1:-$ROOT/build-inmod}"

fail() { echo "FAIL: $1"; exit 1; }
command -v node >/dev/null 2>&1 || fail "node not found"

WASM="$BUILD/src/qzvm/libqzvm.wasm"
[ -f "$WASM" ] || fail "libqzvm.wasm missing, run test/test_inmodule_guest_e2e.sh first"

run() {  # run <name> <script> [extra args...]
    local name="$1"; shift
    local out
    out="$(node "$@" 2>&1)" || { echo "$out" | tail -8; fail "$name"; }
    echo "$out" | grep -E '^PASS' | tail -1 || fail "$name (no PASS line)"
}

# Static check: QZ contract surface <-> libqzvm export signatures (an arity mismatch only explodes at link time)
run "signatures"        "$DIR/m6b-poc/check_qz_signatures.mjs" --libqzvm "$WASM"

run "primitives"        "$DIR/m6b-poc/e2e_prims.mjs"        --libqzvm "$WASM"
run "real-program"      "$DIR/m6b-poc/e2e_real_program.mjs" --libqzvm "$WASM"
run "prop-get"          "$DIR/m6b-poc/e2e_prop_get.mjs"     --libqzvm "$WASM"
run "builtin"           "$DIR/m6b-poc/e2e_builtin.mjs"      --libqzvm "$WASM"
run "closure"           "$DIR/m6b-poc/e2e_closure.mjs"      --libqzvm "$WASM"
run "class"             "$DIR/m6b-poc/e2e_class.mjs"        --libqzvm "$WASM"
run "mix-load"         "$DIR/m6b-poc/e2e_mixload.mjs"     --libqzvm "$WASM"
run "cls-load"         "$DIR/m6b-poc/e2e_clsload.mjs"     --libqzvm "$WASM"
run "str-load"         "$DIR/m6b-poc/e2e_strload.mjs"     --libqzvm "$WASM"
run "statics"           "$DIR/m6b-poc/e2e_statics.mjs"     --libqzvm "$WASM"
run "pojo"              "$DIR/m6b-poc/e2e_pojo.mjs"        --libqzvm "$WASM"
run "concat"            "$DIR/m6b-poc/e2e_concat.mjs"      --libqzvm "$WASM"
run "es-semantics"      "$DIR/m6b-poc/e2e_esemantics.mjs"  --libqzvm "$WASM"

echo "PASS: test_m6b_e2e (signature check + 13 e2e groups, incl. real workloads mix/cls/strwork + POJO materialization + ES semantics)"
