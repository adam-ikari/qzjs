// Differential audit corpus (batch 52): symbol-key property semantics across tiers.
module.exports = [
  {
    name: "sym-basic-literal-getset", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const s: any = Symbol("s");
  const o: any = { a: 1 };
  o[s] = 10;
  out.push(o[s], o.a);
  const o2: any = { [s]: 20, b: 2 };
  out.push(o2[s], o2.b);
  out.push(JSON.stringify(o2), Object.keys(o2).join(","));
  out.push(Object.getOwnPropertySymbols(o2).length, Reflect.ownKeys(o2).length);
  out.push(s in o2 ? 1 : 0, Object.hasOwn(o2, s) ? 1 : 0);
  return out.join("|");
}`,
  },
  {
    name: "sym-define-defaults-and-redefine", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const s: any = Symbol("d");
  const o: any = {};
  Object.defineProperty(o, s, { value: 1 });
  const d: any = Object.getOwnPropertyDescriptor(o, s);
  out.push(d.value, d.writable, d.enumerable, d.configurable, o[s]);
  let e1 = "ok";
  try { Object.defineProperty(o, s, { value: 2 }); } catch (e: any) { e1 = e.name; }
  out.push(e1, o[s]);
  out.push(Reflect.defineProperty(o, s, { configurable: true }) ? "true" : "false");
  out.push(Reflect.defineProperty(o, s, { value: 1 }) ? "true" : "false");
  out.push(Reflect.defineProperty(o, s, { value: 2 }) ? "true" : "false");
  const s2: any = Symbol("d2");
  Object.defineProperty(o, s2, { value: 3, writable: true, enumerable: true, configurable: true });
  const d2: any = Object.getOwnPropertyDescriptor(o, s2);
  out.push(o[s2], d2.value, d2.writable, d2.enumerable, d2.configurable);
  out.push(Reflect.defineProperty(o, s2, { value: 4 }) ? "true" : "false", o[s2]);
  Object.defineProperty(o, s2, { value: 5, writable: false });
  const d3: any = Object.getOwnPropertyDescriptor(o, s2);
  out.push(d3.value, d3.writable, d3.enumerable, d3.configurable);
  out.push(Reflect.defineProperty(o, s2, { value: 6 }) ? "true" : "false");
  let e2 = "ok";
  try { o[s2] = 7; } catch (e: any) { e2 = e.name; }
  out.push(e2, o[s2]);
  return out.join("|");
}`,
  },
  {
    name: "sym-accessor-and-conversion", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const s: any = Symbol("acc");
  const o: any = {};
  let hidden = 5;
  Object.defineProperty(o, s, { get: () => hidden, set: (v: any) => { hidden = v * 2; }, enumerable: true, configurable: true });
  out.push(o[s]);
  o[s] = 7;
  out.push(o[s], hidden);
  const d: any = Object.getOwnPropertyDescriptor(o, s);
  out.push(typeof d.get, typeof d.set, d.enumerable, d.configurable);
  Object.defineProperty(o, s, { get: () => 100 });
  out.push(o[s]);
  let err = "ok";
  try { o[s] = 1; } catch (e: any) { err = e.name; }
  out.push(err);
  Object.defineProperty(o, s, { value: 9, writable: true, configurable: true });
  out.push(o[s], Object.getOwnPropertyDescriptor(o, s).value);
  Object.defineProperty(o, s, { get: () => 11 });
  out.push(o[s], typeof Object.getOwnPropertyDescriptor(o, s).get);
  return out.join("|");
}`,
  },
  {
    name: "sym-delete-config", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const s1: any = Symbol("c1");
  const s2: any = Symbol("nc");
  const o: any = {};
  Object.defineProperty(o, s1, { value: 1, writable: true, enumerable: true, configurable: true });
  Object.defineProperty(o, s2, { value: 2, writable: true, enumerable: true, configurable: false });
  out.push(s1 in o ? 1 : 0, s2 in o ? 1 : 0);
  out.push(delete o[s1] ? 1 : 0, s1 in o ? 1 : 0, Object.getOwnPropertySymbols(o).length);
  let err = "ok";
  try { delete o[s2]; } catch (e: any) { err = e.name; }
  out.push(err, s2 in o ? 1 : 0, o[s2]);
  out.push(Object.getOwnPropertySymbols(o)[0] === s2 ? 1 : 0);
  return out.join("|");
}`,
  },
  {
    name: "sym-defineProperties-and-descriptors", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const s1: any = Symbol("p1");
  const s2: any = Symbol("p2");
  const o: any = {};
  const r = Object.defineProperties(o, {
    [s1]: { value: 7, writable: true, enumerable: true, configurable: true },
    [s2]: { get: () => 8, enumerable: true, configurable: true },
  });
  out.push(r === o ? 1 : 0, o[s1], o[s2]);
  const d1: any = Object.getOwnPropertyDescriptor(o, s1);
  const d2: any = Object.getOwnPropertyDescriptor(o, s2);
  out.push(d1.value, d1.writable, d1.enumerable, d1.configurable);
  out.push(typeof d2.get, d2.enumerable, d2.configurable);
  const all: any = Object.getOwnPropertyDescriptors(o);
  out.push(all[s1].value, typeof all[s2].get, Reflect.ownKeys(all).length);
  out.push(Object.prototype.propertyIsEnumerable.call(o, s1) ? 1 : 0);
  return out.join("|");
}`,
  },
  {
    name: "sym-spread-and-rest", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const s1: any = Symbol("s1");
  const s2: any = Symbol("s2");
  const s3: any = Symbol("s3");
  const src: any = { a: 1, [s1]: 2, [s2]: 3 };
  Object.defineProperty(src, s3, { value: 4, enumerable: false });
  const sp: any = { ...src, b: 5 };
  out.push(sp.a, sp.b, sp[s1], sp[s2], s3 in sp ? 1 : 0, JSON.stringify(sp));
  out.push(Object.getOwnPropertySymbols(sp).length);
  const over: any = { [s1]: 99, ...src };
  out.push(over[s1], over.a);
  const src2: any = {};
  Object.defineProperty(src2, s1, { get: () => 42, enumerable: true, configurable: true });
  const sp2: any = { ...src2 };
  out.push(sp2[s1], Object.getOwnPropertyDescriptor(sp2, s1).value);
  const { a, ...rest } = src;
  out.push(a, rest[s1], rest[s2], s3 in rest ? 1 : 0, Object.getOwnPropertySymbols(rest).length);
  return out.join("|");
}`,
  },
  {
    name: "sym-object-assign", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const s1: any = Symbol("a1");
  const s2: any = Symbol("a2");
  const src: any = { a: 1, [s1]: 2 };
  Object.defineProperty(src, s2, { value: 3, enumerable: false });
  const dst: any = { z: 0 };
  const r = Object.assign(dst, src);
  out.push(r === dst ? 1 : 0, dst.a, dst.z, dst[s1], s2 in dst ? 1 : 0);
  const dst2: any = { [s1]: 10 };
  Object.assign(dst2, src);
  out.push(dst2[s1], Object.getOwnPropertySymbols(dst2).length);
  const src3: any = {};
  Object.defineProperty(src3, s1, { get: () => 5, enumerable: true, configurable: true });
  const dst3: any = {};
  Object.assign(dst3, src3);
  out.push(dst3[s1], Object.getOwnPropertyDescriptor(dst3, s1).value);
  return out.join("|");
}`,
  },
  {
    name: "sym-freeze-seal-prevent", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const s: any = Symbol("fz");
  const o: any = {};
  Object.defineProperty(o, s, { value: 1, writable: true, enumerable: true, configurable: true });
  Object.freeze(o);
  const d: any = Object.getOwnPropertyDescriptor(o, s);
  out.push(d.value, d.writable, d.enumerable, d.configurable);
  let e1 = "ok";
  try { o[s] = 2; } catch (e: any) { e1 = e.name; }
  out.push(e1, o[s]);
  let e2 = "ok";
  try { delete o[s]; } catch (e: any) { e2 = e.name; }
  out.push(e2, s in o ? 1 : 0);
  let e3 = "ok";
  try { o[Symbol("new")] = 3; } catch (e: any) { e3 = e.name; }
  out.push(e3);
  const s2: any = Symbol("seal");
  const o2: any = {};
  Object.defineProperty(o2, s2, { value: 4, writable: true, enumerable: true, configurable: true });
  Object.seal(o2);
  o2[s2] = 5;
  out.push(o2[s2], Object.getOwnPropertyDescriptor(o2, s2).configurable);
  let e4 = "ok";
  try { delete o2[s2]; } catch (e: any) { e4 = e.name; }
  out.push(e4);
  const s3: any = Symbol("pe");
  const o3: any = {};
  Object.defineProperty(o3, s3, { value: 6, writable: true, enumerable: true, configurable: true });
  Object.preventExtensions(o3);
  o3[s3] = 7;
  out.push(o3[s3], Object.getOwnPropertyDescriptor(o3, s3).configurable);
  let e5 = "ok";
  try { o3[Symbol("add")] = 8; } catch (e: any) { e5 = e.name; }
  out.push(e5, Object.getOwnPropertySymbols(o3).length);
  return out.join("|");
}`,
  },
  {
    name: "sym-instance-props", fn: "f", ts: `class P { x: any = 1; }
export function f(): any {
  const out: any = [];
  const p: any = new P();
  const s: any = Symbol("inst");
  p[s] = 9;
  out.push(p.x, p[s], s in p ? 1 : 0, Object.hasOwn(p, s) ? 1 : 0);
  out.push(Object.getOwnPropertySymbols(p).length, Object.keys(p).join(","));
  const p2: any = new P();
  Object.defineProperty(p2, s, { value: 12, enumerable: false, configurable: true });
  const d: any = Object.getOwnPropertyDescriptor(p2, s);
  out.push(p2[s], d.value, d.enumerable, d.configurable);
  out.push(Object.getOwnPropertySymbols(p2).length, p2[s]);
  return out.join("|");
}`,
  },
];
