#!/usr/bin/env bash
# 回归：guest 事件桥每请求都要释放 handle 表与 bump arena 的临时分配。
# 失败点在错误路径：错误 dispatch 不回滚时它们只增不减，约 60 次「先大分配再抛错」
# 后 guest 即 unreachable（修复前 100 次内必挂）。成功路径在修复前后都健康，
# 但同一回滚机制覆盖它，所以也打一遍。
# 监听端口由 loader 决定（$PORT，缺省 18080）；guest 的 dispatch 收到事件串。
set -euo pipefail
root=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
build=$(CDPATH='' cd -- "${1:-"$root/build-qzc"}" && pwd)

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
        // 错误前先做一块请求作用域的大分配，模拟渲染/解析中途失败
        const pad = JSON.parse(JSON.stringify({ s: "x".repeat(10000) }));
        throw new Error("boom " + pad.s.length);
    }
    const status = req.pathname === "/teapot" ? 418 : 200;
    return JSON.stringify({ status, headers: { "Content-Type": "text/plain" }, body: String(hits) });
}
TS

"$build/qzc" "$work/app.ts" -o "$work/app" >/dev/null 2>"$work/qzc.err" || {
    # 无 Binaryen 的机器上 qzc 无法合并 guest/emitter wasm：按 SKIP 处理（ctest 用同一条正则）。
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

# 错误路径：500 且 guest 不被拖垮（修复前 ~60 次后探测即 unreachable）
for i in $(seq 1 150); do
    code=$(curl -s -o /dev/null -w '%{http_code}' -m 10 "http://127.0.0.1:$port/boom")
    [ "$code" = 500 ] || { echo "error dispatch #$i returned '$code'"; exit 1; }
done
alive=$(curl -s -m 5 -w '|%{http_code}' "http://127.0.0.1:$port/")
case "$alive" in
    *"|200") ;;
    *) echo "guest unhealthy after 150 error dispatches: '$alive'"; exit 1 ;;
esac

# 成功路径：非 200 响应同样回滚；计数器证明 guest 状态仍连贯
for i in $(seq 1 300); do
    code=$(curl -s -o /dev/null -w '%{http_code}' -m 5 "http://127.0.0.1:$port/teapot")
    [ "$code" = 418 ] || { echo "teapot dispatch #$i returned '$code'"; exit 1; }
done
hits=$(curl -s -m 5 "http://127.0.0.1:$port/")
# 计数：就绪探测 1 + 150 error + 150 后探测 1 + 300 teapot + 本次 1
test "$hits" = "453" || { echo "hits after 450 dispatches = '$hits' (expected 453)"; exit 1; }
kill -0 $srv
echo "PASS: per-request state reclaimed on error and success paths"
