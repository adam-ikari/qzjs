// Differential audit corpus (batch 43): the **scope boundaries** of class/object-literal methods and the class capture env.
// Fixes two silent wrong values:
//   1) `_collectLocals` used to descend into class bodies and object-literal method bodies -- a same-named `let n` inside a method was treated as a local of the outer
//      function, and the later varMap write overwrote the parameter slot (in the factory class `m(){ let n = 5 } o2(){ return n }`
//      `o2` read 0 instead of the factory parameter 7; object-literal methods/accessors had the same bug).
//   2) `_capturesOf` used to capture interface/type parameter names from type annotations as runtime free variables.
// The same batch turned the "outer locals unreadable after a class is hoisted" shape from silent undefined into loud (see unsupported).
module.exports = [
  { name: "factory-method-capture", fn: "run", ts: `function mk(n: number) { return class { m() { return n; } }; }
const C = mk(7);
export function run() { return new C().m(); }`, args: [] },
  { name: "factory-instances-independent", fn: "run", ts: `function mk(n: number) { return class { m() { return n; } }; }
const A = mk(1); const B = mk(2);
export function run() { return new A().m() * 10 + new B().m(); }`, args: [] },
  { name: "factory-field-capture", fn: "run", ts: `function mk(n: number) { return class { x: any = n; }; }
const C = mk(7);
export function run() { return new C().x; }`, args: [] },
  { name: "factory-field-plus-closure", fn: "run", ts: `function mk(n: number) { return class { x: any = n; m(p: number) { const f = () => p; return this.x + f(); } }; }
const C = mk(10);
export function run() { return new C().m(3); }`, args: [] },
  { name: "factory-mixed-closure-and-outer", fn: "run", ts: `function mk(n: number) { return class { m(p: number) { const f = () => p; return n + f(); } }; }
const C = mk(10);
export function run() { return new C().m(3); }`, args: [] },
  { name: "factory-shadow-local-read-outer", fn: "run", ts: `function mk(n: number) { return class { m() { let n = 5; n = n + 1; return n; } get o() { return n; } }; }
const C = mk(7);
export function run() { const c = new C(); return String(c.m() * 100 + c.o); }`, args: [] },
  { name: "factory-shadow-param-read-outer", fn: "run", ts: `function mk(n: number) { return class { m(n: number) { return n + 1; } get o() { return n; } }; }
const C = mk(7);
export function run() { const c = new C(); return String(c.m(1) * 100 + c.o); }`, args: [] },
  { name: "factory-shadow-local-simple", fn: "run", ts: `function mk(n: number) { return class { m() { let n = 5; n = n + 1; return n; } o2() { return n; } }; }
const C = mk(7);
export function run() { const c = new C(); return String(c.m()) + "," + String(c.o2()); }`, args: [] },
  { name: "object-method-local-shadows-param", fn: "run", ts: `function mk(n: number) { const o = { m() { let n = 5; return n; } }; return o.m() + n; }
export function run() { return mk(7); }`, args: [] },
  { name: "object-getter-local-shadows-param", fn: "run", ts: `function mk(n: number) { const o = { get v() { let n = 2; return n; } }; return o.v + n; }
export function run() { return mk(7); }`, args: [] },
  { name: "type-annotation-in-lambda", fn: "run", ts: `interface Shape { a: number; }
export function run() { const mk = (x: number): number => { const p: Shape = { a: x }; return p.a; }; return mk(9); }`, args: [] },
  { name: "class-type-params", fn: "run", ts: `class Box<T> { v: T; constructor(v: T) { this.v = v; } get(): T { return this.v; } }
export function run() { const b: any = new Box(10); return b.get(); }`, args: [] },
  { name: "nested-class-reads-module-const", fn: "run", ts: `const base = 3;
function mk() { class K { m() { return base; } } return new K().m(); }
export function run() { return mk(); }`, args: [] },
  { name: "alias-class-reads-module-const", fn: "run", ts: `const base = 5;
function mk() { const C = class { m() { return base; } }; return new C().m(); }
export function run() { return mk(); }`, args: [] },
  { name: "nested-class-no-capture", fn: "run", ts: `function mk() { class K { m() { return 8; } } return new K().m(); }
export function run() { return mk(); }`, args: [] },
  { name: "nested-class-captures-outer-local", fn: "run", ts: `function mk(n: number) { class K { m() { return n; } } return new K().m(); }
export function run() { return mk(7); }`, args: [] },
  { name: "nested-class-field-captures-outer-local", fn: "run", ts: `function mk(n: number) { class K { x: any = n; } return new K().x; }
export function run() { return mk(7); }`, args: [] },
  { name: "alias-class-captures-outer-local", fn: "run", ts: `function mk(n: number) { const C = class { m() { return n; } }; return new C().m(); }
export function run() { return mk(7); }`, args: [] },
  { name: "factory-static-init-captures-outer", fn: "run", ts: `function mk(n: number) { return class { static x = n; }; }
const C = mk(7);
export function run() { return C.x; }`, args: [] },
  { name: "factory-static-block-captures-outer", fn: "run", ts: `function mk(n: number) { return class { static x: number; static { C2.x = n; } }; }
const C2 = mk(7);
export function run() { return C2.x; }`, args: [], unsupported: "class expression static block references a factory local (block execution point/TDZ uncontrollable; the field initializer form is supported)" },
];
