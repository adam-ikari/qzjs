module.exports = [
  { name: "cls-keys", fn: "f", ts: `class C1 { static a = 1; static b = 2; static sm() { return 3; } static get g() { return 4; } x = 5; }
export function f(): any {
  return [Object.keys(C1).join(","), Object.values(C1).join(","), Object.entries(C1).map((e: any) => e[0] + "=" + e[1]).join(","),
    Object.getOwnPropertyNames(C1).join(","), Reflect.ownKeys(C1).join(",")].join("|");
}` },
  { name: "cls-keys-inherit", fn: "f", ts: `class A2 { static a = 1; static get g() { return 2; } static m() { return 3; } }
class B2 extends A2 { static b = 4; }
export function f(): any {
  const k = "a";
  return [Object.keys(B2).join(","), B2[k], B2["b"], "a" in B2 ? 1 : 0, "m" in B2 ? 1 : 0,
    Object.entries({...B2}).map((e: any) => e[0] + "=" + e[1]).join(","),
    Object.entries(Object.assign({}, B2)).map((e: any) => e[0] + "=" + e[1]).join(",")].join("|");
}` },
  { name: "cls-index-write", fn: "f", ts: `class C3 { static a = 1; static b = 2; static get g() { return this.a + 10; } static m() { return 7; } }
export function f(): any {
  const k = "a";
  const before = [C3[k], C3.b, C3["g"], C3["m"]()].join(",");
  C3[k] = 9;
  C3["b"]++;
  const after = [C3.a, C3.b, C3.g].join(",");
  const del = delete C3[k];
  return [before, after, del ? 1 : 0, "a" in C3 ? 1 : 0, Object.keys(C3).join(",")].join("|");
}` },
  { name: "cls-gopd", fn: "f", ts: `class C4 { static a = 1; static m() { return 1; } static get g() { return 2; } static set g(v: any) {} }
export function f(): any {
  const d1 = Object.getOwnPropertyDescriptor(C4, "a");
  const d2 = Object.getOwnPropertyDescriptor(C4, "m");
  const d3 = Object.getOwnPropertyDescriptor(C4, "g");
  return [d1.value, d1.writable ? 1 : 0, d1.enumerable ? 1 : 0, d1.configurable ? 1 : 0,
    typeof d2.value, d2.enumerable ? 1 : 0, d2.configurable ? 1 : 0,
    typeof d3.get, typeof d3.set, d3.enumerable ? 1 : 0, d3.configurable ? 1 : 0,
    Object.getOwnPropertyDescriptor(C4, "nope") === undefined ? 1 : 0].join("|");
}` },
  { name: "cls-freeze", fn: "f", ts: `class C5 { static a = 1; }
export function f(): any {
  const r = Object.freeze(C5);
  let threw = 0;
  try { (C5 as any).a = 2; } catch (e) { threw = 1; }
  return [Object.isFrozen(C5) ? 1 : 0, Object.isSealed(C5) ? 1 : 0, Object.isExtensible(C5) ? 1 : 0, C5.a, threw].join("|");
}` },
  { name: "cls-assign", fn: "f", ts: `class C6 { static a = 1; static b = 2; }
export function f(): any {
  const t: any = { z: 0 };
  const r = Object.assign(t, C6);
  return [r === t ? 1 : 0, Object.keys(t).join(","), t.a, t.b, Object.getPrototypeOf(t) === Object.prototype ? 1 : 0].join("|");
}` },
  { name: "cls-inherit-getter", fn: "f", ts: `class A { static x = 5; static get val() { return (this as any).x; } static m() { return (this as any).x; } }
class B extends A { static x = 7; }
export function f(): any {
  return [B.val, B.m(), (A as any).val].join("|");
}` },
  { name: "cls-delete-parent", fn: "f", ts: `class A { static x = 1; static m() { return 11; } }
class B extends A { static x = 2; static m() { return 22; } }
export function f(): any {
  const d1 = delete (B as any).x;
  const d2 = delete (B as any).m;
  const k = "m";
  return [d1 ? 1 : 0, B.x, (B as any)[k](), Object.keys(B).join(","), Object.getOwnPropertyNames(B).join(",")].join("|");
}` },
  { name: "cls-symbols", fn: "f", ts: `class A { static sm() { return 1; } }
export function f(): any {
  (A as any)[Symbol.toStringTag] = "TT";
  const syms = Object.getOwnPropertySymbols(A);
  const has = syms.length === 1 && syms[0] === Symbol.toStringTag;
  const d = Object.getOwnPropertyDescriptor(A, Symbol.toStringTag);
  return [has ? 1 : 0, String((A as any)[Symbol.toStringTag]), d ? 1 : 0, d && d.enumerable ? 1 : 0, Object.keys(A).join(","), Reflect.ownKeys(A).filter((k: any) => typeof k === "symbol").length].join("|");
}` },
  { name: "cls-dynamic-call", fn: "f", ts: `class C { static a = 4; static add(x: number) { return x + 1; } }
export function f(): any {
  const k = "add";
  const f2: any = (C as any)[k];
  return [(C as any)[k](5), f2(3), f2 === (C as any).add ? 1 : 0].join("|");
}` },
  { name: "cls-inherent-desc", fn: "f", ts: `class C { static x = 1; }
export function f(): any {
  const ln = Object.getOwnPropertyDescriptor(C, "length");
  const nm = Object.getOwnPropertyDescriptor(C, "name");
  const pr = Object.getOwnPropertyDescriptor(C, "prototype");
  return [nm && nm.value, nm && nm.writable ? 1 : 0, nm && nm.enumerable ? 1 : 0, nm && nm.configurable ? 1 : 0,
    ln && ln.writable ? 1 : 0, ln && ln.configurable ? 1 : 0,
    pr && pr.writable ? 1 : 0, pr && pr.enumerable ? 1 : 0, pr && pr.configurable ? 1 : 0,
    C.name, typeof C.prototype].join("|");
}` },
  { name: "cls-desc-all", fn: "f", ts: `class C { static a = 1; static b = 2; static m() { return 3; } }
export function f(): any {
  const ds = Object.getOwnPropertyDescriptors(C);
  const ks = Object.keys(ds);
  return [ks.join(","), ds.a.value, ds.a.writable ? 1 : 0, ds.m.enumerable ? 1 : 0, typeof ds.m.value].join("|");
}` },
  { name: "cls-assign-target", fn: "f", ts: `class A { static a = 1; }
class B extends A { static b = 2; static m() { return 3; } }
export function f(): any {
  const r = Object.assign(B, { c: 3 }, A);
  return [r === B ? 1 : 0, Object.keys(B).join(","), B.c, B.a].join("|");
}` },
  { name: "cls-reflect", fn: "f", ts: `class C { static a = 1; static m() { return 2; } }
export function f(): any {
  const k = "a";
  const has1 = Reflect.has(C, k);
  const g = Reflect.get(C, k);
  const s = Reflect.set(C, k, 9);
  const d1 = Reflect.deleteProperty(C, k);
  const has2 = Reflect.has(C, k);
  const d2 = Reflect.deleteProperty(C, "prototype");
  const own = Reflect.ownKeys(C).join(",");
  return [has1 ? 1 : 0, g, s ? 1 : 0, d1 ? 1 : 0, has2 ? 1 : 0, d2 ? 1 : 0, own].join("|");
}` },
  { name: "cls-freeze-delete", fn: "f", ts: `class C { static a = 1; static m() { return 2; } }
export function f(): any {
  Object.freeze(C);
  const r1 = Reflect.deleteProperty(C, "m");
  const r2 = Reflect.set(C, "a", 2);
  const d = Object.getOwnPropertyDescriptor(C, "a");
  const nm = Object.getOwnPropertyDescriptor(C, "name");
  return [r1 ? 1 : 0, r2 ? 1 : 0, C.a, d && d.writable ? 1 : 0, d && d.configurable ? 1 : 0, Object.isFrozen(C) ? 1 : 0,
    nm && nm.configurable ? 1 : 0].join("|");
}` },
  { name: "cls-hasown", fn: "f", ts: `class A { static a = 1; static m() { return 2; } }
class B extends A { static b = 2; }
export function f(): any {
  return [Object.hasOwn(B, "b") ? 1 : 0, Object.hasOwn(B, "a") ? 1 : 0, Object.hasOwn(B, "m") ? 1 : 0,
    Object.hasOwn(B, "name") ? 1 : 0, ("a" in B) ? 1 : 0, ("m" in B) ? 1 : 0].join("|");
}` },
  { name: "cls-spread-multi", fn: "f", ts: `class A { static a = 1; static m() { return 2; } }
export function f(): any {
  const o: any = { z: 0, ...A, b: 2 };
  return [Object.keys(o).join(","), o.a, o.b].join("|");
}` },
  { name: "cls-static-setter", fn: "f", ts: `class C { static _v = 0; static set v(x: number) { (this as any)._v = x * 2; } static get v() { return (this as any)._v; } }
export function f(): any {
  (C as any).v = 5;
  const d = Object.getOwnPropertyDescriptor(C, "v");
  return [C.v, d && typeof d.set, d && typeof d.get, d && d.enumerable ? 1 : 0].join("|");
}` },
];
