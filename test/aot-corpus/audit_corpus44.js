// Differential audit corpus (batch 44): converging on P4 semantic corners -- try/finally control flow, `arguments` inheritance,
// method parameter defaults, super data property semantics, capture and dynamic access of factory class statics.
// Silent wrong values fixed this round:
//   1) A nested arrow reading `arguments` used to report undefined -- the inner function now seeds the full arguments array into env
//      (function expressions have their own arguments; arrows inherit the outer function's).
//   2) When synthesizing closures for object-literal methods/accessors/function expressions only parameter names were kept -> defaults/destructuring/rest were lost;
//      the original ParameterDeclaration nodes are now reused.
//   3) `super.v` (a parent data field) used to read the field value -- in JS semantics data properties live only on the instance, and a prototype-chain read yields
//      undefined; a parent method used as a value cannot be materialized -> loud.
//   4) Static methods/getters/setters capturing factory locals: self is a class value, so env lookup now uses class_env_get_static
//      (host dynamic class values go through ctor.__qzClsId; in the C tier the low 32 bits of a class value are the clsId). The host tier also installs static accessors
//      on the class object, supporting the dynamic read `const C = mk(); C.g`.
// Static members of dynamic class values are implemented in the in-module tier (lookup by clsId in classMeta + g_statics: static methods/
// static getters/setters/static field read-write/field delete); the remaining primitives that "treat the receiver as an ordinary object"
// (indexed keys, k in C, String(C), Object.* reflection) would materialize a class value and read garbage using the clsId as a memory base
// -> always loud (qz_dyncls_loud / qz_clsval_loud), see the cross_tier probe dynwork.ts.
module.exports = [
  { name: "finally-break-loop", fn: "run", ts: `
export function run() { let log = ""; for (let i = 0; i < 5; i++) { try { if (i === 2) break; log += i; } finally { log += "f" + i; } } return log; }`, args: [] },
  { name: "finally-continue-loop", fn: "run", ts: `
export function run() { let log = ""; for (let i = 0; i < 4; i++) { try { if (i % 2 === 0) continue; log += "b" + i; } finally { log += "f" + i; } } return log; }`, args: [] },
  { name: "finally-labeled-break", fn: "run", ts: `
export function run() { let log = ""; outer: for (let i = 0; i < 3; i++) { for (let j = 0; j < 3; j++) { try { if (i === 1 && j === 1) break outer; log += i + "" + j; } finally { log += "x"; } } } return log; }`, args: [] },
  { name: "finally-labeled-continue", fn: "run", ts: `
export function run() { let log = ""; outer: for (let i = 0; i < 3; i++) { for (let j = 0; j < 3; j++) { try { if (j === 1) continue outer; log += i + "" + j; } finally { log += "y"; } } } return log; }`, args: [] },
  { name: "finally-labeled-continue-single", fn: "run", ts: `
export function run() { let log = ""; outer: for (let i = 0; i < 3; i++) { try { if (i === 1) continue outer; log += "a"; } finally { log += "f"; } } return log; }`, args: [] },
  { name: "finally-continue-while", fn: "run", ts: `
export function run() { let i = 0, log = ""; while (i < 4) { i++; try { if (i === 2) continue; log += i; } finally { log += "w"; } } return log; }`, args: [] },
  { name: "finally-return-override-log", fn: "run", ts: `
export function run() { let log = ""; function f() { try { return "r"; } finally { log += "fin"; } } const v = f(); return v + log; }`, args: [] },
  { name: "finally-return-then-throw", fn: "run", ts: `
export function run() { function f() { try { return 1; } finally { throw "x"; } } try { f(); return "no"; } catch (e) { return "caught:" + e; } }`, args: [] },
  { name: "arguments-in-closure", fn: "run", ts: `
export function run() { function f(a: number, b: number) { const g = () => arguments[0] + arguments[1]; return g(); } return f(2, 3); }`, args: [] },
  { name: "arguments-nested-arrow", fn: "run", ts: `
export function run() { function f(a: number, b: number) { const g = () => () => arguments[0] * arguments[1]; return g()(); } return f(2, 3); }`, args: [] },
  { name: "arguments-arrow-in-fn-expr", fn: "run", ts: `
export function run() { const f = function (a: number, b: number) { const g = () => arguments.length; return g(); }; return f(4, 5, 6); }`, args: [] },
  { name: "method-param-default-this", fn: "run", ts: `
class C { v: number = 5; m(x: number = this.v) { return x; } }
export function run() { const c: any = new C(); return c.m() + c.m(2); }`, args: [] },
  { name: "object-method-param-default-this", fn: "run", ts: `
export function run() { const o: any = { v: 3, m(x: number = this.v) { return x; } }; return o.m(); }`, args: [] },
  { name: "object-method-default-destructure", fn: "run", ts: `
export function run() { const o: any = { v: 3, m({ a, b = this.v }: any) { return a + b; } }; return o.m({ a: 1 }); }`, args: [] },
  { name: "object-method-rest-param", fn: "run", ts: `
export function run() { const o: any = { m(a: number, ...rest: number[]) { return a + rest.length + rest[0]; } }; return o.m(1, 2, 3); }`, args: [] },
  { name: "fn-expr-default-param-capture", fn: "run", ts: `
export function run() { const base = 9; const f = function (x: number = base) { return x; }; return f(); }`, args: [] },
  { name: "class-expr-method-default-capture", fn: "run", ts: `
function mk(n: number) { return class { m(x: number = n) { return x; } }; }
const C = mk(6);
export function run() { const c: any = new C(); return c.m(); }`, args: [] },
  { name: "super-prop-field-init", fn: "run", ts: `
class A { v: number = 7; }
class B extends A { w: number = super.v; }
export function run() { const b: any = new B(); return b.w; }`, args: [] },
  { name: "super-prop-data-in-method", fn: "run", ts: `
class A { v: number = 7; }
class B extends A { m() { return super.v === undefined ? "u" : "d"; } }
export function run() { const b: any = new B(); return b.m(); }`, args: [] },
  { name: "super-prop-unset-in-method", fn: "run", ts: `
class A { }
class B extends A { m() { return String(super.nope); } }
export function run() { const b: any = new B(); return b.m(); }`, args: [] },
  { name: "super-getter-in-method", fn: "run", ts: `
class A { get g() { return 4; } }
class B extends A { m() { return super.g + 1; } }
export function run() { const b: any = new B(); return b.m(); }`, args: [] },
  { name: "class-expr-extends-captured-base", fn: "run", ts: `
function mk(B: any, extra: number) { return class extends B { m() { return super.m() + extra; } }; }
class A { m() { return 10; } }
const C = mk(A, 5);
export function run() { const c: any = new C(); return c.m(); }`, args: [] },
  { name: "static-method-factory-capture", fn: "run", ts: `
function mk(n: number) { return class { static sm() { return n + 1; } }; }
const C = mk(7);
export function run() { return C.sm(); }`, args: [] },
  { name: "static-getter-factory-capture", fn: "run", ts: `
function mk(n: number) { return class { static get g() { return n; } }; }
const C = mk(9);
export function run() { return C.g; }`, args: [] },
  { name: "static-setter-factory-capture", fn: "run", ts: `
function mk(n: number) { return class { static get g() { return stash; } static set g(v: number) { stash = v + n; } }; }
let stash = 0;
const C = mk(100);
export function run() { (C as any).g = 5; return (C as any).g; }`, args: [] },
  { name: "static-method-this-factory", fn: "run", ts: `
function mk(n: number) { return class { static f() { return n + 1; } static g() { return (this as any).f() + 1; } }; }
const C = mk(7);
export function run() { return (C as any).g(); }`, args: [] },
  { name: "class-expr-instanceof-clones", fn: "run", ts: `
function mk() { return class {}; }
const A = mk(); const B = mk();
export function run() { const a: any = new A(); return (a instanceof A) + ":" + (a instanceof B); }`, args: [] },
  { name: "class-expr-getset-shared-cell", fn: "run", ts: `
function mk() { let v = 0; return class { get x() { return v; } set x(n: number) { v = n; } }; }
const C = mk();
export function run() { const c: any = new C(); const d: any = new C(); c.x = 5; d.x = 9; return c.x + ":" + d.x; }`, args: [] },
  { name: "class-expr-from-method-capture", fn: "run", ts: `
class Outer { v: number = 2; make(n: number) { return class { m() { return n; } }; } }
export function run() { const o: any = new Outer(); const C = o.make(8); return new C().m(); }`, args: [] },
  { name: "defineproperty-accessor-capture", fn: "run", ts: `
export function run() { const base = 10; const o: any = {}; Object.defineProperty(o, "v", { get: () => base }); return o.v; }`, args: [] },
  { name: "object-getter-shared-cell", fn: "run", ts: `
function mk() { let v = 1; return { get x() { return v; }, set x(n: number) { v = n; } }; }
const o: any = mk();
export function run() { o.x = 4; return o.x; }`, args: [] },
  { name: "destructure-sibling-default", fn: "run", ts: `
export function run() { const o: any = { a: 2 }; const { a, b = a * 3 } = o; return a + b; }`, args: [] },
  { name: "builtin-subclass-array", fn: "run", ts: `
class L extends Array<number> { sum() { let s = 0; for (let i = 0; i < this.length; i++) s += this[i]; return s; } }
export function run() { const l: any = new L(); l.push(1); l.push(2); return l.sum() + ":" + l.length + ":" + (l instanceof L); }`, args: [] },
  { name: "builtin-subclass-map", fn: "run", ts: `
class M extends Map<string, number> { get2(k: string) { return this.get(k); } }
export function run() { const m: any = new M(); m.set("a", 1); return m.get2("a") + ":" + (m instanceof Map); }`, args: [] },
  { name: "class-expr-computed-method-capture", fn: "run", ts: `
function mk(name: string, n: number) { return class { [name]() { return n; } }; }
const C = mk("go", 4);
export function run() { const c: any = new C(); return c.go(); }`, args: [] },
  { name: "closure-in-static-block-loud", fn: "run", ts: `
function mk(n: number) { return class { static { const f = () => n; } }; }
const C = mk(3);
export function run() { new C(); return 1; }`, args: [] },
  { name: "super-method-as-value", fn: "run", ts: `
class A { m() { return 1; } }
class B extends A { f() { const g = super.m; return typeof g; } }
export function run() { const b: any = new B(); return b.f(); }`, args: [] },
  { name: "dynamic-parent-super-read", fn: "run", ts: `
function mk(B: any) { return class extends B { m() { return super.v; } }; }
class A { v: number = 7; }
const C = mk(A);
export function run() { const c: any = new C(); return c.m(); }`, args: [] },
  { name: "dynamic-parent-super-assign", fn: "run", ts: `
function mk(B: any) { return class extends B { m() { super.v = 2; return 1; } }; }
class A { v: number = 7; }
const C = mk(A);
export function run() { const c: any = new C(); return c.m(); }`, args: [] },
  { name: "class-method-arguments", fn: "run", ts: `
class C { m(a: number) { return arguments[0]; } }
export function run() { return new C().m(3); }`, args: [] },
  // -- arguments inside class methods/static methods (implemented this round) -------------------
  // Channel: the call site builds the "full arguments" array once, evaluates it, and writes __args; the callee entry reads it into a local and clears it as it is consumed;
  // value slots are read back from the array (out of range -> undefined). Class bodies are always strict mode -> arguments is unmapped, so an array carrier is equivalent.
  { name: "class-args-length", fn: "run", ts: `
class C { m(a: number, b?: number) { return arguments.length; } }
export function run() { const c = new C(); return c.m(1, 2) + "/" + c.m(1) + "/" + c.m(); }`, args: [] },
  { name: "class-args-beyond-formals", fn: "run", ts: `
class C { m(a: number) { return String(arguments[1]) + "/" + arguments.length; } }
export function run() { return new C().m(7, 8, 9); }`, args: [] },
  { name: "class-args-more-than-four", fn: "run", ts: `
class C { m(a: number) { return arguments.length + ":" + String(arguments[4]); } }
export function run() { return new C().m(1, 2, 3, 4, 5); }`, args: [] },
  { name: "class-args-forof", fn: "run", ts: `
class C { m() { let s = ""; for (const x of arguments) s += String(x); return s; } }
export function run() { return new C().m("a", "b", "c"); }`, args: [] },
  { name: "class-args-eval-once", fn: "run", ts: `
let n = 0;
function bump() { n++; return 5; }
class C { m(x: number) { return arguments[0] + ":" + arguments.length; } }
export function run() { const v = new C().m(bump()); return v + "/n=" + n; }`, args: [] },
  { name: "class-args-default-excluded", fn: "run", ts: `
class C { m(a: number = 1) { return arguments.length + ":" + a; } }
export function run() { const c = new C(); return c.m() + "/" + c.m(4); }`, args: [] },
  { name: "class-args-destructure-formal", fn: "run", ts: `
class C { m({ p }: { p: number }) { return arguments.length + ":" + p + ":" + String((arguments[0] as any).p); } }
export function run() { return new C().m({ p: 6 }); }`, args: [] },
  { name: "static-method-arguments", fn: "run", ts: `
class C { static m(a: number) { return arguments.length + ":" + String(arguments[1]); } }
export function run() { return C.m(1, 2); }`, args: [] },
  { name: "class-args-inherited-owner", fn: "run", ts: `
class A { m(a: number) { return arguments.length + ":" + arguments[0]; } }
class B extends A { }
export function run() { const b = new B(); return b.m(9); }`, args: [] },
  { name: "class-args-via-this-direct", fn: "run", ts: `
class A { m(a: number): number { return this.n(a); } n(x: number): number { return arguments.length + x; } }
export function run() { return new A().m(2); }`, args: [] },
  { name: "class-args-arrow-capture", fn: "run", ts: `
class C { m(a: number) { const f = () => String(arguments[0]) + "/" + arguments.length; return f(); } }
export function run() { return new C().m(3, 4); }`, args: [] },
  // Known narrow gap (loud at compile time): dispatch shapes where the callee class method cannot get the argument count + constructors/accessors have no provider.
  { name: "class-args-dyn-dispatch", fn: "run", ts: `
class C { m(a: number) { return arguments[0]; } }
function h(o: any) { return o.m(3); }
export function run() { return h(new C()); }`, args: [] },
  { name: "class-args-extracted-value", fn: "run", ts: `
class C { m(a: number) { return arguments[0]; } }
export function run() { const c: any = new C(); const g = c.m; return g(3); }`, args: [] },
  { name: "class-args-spread-call", fn: "run", ts: `
class C { m(a: number) { return arguments[0]; } }
export function run() { const c = new C(); const r = [3]; return c.m(...r); }`, args: [] },
  { name: "class-args-void-method", fn: "run", ts: `
class C { k = 0; m(a: number): void { this.k = arguments.length; } }
export function run() { const c = new C(); c.m(1); return c.k; }`, args: [] },
  { name: "class-args-rest-formal", fn: "run", ts: `
class C { m(a: number, ...r: number[]) { return arguments.length; } }
export function run() { return new C().m(1, 2); }`, args: [] },
  { name: "class-args-many-formals", fn: "run", ts: `
class C { m(a: number, b: number, c: number, d: number, e: number) { return arguments.length; } }
export function run() { return new C().m(1, 2, 3, 4, 5); }`, args: [] },
  { name: "class-args-ctor", fn: "run", ts: `
class C { k: number; constructor(a: number) { this.k = arguments.length; } }
export function run() { return new C(1).k; }`, args: [] },
  { name: "class-args-getter", fn: "run", ts: `
class C { get p() { return arguments.length; } }
export function run() { const c = new C(); return (c as any).p; }`, args: [] },
  { name: "static-getter-factory-capture-alias", fn: "run", ts: `
function mk(n: number) { const K = class { static get g() { return n; } }; return K; }
const C = mk(9);
export function run() { return C.g; }`, args: [] },
  { name: "cls-expr-method-capture-modlocal", fn: "f", ts: `export function f(): any { let lab = "L"; const K: any = class { m(): any { return lab; } }; return new K().m(); }`, args: [] },
  { name: "cls-expr-getter-capture-modlocal", fn: "g", ts: `export function g(): any { let lab = "G"; const K: any = class { get label(): any { return lab; } }; return new K().label; }`, args: [] },
  // Host-carried builtins (both tiers agree): constructor names construct even on an ordinary call; instances are host objects;
  // instanceof goes through Symbol.hasInstance + the prototype chain (the old C implementation called the symbol as a function -> always false).
  { name: "host-map-ops", fn: "run", ts: `
export function run(): any { const m = new Map(); m.set("a", 1); m.set("b", 2); return m.get("a") + ":" + m.size + ":" + (m instanceof Map); }`, args: [] },
  { name: "host-set-iter", fn: "run", ts: `
export function run(): any { const s = new Set([1, 2, 2]); let n = 0; for (const x of s) n += x; return n + ":" + s.has(3); }`, args: [] },
  { name: "host-date", fn: "run", ts: `
export function run(): any { const d = new Date(0); d.setUTCFullYear(2000); return d.getUTCFullYear() + ":" + (d instanceof Date); }`, args: [] },
  { name: "host-regexp", fn: "run", ts: `
export function run(): any { const r = new RegExp("a+"); return r.test("baaa") + ":" + r.source; }`, args: [] },
  { name: "host-ctor-plain-call", fn: "run", ts: `
export function run(): any { const m: any = Map(); return m.size + ":" + (m instanceof Map); }`, args: [] },
  { name: "host-error-catch-instanceof", fn: "run", ts: `
export function run(): any { try { JSON.parse("{"); return "no-throw"; } catch (e) { return "caught:" + (e instanceof SyntaxError) + ":" + (e instanceof Error) + ":" + e.name; } }`, args: [] },
  // require-object-constructor: Map/Set/WeakMap/WeakSet/Proxy have no [[Call]] -> an ordinary call always
  // raises a catchable TypeError; the new form goes through builtin_fn + new_dynamic (construct and call are distinguishable in the ABI).
  { name: "host-ctor-plain-call-args", fn: "run", ts: `
export function run(): any { const m: any = Map([["a", 1]]); return m.size; }`, args: [] },
  { name: "host-ctor-plain-caught", fn: "run", ts: `
export function run(): any { try { const s: any = Set(); return "no-throw:" + s; } catch (e: any) { return "caught:" + (e instanceof TypeError) + ":" + e.message; } }`, args: [] },
  { name: "host-ctor-alias-plain", fn: "run", ts: `
export function run(): any { const C: any = Map; return C(); }`, args: [] },
  // An unused argument slot is an undefined handle and must count as "not provided": new Date() != new Date(undefined).
  { name: "host-date-noarg", fn: "run", ts: `
export function run(): any { const d: any = new Date(); return Number.isNaN(d.getTime()) + ":" + (d instanceof Date); }`, args: [] },
  { name: "host-array-noarg", fn: "run", ts: `
export function run(): any { const a: any = new Array(); return a.length + ":" + Array.isArray(a); }`, args: [] },
  // Known deviation (both tiers agree): an explicit undefined argument and an omitted argument are indistinguishable in the 4-slot ABI,
  // so new Array(undefined) has length 0 (real JS gives 1). Recorded so the two tiers do not diverge again.
  { name: "host-array-undef-slot", fn: "run", ts: `
export function run(): any { const a: any = new Array(undefined); return a.length; }`, args: [] },
  { name: "host-new-spread-empty", fn: "run", ts: `
export function run(): any { const xs: any = []; const d: any = new Date(...xs); return Number.isNaN(d.getTime()) + ":" + (d instanceof Date); }`, args: [] },
  // Ordinary calls follow each builtin's own [[Call]]: Date(x) produces a string (per spec), and [[Call]] for Error/RegExp is equivalent to construct.
  { name: "host-date-plain-call", fn: "run", ts: `
export function run(): any { const s: any = Date(0); return typeof s + ":" + (s instanceof Date); }`, args: [] },
  { name: "host-error-plain-call", fn: "run", ts: `
export function run(): any { const e: any = Error("m"); return typeof e.message + ":" + (e instanceof Error) + ":" + String(e).slice(0, 8); }`, args: [] },
  { name: "host-regexp-plain-call", fn: "run", ts: `
export function run(): any { const r: any = RegExp("a+"); return r.test("baaa") + ":" + (r instanceof RegExp) + ":" + r.source; }`, args: [] },
];
