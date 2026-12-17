#!/usr/bin/env bash
# Regression: the guest event bridge must release the handle table and bump arena's per-request allocations.
# The failure point is the error path: when an error dispatch does not roll back, they only grow, and after ~60
# "big allocation then throw" rounds the guest becomes unreachable (it always died within 100 before the fix).
# The success path is healthy before and after the fix, but the same rollback covers it, so it is exercised too.
# The listening port is chosen by the loader ($PORT, default 18080); the guest's dispatch receives the event string.
set -euo pipefail
root=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
build=$(CDPATH='' cd -- "${1:-"$root/build-qzc"}" && pwd)

# This test needs a real listening socket. QZ_BUILD_TESTS=ON builds the CLI
# against mock_libuv (networking stubbed), where serve() never binds: skip
# loudly instead of failing. ctest marks it Skipped by the same message.
if "$build/qzjs" --version 2>&1 | grep -q "mock-libuv build"; then
    echo "SKIP: mock-libuv build has no networking; use a QZ_BUILD_TESTS=OFF CLI"
    exit 0
fi

port=$(node -e 'const s=require("net").createServer();s.listen(0,"127.0.0.1",()=>{console.log(s.address().port);s.close()})')
work=$(mktemp -d)
srv=""
trap '[ -n "$srv" ] && kill $srv 2>/dev/null; rm -rf "$work"' EXIT

cat > "$work/app.ts" <<'TS'
let hits = 0;
export function dispatch(ptr: number, len: number): string {
    hits++;
    const req = JSON.parse((globalThis as any).__qzEventArg(ptr, len));
    if (req.pathname === "/boom") {
        // make a request-scoped big allocation before failing, simulating a mid-render/parse failure
        const pad = JSON.parse(JSON.stringify({ s: "x".repeat(10000) }));
        throw new Error("boom " + pad.s.length);
    }
    const status = req.pathname === "/teapot" ? 418 : 200;
    return JSON.stringify({ status, headers: { "Content-Type": "text/plain" }, body: String(hits) });
}
TS

"$build/qzc" "$work/app.ts" -o "$work/app" >/dev/null 2>"$work/qzc.err" || {
    # qzc cannot merge guest/emitter wasm on machines without Binaryen: treat as SKIP (ctest uses the same regex).
    if grep -q 'wasm-merge' "$work/qzc.err"; then
        cat "$work/qzc.err"
        echo "SKIP: wasm-merge is required"
        exit 0
    fi
    cat "$work/qzc.err" >&2
    exit 1
}

(cd "$work" && PORT=$port exec "$build/qzjs" app.js >out.log 2>err.log) &
srv=$!

for _ in $(seq 1 50); do
    if curl -s -o /dev/null -m 1 "http://127.0.0.1:$port/"; then break; fi
    sleep 0.1
done

# Error path: 500 and the guest is not taken down (before the fix, probing after ~60 was unreachable)
for i in $(seq 1 150); do
    code=$(curl -s -o /dev/null -w '%{http_code}' -m 10 "http://127.0.0.1:$port/boom")
    [ "$code" = 500 ] || { echo "error dispatch #$i returned '$code'"; exit 1; }
done
alive=$(curl -s -m 5 -w '|%{http_code}' "http://127.0.0.1:$port/")
case "$alive" in
    *"|200") ;;
    *) echo "guest unhealthy after 150 error dispatches: '$alive'"; exit 1 ;;
esac

# Success path: non-200 responses roll back too; the counter proves guest state is still coherent
for i in $(seq 1 300); do
    code=$(curl -s -o /dev/null -w '%{http_code}' -m 5 "http://127.0.0.1:$port/teapot")
    [ "$code" = 418 ] || { echo "teapot dispatch #$i returned '$code'"; exit 1; }
done
hits=$(curl -s -m 5 "http://127.0.0.1:$port/")
# Count: readiness probe 1 + 150 error + probe after 150 = 1 + 300 teapot + this one = 1
test "$hits" = "453" || { echo "hits after 450 dispatches = '$hits' (expected 453)"; exit 1; }
kill -0 $srv
echo "PASS: per-request state reclaimed on error and success paths"
