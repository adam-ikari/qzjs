// Differential audit corpus (batch 45): the "class key" of class static fields and the receiver semantics of `this` inside static methods.
// Silent wrong values fixed this round:
//   1) The in-module (C tier) static field table keys by clsId, but static initialization wrote with the class-name strId ->
//      `this.x` (looked up by clsId in static_get_dyn) silently read 0 when strId(class name) != clsId.
//      Both tiers now go through _staticClassKey (clsId in the C tier / class-name strId in the standalone tier).
//   2) The receiver of this.x inside static methods/accessors is the runtime class (when B inherits A.m, this = B):
//      writing this.x used to land on the defining class A (both A and B wrong) -> static_set_dyn was added to write the receiver's own statics;
//      in the C tier static_get_dyn did not walk the parent chain -> a derived class silently read 0 for a parent static field.
//   3) The direct-call path for static getters/setters used to pass undefined as self (writes to this.x inside the setter had no effect);
//      and only the receiver's own statics were initialized -> parent-chain fields stayed uninitialized (undefined). self = receiver class now,
//      with the guard covering the whole parent chain (_emitStaticsChainGuard).
//   4) this.#n (a private static inside a static method) used to read the instance field slot -> silent undefined; it now goes through
//      static_get_dyn(#defining class#name).
// Static fields/static blocks of class expressions: the static table is shared by class name and initialized only once, but a class expression is evaluated every time
// and a nested class should have independent static state each time its definition point is entered -> previously they silently bled together or missed initial values;
// only module-top-level `const/let C = class {...}` (evaluated once, stable class name) is supported now; everything else is loud at compile time.
module.exports = [
  { name: "static-plain-this-after-preceding-class", fn: "run", ts: `
class B { static y = 1; }
class A { static x = 5; static getX() { return this.x; } }
export function run() { return A.getX() + B.y; }`, args: [] },
  { name: "static-getter-plain-this", fn: "run", ts: `
class A { static x = 5; static get g() { return this.x + 1; } }
export function run() { return A.g; }`, args: [] },
  { name: "static-plain-this-write-read", fn: "run", ts: `
class A { static x = 5; static setX(v: number) { this.x = v; } static getX() { return this.x; } }
export function run() { A.setX(9); return A.getX() + ":" + A.x; }`, args: [] },
  { name: "static-inherited-field-via-this", fn: "run", ts: `
class A { static x = 5; static getX() { return this.x; } }
class B extends A {}
export function run() { return B.getX(); }`, args: [] },
  { name: "static-this-write-derived-own", fn: "run", ts: `
class A { static x = 1; static setX(v: number) { this.x = v; } }
class B extends A {}
export function run() { B.setX(9); return A.x + ":" + B.x; }`, args: [] },
  { name: "static-this-compound-derived", fn: "run", ts: `
class A { static x = 2; static add(v: number) { this.x += v; } }
class B extends A {}
export function run() { B.add(5); return A.x + ":" + B.x; }`, args: [] },
  { name: "static-this-inc-derived", fn: "run", ts: `
class A { static x = 2; static bump() { this.x++; ++this.x; return this.x; } }
class B extends A {}
export function run() { const r = B.bump(); return A.x + ":" + B.x + ":" + r; }`, args: [] },
  { name: "static-inherited-getter", fn: "run", ts: `
class A { static x = 5; static get g() { return this.x + 1; } }
class B extends A {}
export function run() { return B.g; }`, args: [] },
  { name: "static-inherited-setter-this-write", fn: "run", ts: `
class A { static x = 0; static set g(v: number) { this.x = v + 1; } static get g() { return this.x; } }
class B extends A {}
export function run() { (B as any).g = 4; return A.x + ":" + B.x + ":" + (B as any).g; }`, args: [] },
  { name: "private-static-class-read", fn: "run", ts: `
class A { static #n = 5; static sum() { return A.#n; } }
export function run() { return A.sum(); }`, args: [] },
  { name: "private-static-this-read", fn: "run", ts: `
class A { static #n = 5; static get() { return this.#n; } }
export function run() { return A.get(); }`, args: [] },
  { name: "private-static-this-write-read", fn: "run", ts: `
class A { static #n = 5; static set(v: number) { this.#n = v; } static get() { return this.#n; } }
export function run() { A.set(9); return A.get(); }`, args: [] },
  { name: "private-static-second-class", fn: "run", ts: `
class B { static y = 1; }
class A { static #n = 5; static sum() { return A.#n + B.y; } }
export function run() { return A.sum(); }`, args: [] },
  { name: "static-inc-dec-fields", fn: "run", ts: `
class A { static x = 1; static y = 10; }
export function run() { A.x++; ++A.y; A.x--; return A.x + ":" + A.y; }`, args: [] },
  { name: "top-alias-class-expr-static", fn: "run", ts: `
const C = class { static x = 5; static m() { return this.x + 1; } static get g() { return this.x + 2; } };
export const D = class { static x = 6; };
let E = class { static x = 7; };
export function run() { C.x = 10; E.x += 1; return C.m() + ":" + C.g + ":" + D.x + ":" + E.x; }`, args: [] },
  { name: "top-named-class-expr-static", fn: "run", ts: `
const C = class Inner { static x = 5; static m() { return this.x; } };
export function run() { return C.x + ":" + C.m(); }`, args: [] },
  { name: "factory-class-static-field", fn: "run", ts: `
function mk() { return class { static x = 5; }; }
const C = mk();
export function run() { return (C as any).x; }`, args: [] },
  { name: "factory-class-static-block", fn: "run", ts: `
function mk() { return class { static y: any; static { this.y = 9; } }; }
const C = mk();
export function run() { return (C as any).y; }`, args: [] },
  { name: "factory-class-static-method-this", fn: "run", ts: `
function mk() { return class { static x = 5; static m() { return this.x; } }; }
const C = mk();
export function run() { return (C as any).m(); }`, args: [] },
  { name: "alias-in-fn-static", fn: "run", ts: `
function mk() { const K = class { static x = 5; }; return K.x; }
export function run() { return mk(); }`, args: [] },
  { name: "nested-class-static-field-loud", fn: "run", ts: `
function mk() { class K { static x = 5; } return new K() && K.x; }
export function run() { return mk(); }`, args: [] },
  { name: "nested-class-static-block-loud", fn: "run", ts: `
function mk() { class K { static x: any; static { this.x = 5; } } return K.x; }
export function run() { return mk(); }`, args: [] },
  { name: "object-prop-class-static", fn: "run", ts: `
const o: any = { C: class { static x = 5; } };
export function run() { return o.C.x; }`, args: [] },
];
