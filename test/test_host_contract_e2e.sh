#!/bin/bash
# Host consumption contract e2e -- runs test/host_contract_e2e.c on a real ISOLATED build.
#
# It covers what none of the 8 existing e2e tests do: whether **the consumption loop a host writes from the docs** actually works.
# The harness is a test-only host running its own single assertion; but the thing any host is sure to do -- "send and receive
# with the loop from the mailbox section of docs/{,zh/}c-api/runtime.md" -- is verified by no e2e, and the docs gate only guarantees
# that code compiles, not that it behaves correctly. Three paths:
#   1. The documented loop verbatim (the three states judged separately, library error frames recognized and **not broken out of**)
#   2. The loop driven by the host's own eventfd (qz_message_fd) + poll
#   3. Still drainable after qz_wait_idle (that is where the final drain happens)
#
# There is also a **drift guard**: the docs example and this program must use the same predicate for library error frames.
# Written once on each side with no check, sooner or later the docs say A while the program does B, and hosts copy the docs.
# Usage: bash test/test_host_contract_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build/qzjs}"
BUILD_DIR="$(cd "$(dirname "$AM")" && pwd)"
BIN="$BUILD_DIR/host_contract_e2e"

fail() { echo "FAIL: $1"; [ -n "${2:-}" ] && { echo "--- got:"; echo "$2"; }; exit 1; }

[ -x "$BIN" ] || fail "host_contract_e2e not built at '$BIN'(needs an ISOLATED + QZ_BUILD_TESTS=OFF build)"

# -- drift guard: the docs predicate == the program predicate --
DOC='docs/c-api/runtime.md'
PROG='test/host_contract_e2e.c'
# The docs contain the **plain-text** predicate, while the C program has the **escaped** form (\"type\":\"error\"),
# so the two must be matched separately. The first version grepped all three for plain text, so on the program side it matched the **comment** at the top of the file
# rather than the code -- the check was testing a comment, and stayed green when a negative control changed the code.

for f in "$DOC" "docs/zh/c-api/runtime.md"; do
  [ -f "$f" ] || fail "missing file $f"
  grep -q '"type":"error"' "$f" \
    || fail "no library error-frame predicate \"type\":\"error\" in $f (docs and program drifted?)"
done
# The program side must match the escaped form (what the code really looks like), not the plain text in a comment.
grep -q 'type\\":\\"error' "$PROG" \
  || fail "no escaped-form predicate in the code of $PROG (docs and program drifted?)"
# Conversely: no other error-frame predicate should appear in the code.
grep -q 'type\\":\\"fatal' "$PROG" \
  && fail "$PROG uses a predicate different from the docs (drift)"
grep -q 'keep draining' "$DOC" || fail "the EN docs no longer state 'do not break on error frames' -- did the consumption-loop promise change?"
# The zh docs are Chinese prose, so their guard keeps the Chinese phrase.
grep -q '不要 break' "docs/zh/c-api/runtime.md" || fail "the zh docs no longer state 'do not break on error frames'"

OUT="$(cd "$BUILD_DIR" && QZ_RT_SERVER="$BUILD_DIR/qzjs-rt" timeout 300 ./host_contract_e2e 2>&1)"; RC=$?
[ $RC -eq 0 ] || fail "host_contract_e2e (three consumption paths)" "$OUT"
echo "$OUT" | grep -q "path1 drained 40, in delivery order, no dupes or gaps" || fail "missing the path-1 assertion (documented loop verbatim / order / no dupes or gaps)" "$OUT"
echo "$OUT" | grep -q "path1 mailbox empty after draining" || fail "missing the path-1 mailbox-empty assertion" "$OUT"
echo "$OUT" | grep -q "path2 (host eventfd + poll) drained" || fail "missing the path-2 assertion (eventfd handoff)" "$OUT"
echo "$OUT" | grep -q "path3 still drained to" || fail "missing the path-3 assertion (drain after wait_idle)" "$OUT"

echo "PASS: host consumption contract -- documented loop verbatim / no break on error frames / mailbox empty after receiving all / host eventfd handoff / drain after wait_idle / docs and program predicates agree"
