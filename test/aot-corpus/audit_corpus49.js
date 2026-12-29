// Differential audit corpus (batch 49): accessor descriptors via Object.defineProperty /
// defineProperties on POJO and class instances, descriptor reflection, deletion and
// data<->accessor redefinition. Both host and in-module tiers must match V8.
module.exports = [
  {
    name: "accessor-define-property", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = { a: 1 };
  let n = 5;
  Object.defineProperty(o, "x", { get() { return n; }, set(v: any) { n = v; }, enumerable: true, configurable: true });
  out.push(o.x, n);
  o.x = 9;
  out.push(n, o.x, Object.keys(o).join(","), Object.getOwnPropertyNames(o).join(","));
  let d: any = Object.getOwnPropertyDescriptor(o, "x");
  out.push(d ? (typeof d.get + "," + (d.set ? 1 : 0) + "," + d.enumerable + "," + d.configurable + "," + d.writable) : "none");
  Object.defineProperty(o, "a", { get() { return 7; }, enumerable: false, configurable: true });
  out.push(o.a, Object.keys(o).join(","), Object.getOwnPropertyNames(o).join(","));
  delete o.x;
  out.push(o.x === undefined ? 1 : 0, Object.keys(o).join(","), Object.getOwnPropertyNames(o).join(","));
  const p: any = {};
  Object.defineProperties(p, { g: { get() { return 3; }, enumerable: true }, s: { value: 4, enumerable: true } });
  out.push(p.g, p.s, Object.keys(p).join(","), JSON.stringify(p));
  return out.join("|");
}`,
  },
  {
    name: "accessor-define-property-dynamic", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  const k = "dyn" + 1;
  let n = 10;
  Object.defineProperty(o, k, { get() { return n; }, set(v: any) { n = v; }, enumerable: true, configurable: true });
  out.push(o[k], n);
  o[k] = 21;
  out.push(n, o[k], Object.keys(o).join(","));
  out.push(Object.getOwnPropertyNames(o).join(","), o.hasOwnProperty(k) ? 1 : 0, k in o ? 1 : 0);
  delete o[k];
  out.push(o[k] === undefined ? 1 : 0, n, Object.keys(o).join(","));
  const k2 = "z" + 2;
  Object.defineProperty(o, k2, { get() { return 5; }, enumerable: false, configurable: true });
  out.push(o[k2], Object.keys(o).join(","), Object.getOwnPropertyNames(o).join(","));
  return out.join("|");
}`,
  },
  {
    name: "accessor-descriptor-attrs", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = { a: 1 };
  let calls = 0;
  Object.defineProperty(o, "a", { get() { calls++; return 42; } });
  const d1: any = Object.getOwnPropertyDescriptor(o, "a");
  out.push(o.a, calls, d1.enumerable, d1.configurable, typeof d1.get, d1.set === undefined ? 1 : 0);
  out.push(Object.keys(o).join(","), Object.getOwnPropertyNames(o).join(","), JSON.stringify(o));
  Object.defineProperty(o, "a", { enumerable: true });
  const d2: any = Object.getOwnPropertyDescriptor(o, "a");
  out.push(d2.enumerable, d2.configurable, typeof d2.get, o.a);
  Object.defineProperty(o, "b", { get() { return 8; }, enumerable: true, configurable: true });
  const ds: any = Object.getOwnPropertyDescriptors(o);
  out.push(typeof ds.b.get, ds.b.enumerable, ds.b.configurable, ds.a.enumerable);
  Object.defineProperty(o, "b", { value: 9, writable: true, enumerable: true, configurable: true });
  const d3: any = Object.getOwnPropertyDescriptor(o, "b");
  out.push(o.b, d3.value, d3.writable, d3.enumerable, d3.configurable, "get" in d3 ? 1 : 0);
  return out.join("|");
}`,
  },
  {
    name: "accessor-setter-only", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  let n = 1;
  Object.defineProperty(o, "ro", { set(v: any) { n = v; }, enumerable: true, configurable: true });
  out.push(o.ro === undefined ? 1 : 0, "ro" in o ? 1 : 0, Object.keys(o).join(","));
  o.ro = 33;
  out.push(n, o.ro === undefined ? 1 : 0);
  delete o.ro;
  out.push("ro" in o ? 1 : 0, Object.keys(o).join(","));
  return out.join("|");
}`,
  },
  {
    name: "accessor-class-instance", fn: "f", ts: `export function f(): any {
  const out: any = [];
  class C { x: any = 1; }
  const c: any = new C();
  let n = 3;
  Object.defineProperty(c, "x", { get() { return n; }, set(v: any) { n = v; }, enumerable: true, configurable: true });
  out.push(c.x, n);
  c.x = 8;
  out.push(n, c.x, Object.keys(c).join(","), Object.getOwnPropertyNames(c).join(","), JSON.stringify(c));
  const d: any = Object.getOwnPropertyDescriptor(c, "x");
  out.push(typeof d.get, d.enumerable, d.configurable);
  delete c.x;
  out.push(c.x === undefined ? 1 : 0, n, Object.keys(c).join(","));
  return out.join("|");
}`,
  },
  {
    name: "reflect-define-accessor", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  let n = 2;
  const ok = Reflect.defineProperty(o, "y", { get() { return n; }, set(v: any) { n = v; }, enumerable: true, configurable: true });
  out.push(ok ? 1 : 0, o.y, n);
  o.y = 6;
  out.push(n, o.y, Object.keys(o).join(","));
  const d: any = Object.getOwnPropertyDescriptor(o, "y");
  out.push(typeof d.get, d.enumerable, d.configurable);
  return out.join("|");
}`,
  },
];
