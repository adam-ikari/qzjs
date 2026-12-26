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
# Interp (async) code calls setTimeout by name -- the guest must expose the
# timer functions as real globals, not only as an emitter lowering.
cat > "$work/timer.ts" <<'TS'
async function run(): Promise<void> {
  await new Promise<void>((r) => setTimeout(() => { r(); }, 0));
  console.log("interp-timer-done");
}
run();
TS
"$build/qzc" "$work/timer.ts" -o "$work/timer" >/dev/null
tout=$(cd "$work" && "$build/qzjs" timer.js)
if ! printf '%s' "$tout" | grep -q 'interp-timer-done'; then
    echo "FAIL: interp setTimeout/await did not complete: [$tout]"
    exit 1
fi
# Module-level async sends __module_init itself to interp; the loader must
# still invoke it (there is no wasm export to call).
cat > "$work/modinit.ts" <<'TS'
(async () => {
  await 1;
  console.log("module-init-interp");
})();
TS
"$build/qzc" "$work/modinit.ts" -o "$work/modinit" >/dev/null
mout=$(cd "$work" && "$build/qzjs" modinit.js)
if ! printf '%s' "$mout" | grep -q 'module-init-interp'; then
    echo "FAIL: interp __module_init was not invoked: [$mout]"
    exit 1
fi
echo "PASS: test_aot_stdout_flush"
