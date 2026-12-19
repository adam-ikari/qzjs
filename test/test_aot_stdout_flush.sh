#!/usr/bin/env bash
# A console.log after `await` must reach a captured (piped) stdout.
# QuickJS console output is fully buffered on a pipe and the host may exit
# without a libc exit flush, so qz_destroy has to flush explicitly.
# Usage: test_aot_stdout_flush.sh [build-dir]
set -euo pipefail
build=${1:-build}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

cat > "$work/main.ts" <<'TS'
async function run(): Promise<void> {
  console.log("before-await");
  await 1;
  console.log("after-await");
}
run();
TS

"$build/qzc" "$work/main.ts" -o "$work/main" >/dev/null
out=$(cd "$work" && "$build/qzjs" main.js)
if ! printf '%s' "$out" | grep -q 'after-await'; then
    echo "FAIL: post-await console.log missing from captured stdout: [$out]"
    exit 1
fi
echo "PASS: test_aot_stdout_flush"
