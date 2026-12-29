module.exports = [
  { name: "reflect-set-string", fn: "f", ts: `export function f(): any {
  const o: any = { a: 1 };
  const r1 = Reflect.set(o, "b", 2);
  const r2 = Reflect.set(o, "a", 3);
  return [r1 ? 1 : 0, o.a, o.b, r2 ? 1 : 0].join("|");
}` },
  { name: "reflect-set-symbol", fn: "f", ts: `export function f(): any {
  const s: any = Symbol("s");
  const o: any = { a: 1 };
  const r1 = Reflect.set(o, s, 2);
  const r2 = Reflect.set(o, s, 3);
  return [r1 ? 1 : 0, r2 ? 1 : 0, o[s], Object.getOwnPropertySymbols(o).length].join("|");
}` },
  { name: "reflect-set-desc", fn: "f", ts: `export function f(): any {
  const o: any = {};
  Object.defineProperty(o, "ro", { value: 1, writable: false, configurable: false });
  Object.defineProperty(o, "g", { get() { return 4; }, configurable: true });
  let sv = 0;
  Object.defineProperty(o, "acc", { get() { return sv; }, set(v: any) { sv = v; }, configurable: true });
  const r1 = Reflect.set(o, "ro", 2);
  const r2 = Reflect.set(o, "g", 5);
  const r3 = Reflect.set(o, "acc", 6);
  const r4 = Reflect.set(o, "newk", 7);
  return [r1 ? 1 : 0, o.ro, r2 ? 1 : 0, o.g, r3 ? 1 : 0, sv, r4 ? 1 : 0, o.newk].join("|");
}` },
  { name: "reflect-set-frozen-sealed", fn: "f", ts: `export function f(): any {
  const o: any = { a: 1 };
  Object.freeze(o);
  const r1 = Reflect.set(o, "a", 2);
  const r2 = Reflect.set(o, "b", 3);
  const o2: any = { a: 1 };
  Object.seal(o2);
  const r3 = Reflect.set(o2, "a", 4);
  const r4 = Reflect.set(o2, "b", 5);
  const o3: any = { a: 1 };
  const r5 = Reflect.preventExtensions(o3);
  const r6 = Reflect.set(o3, "a", 6);
  const r7 = Reflect.set(o3, "b", 7);
  return [r1 ? 1 : 0, o.a, r2 ? 1 : 0, r3 ? 1 : 0, o2.a, r4 ? 1 : 0,
    r5 ? 1 : 0, r6 ? 1 : 0, o3.a, r7 ? 1 : 0].join("|");
}` },
  { name: "reflect-set-receiver", fn: "f", ts: `export function f(): any {
  const t: any = { a: 1 };
  const r: any = { a: 9 };
  const ok1 = Reflect.set(t, "a", 2, r);
  const ok2 = Reflect.set(t, "b", 3, r);
  const src: any = { v: 10 };
  const acc: any = {};
  Object.defineProperty(acc, "x", {
    get() { return this.v; },
    set(n: any) { this.v = n + 1; },
    configurable: true
  });
  const got = Reflect.get(acc, "x", src);
  const ok3 = Reflect.set(acc, "x", 20, src);
  return [ok1 ? 1 : 0, t.a, r.a, ok2 ? 1 : 0, r.b, got, ok3 ? 1 : 0, src.v].join("|");
}` },
  { name: "reflect-delete", fn: "f", ts: `export function f(): any {
  const s: any = Symbol("s");
  const o: any = { a: 1 };
  o[s] = 2;
  const r1 = Reflect.deleteProperty(o, s);
  const r2 = Reflect.deleteProperty(o, "a");
  const o2: any = {};
  Object.defineProperty(o2, "x", { value: 1, configurable: false });
  Object.defineProperty(o2, s, { value: 2, configurable: false });
  const r3 = Reflect.deleteProperty(o2, "x");
  const r4 = Reflect.deleteProperty(o2, s);
  const r5 = Reflect.deleteProperty(o2, "missing");
  return [r1 ? 1 : 0, s in o ? 1 : 0, r2 ? 1 : 0, "a" in o ? 1 : 0,
    r3 ? 1 : 0, o2.x, r4 ? 1 : 0, o2[s], r5 ? 1 : 0].join("|");
}` },
  { name: "reflect-class-proto", fn: "f", ts: `export function f(): any {
  class C {
    x: number = 1;
    m(): number { return 2; }
    get g(): number { return 7; }
    set g(v: number) { this.x = v; }
  }
  const c: any = new C();
  const h1 = Reflect.has(c, "m");
  const h2 = Reflect.has(c, "g");
  const h3 = Reflect.has(c, "missing");
  const h4 = Reflect.has(c, "constructor");
  const h5 = Reflect.has(c, "toString");
  const gg = Reflect.get(c, "g");
  const ok = Reflect.set(c, "g", 9);
  const own = Reflect.ownKeys(c).map((k: any) => typeof k === "symbol" ? "S" : k).join(",");
  const dm = Reflect.getOwnPropertyDescriptor(c, "m");
  return [h1 ? 1 : 0, h2 ? 1 : 0, h3 ? 1 : 0, h4 ? 1 : 0, h5 ? 1 : 0,
    gg, ok ? 1 : 0, c.x, own, dm === undefined ? 1 : 0].join("|");
}` },
  { name: "reflect-class-field-write", fn: "f", ts: `export function f(): any {
  class C { x: number = 1; }
  const c: any = new C();
  const ok1 = Reflect.set(c, "x", 5);
  const ok2 = Reflect.set(c, "y", 6);
  return [ok1 ? 1 : 0, c.x, ok2 ? 1 : 0, Reflect.get(c, "y"), Reflect.has(c, "y") ? 1 : 0].join("|");
}` },
  { name: "reflect-symbol-accessor", fn: "f", ts: `export function f(): any {
  const s: any = Symbol("s");
  const o: any = {};
  let v = 4;
  Object.defineProperty(o, s, {
    get() { return v; },
    set(n: any) { v = n; },
    enumerable: true,
    configurable: true
  });
  const g1 = Reflect.get(o, s);
  const ok = Reflect.set(o, s, 8);
  const d = Reflect.getOwnPropertyDescriptor(o, s);
  return [g1, ok ? 1 : 0, v, d.enumerable ? 1 : 0, d.configurable ? 1 : 0,
    typeof d.get, typeof d.set, "value" in d ? 1 : 0].join("|");
}` },
  { name: "reflect-symbol-accessor-receiver", fn: "f", ts: `export function f(): any {
  const s: any = Symbol("s");
  const t: any = {};
  let tv = 5;
  Object.defineProperty(t, s, {
    get() { return this.v; },
    set(n: any) { this.v = n + 2; },
    configurable: true
  });
  const r: any = { v: 11 };
  const g = Reflect.get(t, s, r);
  const ok = Reflect.set(t, s, 30, r);
  return [g, ok ? 1 : 0, r.v, tv].join("|");
}` },
  { name: "reflect-has-pojo", fn: "f", ts: `export function f(): any {
  const s: any = Symbol("s");
  const o: any = { a: 1 };
  o[s] = 2;
  const h1 = Reflect.has(o, "a");
  const h2 = Reflect.has(o, "b");
  const h3 = Reflect.has(o, "toString");
  const h4 = Reflect.has(o, s);
  const s2: any = Symbol("s2");
  const h5 = Reflect.has(o, s2);
  return [h1 ? 1 : 0, h2 ? 1 : 0, h3 ? 1 : 0, h4 ? 1 : 0, h5 ? 1 : 0].join("|");
}` },
  { name: "reflect-ownkeys-order", fn: "f", ts: `export function f(): any {
  const s1: any = Symbol("s1");
  const s2: any = Symbol("s2");
  const o: any = { b: 1, 2: 2, 1: 1, a: 3 };
  o[s1] = 4;
  Object.defineProperty(o, "hidden", { value: 5, enumerable: false, configurable: true });
  o[s2] = 6;
  Reflect.deleteProperty(o, s1);
  o[s1] = 7;
  const ks = Reflect.ownKeys(o);
  const out: any = [];
  for (let i = 0; i < ks.length; i++) out.push(typeof ks[i] === "symbol" ? "S" : ks[i]);
  return out.join("|");
}` },
  { name: "reflect-gopd", fn: "f", ts: `export function f(): any {
  const s: any = Symbol("s");
  const o: any = {};
  Object.defineProperty(o, s, { value: 5, writable: false, enumerable: false, configurable: true });
  const d = Reflect.getOwnPropertyDescriptor(o, s);
  const d2 = Reflect.getOwnPropertyDescriptor(o, "missing");
  class C { m(): number { return 1; } }
  const c: any = new C();
  const d3 = Reflect.getOwnPropertyDescriptor(c, "m");
  return [d.value, d.writable ? 1 : 0, d.enumerable ? 1 : 0, d.configurable ? 1 : 0,
    d2 === undefined ? 1 : 0, d3 === undefined ? 1 : 0].join("|");
}` },
  { name: "reflect-extensible", fn: "f", ts: `export function f(): any {
  const o: any = { a: 1 };
  const e1 = Reflect.isExtensible(o);
  const p = Reflect.preventExtensions(o);
  const e2 = Reflect.isExtensible(o);
  const s1 = Reflect.set(o, "a", 2);
  const a1 = o.a;
  const s2 = Reflect.set(o, "b", 3);
  const d1 = Reflect.deleteProperty(o, "a");
  const o2: any = { a: 1 };
  Object.freeze(o2);
  const e3 = Reflect.isExtensible(o2);
  return [e1 ? 1 : 0, p ? 1 : 0, e2 ? 1 : 0, s1 ? 1 : 0, a1, s2 ? 1 : 0,
    d1 ? 1 : 0, "a" in o ? 1 : 0, e3 ? 1 : 0].join("|");
}` },
  { name: "reflect-freeze-symbol", fn: "f", ts: `export function f(): any {
  const s: any = Symbol("s");
  const o: any = { a: 1 };
  o[s] = 2;
  Object.freeze(o);
  const r1 = Reflect.set(o, s, 3);
  const r2 = Reflect.deleteProperty(o, s);
  const d = Reflect.getOwnPropertyDescriptor(o, s);
  return [r1 ? 1 : 0, o[s], r2 ? 1 : 0, s in o ? 1 : 0,
    d.writable ? 1 : 0, d.configurable ? 1 : 0].join("|");
}` },
  { name: "reflect-get-default", fn: "f", ts: `export function f(): any {
  const o: any = { a: 1, u: undefined };
  const g1 = Reflect.get(o, "a");
  const g2 = Reflect.get(o, "u");
  const g3 = Reflect.get(o, "missing");
  const g4 = Reflect.get(o, "toString");
  const g5 = Reflect.has(o, "u");
  return [g1, g2 === undefined ? 1 : 0, g3 === undefined ? 1 : 0,
    typeof g4, g5 ? 1 : 0].join("|");
}` },
  { name: "reflect-delete-frozen", fn: "f", ts: `export function f(): any {
  const o: any = { a: 1 };
  Object.freeze(o);
  const r1 = Reflect.deleteProperty(o, "a");
  const r2 = Reflect.deleteProperty(o, "missing");
  const o2: any = { a: 1 };
  Object.seal(o2);
  const r3 = Reflect.deleteProperty(o2, "a");
  return [r1 ? 1 : 0, o.a, r2 ? 1 : 0, r3 ? 1 : 0, o2.a].join("|");
}` },
  { name: "reflect-object-gopd-descriptors", fn: "f", ts: `export function f(): any {
  const s: any = Symbol("s");
  const o: any = {};
  Object.defineProperty(o, "x", { value: 1, enumerable: false, writable: false, configurable: true });
  Object.defineProperty(o, s, { get() { return 3; }, enumerable: true, configurable: false });
  const names = Object.getOwnPropertyNames(o).join(",");
  const syms = Object.getOwnPropertySymbols(o).length;
  const all = Reflect.ownKeys(o);
  const d = Object.getOwnPropertyDescriptor(o, s);
  return [names, syms, all.length, typeof d.get, d.configurable ? 1 : 0].join("|");
}` },
  { name: "reflect-literal-accessor", fn: "f", ts: `export function f(): any {
  const o: any = { _v: 1, get x() { return this._v; }, set x(n: any) { this._v = n; } };
  const h = Reflect.has(o, "x");
  const g = Reflect.get(o, "x");
  const ok = Reflect.set(o, "x", 3);
  const d = Reflect.getOwnPropertyDescriptor(o, "x");
  const r: any = { _v: 10 };
  const gr = Reflect.get(o, "x", r);
  const sr = Reflect.set(o, "x", 20, r);
  const del = Reflect.deleteProperty(o, "x");
  return [h ? 1 : 0, g, ok ? 1 : 0, o._v, typeof d.get, gr, sr ? 1 : 0, r._v, del ? 1 : 0, "x" in o ? 1 : 0].join("|");
}` },
  { name: "reflect-literal-accessor-keys", fn: "f", ts: `export function f(): any {
  const o: any = { a: 1, get x() { return 2; }, set x(v: any) { this.a = v; }, b: 3 };
  const keys = Reflect.ownKeys(o).map((k: any) => typeof k === "symbol" ? "S" : k).join(",");
  const d = Reflect.getOwnPropertyDescriptor(o, "x");
  const h = Reflect.has(o, "x");
  const ok = Reflect.set(o, "x", 7);
  const del = Reflect.deleteProperty(o, "x");
  const keys2 = Reflect.ownKeys(o).map((k: any) => typeof k === "symbol" ? "S" : k).join(",");
  return [keys, typeof d.get, typeof d.set, d.enumerable ? 1 : 0, d.configurable ? 1 : 0,
    h ? 1 : 0, ok ? 1 : 0, o.a, del ? 1 : 0, "x" in o ? 1 : 0, keys2].join("|");
}` },
  { name: "reflect-class-symbol", fn: "f", ts: `export function f(): any {
  class C {
    x: number = 1;
    get [Symbol.toStringTag]() { return "C"; }
    [Symbol.iterator]() { return 1; }
  }
  const c: any = new C();
  return [Reflect.has(c, Symbol.toStringTag) ? 1 : 0, Reflect.get(c, Symbol.toStringTag),
    Reflect.has(c, Symbol.iterator) ? 1 : 0, Reflect.has(c, "x") ? 1 : 0,
    Reflect.ownKeys(c).map((k: any) => typeof k === "symbol" ? "S" : k).join(",")].join("|");
}` },
  { name: "reflect-class-gopd-field", fn: "f", ts: `export function f(): any {
  class C { x: number = 5; m(): number { return 1; } }
  const c: any = new C();
  const d = Reflect.getOwnPropertyDescriptor(c, "x");
  const dm = Reflect.getOwnPropertyDescriptor(c, "m");
  const ks = Reflect.ownKeys(c).map((k: any) => typeof k === "symbol" ? "S" : k).join(",");
  return [d.value, d.writable ? 1 : 0, d.enumerable ? 1 : 0, d.configurable ? 1 : 0,
    dm === undefined ? 1 : 0, ks].join("|");
}` },
  { name: "reflect-class-custom-receiver", fn: "f", ts: `export function f(): any {
  class C { get g(): any { return this.x; } set g(v: any) { this.x = v; } }
  const c: any = new C();
  const r: any = { x: 42 };
  const g1 = Reflect.get(c, "g", r);
  const ok = Reflect.set(c, "g", 55, r);
  return [g1, ok ? 1 : 0, r.x].join("|");
}` },
  { name: "reflect-error-inherit", fn: "f", ts: `export function f(): any {
  class E extends Error { constructor(m: string) { super(m); } }
  const e: any = new E("boom");
  return [Reflect.has(e, "name") ? 1 : 0, Reflect.has(e, "message") ? 1 : 0,
    Reflect.get(e, "name"), Reflect.get(e, "message"), Reflect.has(e, "toString") ? 1 : 0].join("|");
}` },
  { name: "reflect-array-basic", fn: "f", ts: `export function f(): any {
  const a: any = [1, 2];
  const g = Reflect.get(a, 0);
  const h = Reflect.has(a, 1);
  const ok = Reflect.set(a, 1, 9);
  const del = Reflect.deleteProperty(a, 0);
  return [g, h ? 1 : 0, ok ? 1 : 0, a[1], del ? 1 : 0, 0 in a ? 1 : 0, a.length].join("|");
}` },
];
