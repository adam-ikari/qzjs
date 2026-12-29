module.exports = [
  { name: "cdef-basic", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  const r = Object.defineProperty(C, "x", { value: 5 });
  const d = Object.getOwnPropertyDescriptor(C, "x");
  let aw = 0, del = 0, red = 0;
  try { (C as any).x = 6; } catch (e) { aw = 1; }
  try { (C as any).x; } catch (e) {}
  try { delete (C as any).x; } catch (e) { del = 1; }
  try { Object.defineProperty(C, "x", { value: 7 }); } catch (e) { red = 1; }
  return [r === C ? 1 : 0, (C as any).x, d.writable ? 1 : 0, d.enumerable ? 1 : 0,
    d.configurable ? 1 : 0, aw, del, red].join("|");
}` },
  { name: "cdef-existing", fn: "f", ts: `class C { static a = 1; static b = 2; }
export function f(): any {
  Object.defineProperty(C, "a", { enumerable: false, writable: false });
  Object.defineProperty(C, "b", { value: 9 });
  const d = Object.getOwnPropertyDescriptor(C, "a");
  let aw = 0;
  try { (C as any).a = 3; } catch (e) { aw = 1; }
  return [Object.keys(C).join(","), (C as any).b, d.value, d.writable ? 1 : 0,
    d.enumerable ? 1 : 0, d.configurable ? 1 : 0, aw].join("|");
}` },
  { name: "cdef-accessor", fn: "f", ts: `class C { static base = 4; }
export function f(): any {
  let sv = 10;
  Object.defineProperty(C, "g", {
    get: function () { return sv; },
    set: function (v: any) { sv = v + 1; },
    configurable: true
  });
  const g1 = (C as any).g;
  (C as any).g = 20;
  const d = Object.getOwnPropertyDescriptor(C, "g");
  const dd = Object.getOwnPropertyDescriptor(C, "g");
  return [g1, sv, typeof d.get, typeof d.set, d.enumerable ? 1 : 0,
    d.configurable ? 1 : 0, dd.get === d.get ? 1 : 0].join("|");
}` },
  { name: "cdef-this", fn: "f", ts: `class C { static base = 4; }
export function f(): any {
  Object.defineProperty(C, "x", {
    get() { return (this as any).base + 1; },
    set(v: any) { (this as any).base = v; },
    enumerable: true,
    configurable: true
  });
  const g1 = (C as any).x;
  (C as any).x = 8;
  return [g1, C.base, (C as any).x].join("|");
}` },
  { name: "cdef-props", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  const r = Object.defineProperties(C, { p: { value: 3, enumerable: true }, q: { get() { return 4; }, enumerable: true } });
  return [r === C ? 1 : 0, (C as any).p, (C as any).q, Object.keys(C).join(",")].join("|");
}` },
  { name: "cdef-reflect", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  Object.freeze(C);
  const r1 = Reflect.defineProperty(C, "a", { value: 2 });
  const r2 = Reflect.defineProperty(C, "b", { value: 3 });
  let threw = 0;
  try { Object.defineProperty(C, "a", { value: 2 }); } catch (e) { threw = 1; }
  return [r1 ? 1 : 0, r2 ? 1 : 0, threw, C.a].join("|");
}` },
  { name: "cdef-method", fn: "f", ts: `class C { static m(x: number) { return x + 1; } }
export function f(): any {
  const d1 = Object.getOwnPropertyDescriptor(C, "m");
  Object.defineProperty(C, "m", { enumerable: true });
  const d2 = Object.getOwnPropertyDescriptor(C, "m");
  const r = (C as any).m(5);
  let own = 0;
  try { Object.defineProperty(C, "m", { value: 9 }); own = 1; } catch (e) { own = 0; }
  return [d1.enumerable ? 1 : 0, d2.enumerable ? 1 : 0, r, (C as any).m, own].join("|");
}` },
  { name: "cdef-name", fn: "f", ts: `class C {}
export function f(): any {
  const d1 = Object.getOwnPropertyDescriptor(C, "name");
  Object.defineProperty(C, "name", { value: "Z" });
  const d2 = Object.getOwnPropertyDescriptor(C, "name");
  let bad = 0;
  try { Object.defineProperty(C, "prototype", { value: 1 }); } catch (e) { bad = 1; }
  return [(C as any).name, d1.configurable ? 1 : 0, d2.writable ? 1 : 0, d2.enumerable ? 1 : 0, d2.configurable ? 1 : 0, bad].join("|");
}` },
  { name: "cdef-symbol", fn: "f", ts: `class C {}
export function f(): any {
  const r = Reflect.defineProperty(C, Symbol.toStringTag, { value: "Tag", enumerable: false, configurable: true });
  const d = Object.getOwnPropertyDescriptor(C, Symbol.toStringTag);
  return [r ? 1 : 0, String((C as any)[Symbol.toStringTag]), d.value, d.enumerable ? 1 : 0, d.configurable ? 1 : 0].join("|");
}` },
  { name: "cdef-convert", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  Object.defineProperty(C, "a", { get() { return 7; }, configurable: true });
  const g = (C as any).a;
  const d = Object.getOwnPropertyDescriptor(C, "a");
  Object.defineProperty(C, "a", { value: 8, writable: true });
  const v = (C as any).a;
  let bad = 0;
  try { Object.defineProperty(C, "a", { get() { return 9; } }); } catch (e) { bad = 1; }
  return [g, typeof d.get, v, bad].join("|");
}` },
  { name: "cdef-enum-ops", fn: "f", ts: `class C { static a = 1; static b = 2; }
export function f(): any {
  Object.defineProperty(C, "a", { enumerable: false });
  const ks = Object.keys(C).join(",");
  const vs = Object.values(C).join(",");
  const es = Object.entries(C).map((e: any) => e[0] + "=" + e[1]).join(",");
  const sp: any = { ...(C as any) };
  const asg = Object.assign({}, C);
  return [ks, vs, es, Object.keys(sp).join(","), Object.keys(asg).join(",")].join("|");
}` },
  { name: "cdef-redef", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  Object.defineProperty(C, "a", { writable: false });
  let t1 = 0, t2 = 0;
  try { Object.defineProperty(C, "a", { value: 2 }); } catch (e) { t1 = 1; }
  Object.defineProperty(C, "a", { value: 1 });
  try { Object.defineProperty(C, "a", { writable: true }); } catch (e) { t2 = 1; }
  return [C.a, t1, t2].join("|");
}` },
  { name: "cdef-props-partial", fn: "f", ts: `class C { static a = 0; }
export function f(): any {
  let threw = 0;
  try { Object.defineProperties(C, { p: { value: 1, enumerable: true }, q: { get: 5 } } as any); } catch (e) { threw = 1; }
  return [threw, "p" in C ? 1 : 0, "q" in C ? 1 : 0, C.a].join("|");
}` },
  { name: "cdef-inherit", fn: "f", ts: `class A { static a = 1; }
class B extends A {}
export function f(): any {
  const d1 = Object.getOwnPropertyDescriptor(B, "a");
  Object.defineProperty(B, "a", { value: 2 });
  const d2 = Object.getOwnPropertyDescriptor(B, "a");
  const del = Reflect.deleteProperty(B, "a");
  return [d1 ? 1 : 0, d2.value, d2.enumerable ? 1 : 0, del ? 1 : 0, A.a, B.a].join("|");
}` },
  { name: "cdef-nonext", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  const r = Reflect.preventExtensions(C);
  const r1 = Reflect.defineProperty(C, "x", { value: 1 });
  let e = 0;
  try { Object.defineProperty(C, "y", { value: 2 }); } catch (x) { e = 1; }
  const r2 = Reflect.defineProperty(C, "a", { value: 3 });
  return [r ? 1 : 0, r1 ? 1 : 0, e, r2 ? 1 : 0, C.a, Object.isExtensible(C) ? 1 : 0, "x" in C ? 1 : 0].join("|");
}` },
  { name: "cdef-accessor-redef", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  let n = 0;
  const g = function () { return 10; };
  const s = function (v: any) { n = v; };
  Object.defineProperty(C, "p", { get: g, set: s, configurable: true });
  Object.defineProperty(C, "p", { configurable: false });
  let okSame = 0, badGet = 0;
  try { Object.defineProperty(C, "p", { get: g }); okSame = 1; } catch (e) {}
  try { Object.defineProperty(C, "p", { get: function () { return 2; } }); } catch (e) { badGet = 1; }
  (C as any).p = 5;
  const d = Object.getOwnPropertyDescriptor(C, "p");
  return [okSame, badGet, (C as any).p, n, d.configurable ? 1 : 0].join("|");
}` },
  { name: "cdef-symbol-enum", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  Object.defineProperty(C, Symbol.toStringTag, { value: "T", enumerable: true, configurable: true });
  const syms = Object.getOwnPropertySymbols(C);
  return [syms.length, syms[0] === Symbol.toStringTag ? 1 : 0, (C as any)[Symbol.toStringTag],
    Object.keys(C).join(","), Reflect.ownKeys(C).filter((k: any) => typeof k === "symbol").length].join("|");
}` },
];
