// 最小复现 / 度量：普通递归看 JS 栈能到多深。
//
// 默认（JS_DEFAULT_STACK_SIZE = 1MB）约 1100 层就抛 RangeError；Node 同深度
// 可达上万层。二分最大深度，便于比较不同 QZ_JS_STACK_SIZE 的构建：
//
//   build/qzjs examples/node-compat/stack-depth-probe.js
//   node      examples/node-compat/stack-depth-probe.js
//
// 栈预算放大不预留额外内存：qzjs 的线程栈由 libuv 按 RLIMIT_STACK 预留
// （Linux 常见 8MB），JS 预算只是引擎的检查上限；RSS 只在真正递归更深时增长。

function recurse(n) {
    return n <= 0 ? 0 : 1 + recurse(n - 1);
}

// 单点复现：1200 层。
try {
    recurse(1200);
    console.log("r(1200): ok");
} catch (e) {
    console.log("r(1200): " + e.name + ": " + e.message);
}

// 二分最大深度：每次探测用 try/catch，溢出异常可捕获。
let lo = 1;
let hi = 1 << 20;
while (lo < hi) {
    const mid = (lo + hi + 1) >> 1;
    let ok = true;
    try {
        recurse(mid);
    } catch (e) {
        ok = false;
    }
    if (ok) lo = mid;
    else hi = mid - 1;
}
console.log("max recursion depth: " + lo);
