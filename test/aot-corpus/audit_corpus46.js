// Differential audit corpus (batch 46): when the callee reads `arguments`, the call site evaluates its arguments **only once**.
// Silent wrong value fixed this round: after emitting the 4 value slots, the direct-call site for a top-level function re-emitted the same argument nodes once more
// as the full arguments array (`createArrayLiteralExpression(e.arguments)`) => arguments with side effects ran twice
// (bump ran twice in `f(bump())`). The class method provider already builds the array first and then reads slots back from it,
// and this batch applies the same shape to top-level functions (including a trailing rest parameter: the rest part is sliced out of the array into a **new array**,
// a different handle from arguments -- in JS they are two array objects as well).
// Addendum (2026-11-08): spread-argument calls now write __args too (the full array is already at hand), and function entries got
// "clear on consume + 0 sentinel trap" -- previously a call without a provider would read the leftover array of the previous callee
// (`f(9); f(...[1,2])` gave 1 instead of 2, a silent wrong value). A direct host call of an exported entry is a no-provider shape
// and is now registered as loud. Non-rest spreads now unpack by the parameter list and call directly (qz.call_named cannot find the produced function
// in the in-module tier -> silent 0); a num callee with missing arguments traps at runtime; spreads to static methods were switched to direct calls as well.
module.exports = [
  { name: "fn-args-eval-once", fn: "run", ts: `
let n = 0;
function bump() { n++; return 5; }
function f(x: number, y: number) { return arguments.length + ":" + x + ":" + y; }
export function run() { const v = f(bump(), 2); return v + "/n=" + n; }`, args: [] },
  { name: "fn-args-eval-once-nested", fn: "run", ts: `
let log = "";
function s(x: string) { log += x; return x; }
function g(a: string, b: string) { return String(arguments.length) + a + b; }
export function run() { const v = g(s("p"), s("q")); return v + "|" + log; }`, args: [] },
  { name: "fn-args-eval-once-assign-arg", fn: "run", ts: `
function f(a: number, b: number) { return arguments.length + ":" + a + ":" + b; }
export function run() { let t = 0; const v = f(t = 1, t + 1); return v + "/t=" + t; }`, args: [] },
  { name: "fn-args-rest-tail", fn: "run", ts: `
let n = 0;
function bump() { n++; return 5; }
function f(a: number, ...r: number[]) { return arguments.length + ":" + a + ":" + r.join(",") + ":" + (arguments === r as any); }
export function run() { const v = f(bump(), 6, 7); return v + "/n=" + n; }`, args: [] },
  { name: "fn-args-rest-empty", fn: "run", ts: `
let n = 0;
function bump() { n++; return 5; }
function f(a: number, ...r: number[]) { return arguments.length + ":" + a + "/" + r.length; }
export function run() { const v = f(bump()); return v + "/n=" + n; }`, args: [] },
  { name: "fn-args-beyond-formals-eval-once", fn: "run", ts: `
let n = 0;
function bump(k: number) { n += k; return k; }
function f(a: number) { return arguments.length + ":" + String(arguments[1]) + ":" + a; }
export function run() { const v = f(bump(1), bump(10)); return v + "/n=" + n; }`, args: [] },
  { name: "fn-args-unchanged-without-arguments", fn: "run", ts: `
let n = 0;
function bump() { n++; return 5; }
function f(a: number) { return a * 2; }
export function run() { return f(bump()) + "/n=" + n; }`, args: [] },
  // Spread arguments: the full array is arguments, so the call site writes __args directly (no longer falling into the no-provider path).
  { name: "fn-args-spread", fn: "run", ts: `
function f(a: number) { return arguments.length + ":" + String(arguments[1]) + ":" + a; }
export function run() { const first = f(...[1, 2]); const second = f(9); return first + ":" + second; }`, args: [] },
  // Leftover shape: a direct call (writing __args) followed by a spread call. Before the fix the spread call read the previous [9] -> "1:1" (silent wrong value).
  { name: "fn-args-spread-stale-order", fn: "run", ts: `
function f(a: number) { return arguments.length + ":" + String(arguments[1]) + ":" + a; }
export function run() { const second = f(9); const first = f(...[1, 2]); return first + ":" + second; }`, args: [] },
  { name: "fn-args-spread-rest", fn: "run", ts: `
function f(a: number, ...r: number[]) { return arguments.length + ":" + a + ":" + r.join(","); }
export function run() { return f(...[1, 2, 3]); }`, args: [] },
  // No static direct-call site (host calls the exported function directly) -> the entry sentinel is loud and never reads leftovers silently.
  { name: "fn-args-host-direct", fn: "run", ts: `
export function run() { return arguments.length; }`, args: [] },
  // Spread arguments to a num callee (f64 ABI): the caller is tagged -> slots are read back from the array and reinterpreted bitwise.
  { name: "fn-spread-num", fn: "run", ts: `
function f(a: number, b: number) { return a * 10 + b; }
export function run() { return f(...[1, 2]); }`, args: [] },
  // Missing arguments: the f64 ABI cannot represent undefined (rejected at compile time on the non-spread path; here it traps at runtime instead of silently giving 0/NaN).
  { name: "fn-spread-num-missing", fn: "run", ts: `
function f(a: number, b: number) { return a * 10 + b; }
export function run() { return f(...[1]); }`, args: [] },
  { name: "fn-spread-num-extra", fn: "run", ts: `
function f(a: number, b: number) { return a * 10 + b; }
export function run() { return f(...[1, 2, 3]); }`, args: [] },
  // Spread to a static method: self is emitted separately, slots are read back from the same array, then the direct call (the rest part is sliced into a new array).
  { name: "static-method-spread", fn: "run", ts: `
class S { static m(a: number, b: number) { return a * 100 + b; } }
export function run() { return S.m(...[3, 4]); }`, args: [] },
  { name: "static-method-rest-spread", fn: "run", ts: `
class S { static m(a: number, ...r: number[]) { return a * 1000 + r.length * 10 + r[0]; } }
export function run() { return S.m(...[3, 4, 5]); }`, args: [] },
  // After a direct call you must check __err: a callee that throws sets __err and returns normally, so a call site that skips the check continues with a wrong value
  // (before the fix: the exception escaped the whole try/catch, AOT threw boom while V8 returned 2).
  { name: "fn-spread-throw", fn: "run", ts: `
function f(a: number) { if (a > 1) throw new Error("boom"); return a; }
export function run() { let n = 0; try { f(...[2]); n = 1; } catch (e) { n = 2; } return n; }`, args: [] },
  { name: "static-spread-throw", fn: "run", ts: `
class S { static m(a: number) { if (a > 1) throw new Error("boom"); return a; } }
export function run() { let n = 0; try { S.m(...[2]); n = 1; } catch (e) { n = 2; } return n; }`, args: [] },
];
