// Differential audit corpus (batch 48): ES2023 language/API compatibility
// (change-array-by-copy, findLast/findLastIndex, symbols as WeakMap/WeakSet/WeakRef keys,
//  TypedArray copy methods, RegExp hasIndices, Error.cause, and sparse/negative edge cases).
module.exports = [
  {
    name: "es2023-array-copy-dense", fn: "f", ts: `export function f(): any {
  const a: any = [3, 1, 4, 1, 5];
  const out: any = [];
  out.push(a.toSorted().join(","), a.toSorted((x: any, y: any) => y - x).join(","));
  out.push(a.toReversed().join(","));
  out.push(a.toSpliced(1, 2).join(","), a.toSpliced(1, 2, 8, 9).join(","));
  out.push(a.toSpliced().join(","), a.toSpliced(1, undefined).join(","), a.toSpliced(1, NaN).join(","));
  out.push(a.with(0, 9).join(","), a.with(-1, 9).join(","), a.with(-5, 9).join(","));
  out.push(a.join(","), a.length);
  return out.join("|");
}`,
  },
  {
    name: "es2023-array-copy-holes", fn: "f", ts: `export function f(): any {
  const a: any = [3, , 1];
  const dense = (x: any) => [0, 1, 2].map((i: any) => Object.hasOwn(x, i) ? 1 : 0).join("");
  const out: any = [];
  out.push(dense(a));
  out.push(dense(a.toReversed()), a.toReversed().join(","));
  out.push(dense(a.toSorted()), a.toSorted().join(","));
  out.push(dense(a.toSpliced(1, 0)), a.toSpliced(1, 0).join(","));
  out.push(dense(a.with(0, 9)), a.with(0, 9).join(","));
  out.push(dense(a.with(1, 9)), a.with(1, 9).join(","));
  out.push(dense(a), a.join(","));
  return out.join("|");
}`,
  },
  {
    name: "es2023-array-copy-bounds", fn: "f", ts: `export function f(): any {
  const a: any = [1, 2, 3];
  const out: any = [];
  const tryWith = (i: any) => { try { return a.with(i, 9).join(","); } catch (e: any) { return e.name; } };
  for (const i of [-4, -3, -1, 0, 2, 3, 4, 1.9, NaN, Infinity, -Infinity]) out.push(tryWith(i));
  out.push(a.toSpliced(-99, 1, 7).join(","), a.toSpliced(99, 1, 7).join(","));
  out.push(a.toSpliced(1.7, 1.9, 8).join(","), a.toSpliced(1, -2, 8).join(","));
  out.push(a.toSpliced(1, Infinity, 8).join(","), a.toSpliced(1, undefined, 8).join(","));
  out.push(a.join(","));
  return out.join("|");
}`,
  },
  {
    name: "es2023-array-copy-compare", fn: "f", ts: `export function f(): any {
  const a: any = [{ k: 1, v: "a" }, { k: 0, v: "b" }, { k: 1, v: "c" }, { k: 0, v: "d" }];
  const out: any = [];
  out.push(a.toSorted((x: any, y: any) => x.k - y.k).map((x: any) => x.v).join(""));
  out.push(a.map((x: any) => x.v).join(""));
  out.push(a.toSorted((x: any, y: any) => String(x.v).localeCompare(String(y.v))).map((x: any) => x.v).join(""));
  const bad = [2, 1];
  try { (bad as any).toSorted("not a function"); out.push("no"); } catch (e: any) { out.push(e.name); }
  try { (bad as any).toSorted(() => { throw new RangeError("cmp"); }); out.push("no"); } catch (e: any) { out.push(e.name); }
  out.push(bad.join(","));
  return out.join("|");
}`,
  },
  {
    name: "es2023-findlast", fn: "f", ts: `export function f(): any {
  const a: any = [1, 4, 2, 5, 3];
  const out: any = [];
  out.push(a.findLast((x: any) => x % 2 === 0), a.findLastIndex((x: any) => x % 2 === 0));
  out.push(a.findLast((x: any) => x > 9), a.findLastIndex((x: any) => x > 9));
  const seen: any = [];
  const ctx: any = { k: 4, tag: "T" };
  const got = a.findLast(function (x: any, i: any, arr: any): any {
    seen.push(i + ":" + x + ":" + (arr === a ? 1 : 0) + ":" + this.tag);
    return x === this.k;
  }, ctx);
  out.push(got, seen.join(","));
  const seen2: any = [];
  const idx = a.findLastIndex(function (x: any, i: any, arr: any): any {
    seen2.push(i + ":" + x + ":" + (arr === a ? 1 : 0) + ":" + this.tag);
    return x === this.k;
  }, ctx);
  out.push(idx, seen2.join(","));
  return out.join("|");
}`,
  },
  {
    name: "es2023-findlast-holes", fn: "f", ts: `export function f(): any {
  const a: any = [];
  a[0] = "x";
  a[2] = "z";
  a.length = 4;
  const seen: any = [];
  const r = a.findLast((x: any, i: any) => { seen.push(i + ":" + String(x)); return false; });
  const seenIdx: any = [];
  const ri = a.findLastIndex((x: any, i: any) => { seenIdx.push(i + ":" + String(x)); return x === undefined; });
  return String(r) + "|" + seen.join(",") + "|" + ri + "|" + seenIdx.join(",");
}`,
  },
  {
    name: "es2023-weak-symbol", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const s1: any = Symbol("a");
  const s2: any = Symbol("b");
  const wm: any = new WeakMap();
  out.push(wm.set(s1, 7) === wm, wm.get(s1), wm.has(s1), wm.has(s2));
  out.push(wm.delete(s1), wm.has(s1), wm.get(s1));
  const ws: any = new WeakSet();
  out.push(ws.add(s1) === ws, ws.has(s1), ws.has(s2), ws.delete(s1), ws.has(s1));
  try { wm.set(Symbol.for("qz"), 1); out.push("no"); } catch (e: any) { out.push(e.name); }
  try { ws.add(Symbol.for("qz")); out.push("no"); } catch (e: any) { out.push(e.name); }
  const o: any = {};
  wm.set(o, 9);
  out.push(wm.get(o));
  const wr: any = new WeakRef(s1);
  const wr2: any = new WeakRef(o);
  out.push(wr.deref() === s1, wr2.deref() === o);
  return out.join("|");
}`,
  },
  {
    name: "es2023-typedarray-copy", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const a: any = new Uint8Array([3, 1, 2]);
  out.push(a.toSorted().join(","), a.toReversed().join(","), a.with(-1, 9).join(","));
  out.push(a.join(","), a.toSorted() instanceof Uint8Array, a.toReversed() instanceof Uint8Array);
  out.push(a.toSorted((x: any, y: any) => y - x).join(","));
  const b: any = new Int8Array([3, -1, 2]);
  out.push(b.toSorted().join(","));
  out.push(a.findLast((x: any) => x < 3), a.findLastIndex((x: any) => x < 3));
  try { a.with(3, 1); out.push("no"); } catch (e: any) { out.push(e.name); }
  try { a.with(-4, 1); out.push("no"); } catch (e: any) { out.push(e.name); }
  return out.join("|");
}`,
  },
  {
    name: "es2023-regexp-indices", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const re: any = /a(b)(c)?/d;
  const m: any = re.exec("zabx");
  out.push(m[0], m[1], String(m[2]), m.index);
  out.push(m.indices[0].join(","), m.indices[1].join(","), m.indices[2] === undefined ? 1 : 0);
  out.push(re.hasIndices, /x/.hasIndices);
  return out.join("|");
}`,
  },
  {
    name: "es2023-error-cause", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const e1: any = new Error("boom", { cause: 42 });
  const e2: any = new Error("plain");
  out.push(e1.message, e1.cause, e2.cause === undefined ? 1 : 0);
  class MyErr extends Error { constructor(m: any, c: any) { super(m, { cause: c }); this.name = "MyErr"; } }
  const e3: any = new MyErr("m", { k: 1 });
  out.push(e3.name, e3.message, e3.cause.k, e3 instanceof Error, e3 instanceof MyErr);
  return out.join("|");
}`,
  },
  {
    name: "es2023-array-copy-chain", fn: "f", ts: `export function f(): any {
  const a: any = [5, 2, 4, 1, 3];
  const out: any = [];
  out.push(a.toSorted().toReversed().join(","));
  out.push(a.toSorted((x: any, y: any) => y - x).with(0, 9).join(","));
  out.push(a.toSpliced(1, 2).toSorted().join(","));
  out.push(a.filter((x: any) => x > 2).toSorted().toReversed().join(","));
  out.push(a.join(","));
  return out.join("|");
}`,
  },
  {
    name: "es2023-findlast-mutate", fn: "f", ts: `export function f(): any {
  const a: any = [1, 2, 3, 4];
  const seen: any = [];
  const r = a.findLast((x: any, i: any, arr: any) => {
    seen.push(i + ":" + x + ":" + arr.length);
    if (i === 3) arr.pop();
    return x === 2;
  });
    return String(r) + "|" + seen.join(",") + "|" + a.join(",");
}`,
  },
  {
    name: "es2023-weakref-noncall", fn: "f", ts: `export function f(): any {
  const out: any = [];
  try { (WeakRef as any)(Symbol()); out.push("no"); } catch (e: any) { out.push(e.name); }
  try { const C: any = Map; C(); out.push("no"); } catch (e: any) { out.push(e.name); }
  return out.join("|");
}`,
  },
  {
    name: "lang-fnvar-this", fn: "f", ts: `export function f(): any {
  const o: any = { k: 7, m: function () { return this.k; } };
  const fn = function (this: any) { return this && this.k; };
  return o.m() + "|" + fn.call({ k: 9 }) + "|" + (fn() === undefined);
}`,
  },
  {
    name: "error-subclass-own-props", fn: "f", ts: `export function f(): any {
  class BaseErr extends Error { constructor(m: any, o?: any) { super(m, o); } }
  class MyErr extends BaseErr { constructor(m: any, o?: any) { super(m, o); this.name = "MyErr"; } }
  const out: any = [];
  const e: any = new MyErr("boom", { cause: 42 });
  out.push(Object.keys(e).join(","));
  out.push(Object.hasOwn(e, "message") ? 1 : 0, Object.hasOwn(e, "name") ? 1 : 0, Object.hasOwn(e, "cause") ? 1 : 0);
  const d: any = Object.getOwnPropertyDescriptor(e, "message");
  out.push(d.enumerable ? 1 : 0, d.writable ? 1 : 0, d.configurable ? 1 : 0, d.value);
  const dc: any = Object.getOwnPropertyDescriptor(e, "cause");
  out.push(dc.enumerable ? 1 : 0, dc.value);
  out.push(JSON.stringify(e), Object.keys({ ...e }).join(","));
  const e2: any = new BaseErr("m");
  out.push(e2.name, e2.message, Object.keys(e2).join(","), Object.hasOwn(e2, "name") ? 1 : 0);
  e2.name = "SetName";
  out.push(e2.name, Object.keys(e2).join(","), Object.hasOwn(e2, "name") ? 1 : 0);
  const e3: any = new BaseErr(undefined as any, { cause: undefined });
  out.push(e3.message, Object.hasOwn(e3, "message") ? 1 : 0, Object.hasOwn(e3, "cause") ? 1 : 0, "cause" in e3 ? 1 : 0);
  out.push("name" in e2 ? 1 : 0, "message" in e2 ? 1 : 0);
  class TErr extends TypeError { constructor(m: any) { super(m); } }
  const t: any = new TErr("t");
  out.push(t.name, t instanceof Error ? 1 : 0);
  return out.join("|");
}`,
  },
  {
    name: "define-property-value-descriptors", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  Object.defineProperty(o, "h", { value: 1 });
  const d: any = Object.getOwnPropertyDescriptor(o, "h");
  out.push(o.h, Object.keys(o).join(","), Object.getOwnPropertyNames(o).join(","));
  out.push(d.value, d.enumerable ? 1 : 0, d.writable ? 1 : 0, d.configurable ? 1 : 0);
  out.push(JSON.stringify(o), Object.keys({ ...o }).join(","));
  const p: any = { a: 1 };
  Object.defineProperty(p, "a", { value: 9 });
  const d2: any = Object.getOwnPropertyDescriptor(p, "a");
  out.push(p.a, Object.keys(p).join(","), JSON.stringify(p));
  out.push(d2.enumerable ? 1 : 0, d2.writable ? 1 : 0, d2.configurable ? 1 : 0);
  const dyn = (t: any, k: any, v: any): any => {
    Object.defineProperty(t, k, { value: v, enumerable: true, writable: true, configurable: true });
    return t[k];
  };
  const q: any = {};
  out.push(dyn(q, "zz", 7), Object.keys(q).join(","), Object.hasOwn(q, "zz") ? 1 : 0, q["zz"]);
  const dq: any = Object.getOwnPropertyDescriptor(q, "zz");
  out.push(dq.value, dq.enumerable ? 1 : 0, dq.writable ? 1 : 0, dq.configurable ? 1 : 0);
  Object.defineProperty(q, "zz", { enumerable: false });
  out.push(Object.keys(q).join(","), Object.hasOwn(q, "zz") ? 1 : 0, q["zz"]);
  delete q["zz"];
  out.push(Object.keys(q).join(","), Object.hasOwn(q, "zz") ? 1 : 0, q["zz"] === undefined ? 1 : 0);
  dyn(q, "zz", 8);
  out.push(Object.keys(q).join(","), q["zz"]);
  const r: any = {};
  Object.defineProperties(r, { a: { value: 1, enumerable: true }, b: { value: 2 } });
  out.push(r.a, r.b, Object.keys(r).join(","), JSON.stringify(r));
  return out.join("|");
}`,
  },
  {
    name: "es2023-explicit-undefined", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = { a: 1, b: undefined };
  out.push(Object.keys(o).join(","), Object.getOwnPropertyNames(o).join(","));
  out.push(Object.hasOwn(o, "b") ? 1 : 0, "b" in o ? 1 : 0, o.b === undefined ? 1 : 0);
  out.push(Object.getOwnPropertyDescriptor(o, "b") ? 1 : 0, Object.getOwnPropertyDescriptors(o).b ? 1 : 0);
  out.push(JSON.stringify(o), Object.keys({ ...o }).join(","));
  const z: any = { z: 2 };
  out.push(Object.keys({ ...z, ...o }).join(","));
  o.c = undefined;
  out.push(Object.keys(o).join(","), o.hasOwnProperty("c") ? 1 : 0);
  delete o.a;
  out.push(Object.keys(o).join(","), Object.hasOwn(o, "a") ? 1 : 0);
  const fr: any = Object.freeze({ x: 1, y: undefined });
  const sp: any = { ...fr };
  const sl: any = Object.seal({ p: undefined });
  out.push(Object.keys(fr).join(","), Object.hasOwn(fr, "y") ? 1 : 0);
  out.push(Object.keys(sp).join(","), Object.hasOwn(sp, "y") ? 1 : 0, Object.isFrozen(sp) ? 1 : 0);
  out.push(Object.keys(sl).join(","), Object.hasOwn(sl, "p") ? 1 : 0);
  class E extends Error { constructor() { super("m", { cause: undefined } as any); } }
  const e: any = new E();
  out.push(Object.hasOwn(e, "cause") ? 1 : 0, "cause" in e ? 1 : 0, e.cause === undefined ? 1 : 0);
  return out.join("|");
}`,
  },
];
