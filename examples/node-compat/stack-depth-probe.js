// Minimal reproduction / measurement: how deep plain recursion can go in the JS stack.
//
// With the default (JS_DEFAULT_STACK_SIZE = 1MB) a RangeError is thrown after
// about 1100 frames; Node can reach tens of thousands at the same depth.
// Binary-search the max depth to compare builds with different QZ_JS_STACK_SIZE:
//
//   build/qzjs examples/node-compat/stack-depth-probe.js
//   node      examples/node-compat/stack-depth-probe.js
//
// A larger stack budget does not reserve extra memory: qzjs's thread stack is
// reserved by libuv according to RLIMIT_STACK (commonly 8MB on Linux), and the
// JS budget is only the engine's check limit; RSS grows only when recursion
// actually goes deeper.

function recurse(n) {
    return n <= 0 ? 0 : 1 + recurse(n - 1);
}

// Single-point reproduction: 1200 frames.
try {
    recurse(1200);
    console.log("r(1200): ok");
} catch (e) {
    console.log("r(1200): " + e.name + ": " + e.message);
}

// Binary-search the max depth: each probe uses try/catch, so the overflow exception is catchable.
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
