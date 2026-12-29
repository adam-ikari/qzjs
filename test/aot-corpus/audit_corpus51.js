// Differential audit corpus (batch 51): property descriptors, non-configurable
// property enforcement, delete failures, freeze/seal/preventExtensions semantics.
module.exports = [
  {
    name: "desc-defaults-and-attrs", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  const r1 = Object.defineProperty(o, "a", { value: 1 });
  const d1: any = Object.getOwnPropertyDescriptor(o, "a");
  out.push(r1 === o ? 1 : 0, d1.value, d1.writable, d1.enumerable, d1.configurable);
  let e1 = "ok";
  try { Object.defineProperty(o, "a", { value: 2 }); } catch (e: any) { e1 = e.name; }
  out.push(e1, o.a, Object.keys(o).join(","));
  Object.defineProperty(o, "b", { value: 3, writable: true, enumerable: true, configurable: true });
  const d2: any = Object.getOwnPropertyDescriptor(o, "b");
  out.push(d2.value, d2.writable, d2.enumerable, d2.configurable, Object.keys(o).join(","));
  return out.join("|");
}`,
  },
  {
    name: "desc-nonconfig-redefine", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  Object.defineProperty(o, "x", { value: 1, writable: false, enumerable: true, configurable: false });
  const fail = (desc: any): any => {
    try { Object.defineProperty(o, "x", desc); return "ok"; } catch (e: any) { return e.name; }
  };
  out.push(fail({ configurable: true }));
  out.push(fail({ enumerable: false }));
  out.push(fail({ writable: true }));
  out.push(fail({ value: 2 }));
  out.push(fail({ value: 1 }));
  out.push(Reflect.defineProperty(o, "x", { configurable: true }) ? "true" : "false");
  out.push(Reflect.defineProperty(o, "x", { value: 2 }) ? "true" : "false");
  out.push(Reflect.defineProperty(o, "x", { value: 1 }) ? "true" : "false");
  const d: any = Object.getOwnPropertyDescriptor(o, "x");
  out.push(o.x, d.value, d.writable, d.enumerable, d.configurable);
  return out.join("|");
}`,
  },
  {
    name: "desc-nonconfig-writable", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  Object.defineProperty(o, "x", { value: 5, writable: true, enumerable: true, configurable: false });
  out.push(Reflect.defineProperty(o, "x", { value: 6 }) ? "true" : "false");
  out.push(o.x);
  out.push(Reflect.defineProperty(o, "x", { writable: false }) ? "true" : "false");
  out.push(Reflect.defineProperty(o, "x", { value: 7 }) ? "true" : "false");
  out.push(o.x);
  const d: any = Object.getOwnPropertyDescriptor(o, "x");
  out.push(d.value, d.writable, d.enumerable, d.configurable);
  return out.join("|");
}`,
  },
  {
    name: "desc-accessor-and-conversion", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  const bad = (desc: any): any => {
    try { Object.defineProperty(o, "g", desc); return "ok"; } catch (e: any) { return e.name; }
  };
  out.push(bad({ get: 1 }));
  out.push(bad({ set: 2 }));
  out.push(bad({ get: () => 1, value: 2 }));
  const g = () => 41;
  const s = (v: number) => { o.last = v; };
  Object.defineProperty(o, "g", { get: g, set: s, enumerable: true, configurable: false });
  out.push(o.g);
  o.g = 8;
  out.push(o.last);
  out.push(Reflect.defineProperty(o, "g", { get: g }) ? "true" : "false");
  out.push(Reflect.defineProperty(o, "g", { get: () => 2 }) ? "true" : "false");
  out.push(Reflect.defineProperty(o, "g", { value: 9 }) ? "true" : "false");
  out.push(o.g);
  const d: any = Object.getOwnPropertyDescriptor(o, "g");
  out.push(typeof d.get, typeof d.set, d.enumerable, d.configurable, d.writable);
  return out.join("|");
}`,
  },
  {
    name: "desc-configurable-conversions", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  Object.defineProperty(o, "x", { value: 3, writable: true, enumerable: true, configurable: true });
  Object.defineProperty(o, "x", { get: () => 7, configurable: true });
  const d1: any = Object.getOwnPropertyDescriptor(o, "x");
  out.push(o.x, typeof d1.get, d1.enumerable, d1.configurable, "writable" in d1 ? 1 : 0);
  Object.defineProperty(o, "x", { value: 8, writable: true, configurable: true });
  const d2: any = Object.getOwnPropertyDescriptor(o, "x");
  out.push(o.x, d2.value, d2.writable, d2.enumerable, d2.configurable, d2.get === undefined ? 1 : 0);
  return out.join("|");
}`,
  },
  {
    name: "desc-getter-only-assign", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  Object.defineProperty(o, "x", { get: () => 5, configurable: true });
  try { o.x = 9; out.push("ok"); } catch (e: any) { out.push(e.name); }
  out.push(o.x);
  try { delete o.x; out.push("del"); } catch (e: any) { out.push(e.name); }
  out.push(Object.hasOwn(o, "x") ? 1 : 0);
  return out.join("|");
}`,
  },
  {
    name: "delete-nonconfig", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  Object.defineProperty(o, "x", { value: 1, configurable: false, writable: true, enumerable: true });
  try { const r: any = delete o.x; out.push("ok", r); } catch (e: any) { out.push(e.name); }
  out.push(o.x, Object.hasOwn(o, "x") ? 1 : 0);
  delete o.y;
  out.push(Object.hasOwn(o, "y") ? 1 : 0);
  return out.join("|");
}`,
  },
  {
    name: "extensibility-ops", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = { a: 1 };
  out.push(Object.isExtensible(o) ? 1 : 0, Object.isSealed(o) ? 1 : 0, Object.isFrozen(o) ? 1 : 0);
  Object.preventExtensions(o);
  out.push(Object.isExtensible(o) ? 1 : 0, Object.isSealed(o) ? 1 : 0, Object.isFrozen(o) ? 1 : 0);
  o.a = 2;
  out.push(o.a);
  out.push(Reflect.defineProperty(o, "b", { value: 3 }) ? "true" : "false");
  let e1 = "ok";
  try { Object.defineProperty(o, "b", { value: 3 }); } catch (e: any) { e1 = e.name; }
  out.push(e1);
  delete o.a;
  out.push(Object.hasOwn(o, "a") ? 1 : 0);
  return out.join("|");
}`,
  },
  {
    name: "seal-and-freeze", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const s: any = { a: 1, b: 2 };
  Object.seal(s);
  out.push(Object.isExtensible(s) ? 1 : 0, Object.isSealed(s) ? 1 : 0, Object.isFrozen(s) ? 1 : 0);
  s.a = 10;
  out.push(s.a);
  try { const r: any = delete s.b; out.push("ok", r); } catch (e: any) { out.push(e.name); }
  out.push(s.b, Object.hasOwn(s, "b") ? 1 : 0);
  out.push(Reflect.defineProperty(s, "c", { value: 3 }) ? "true" : "false");
  const d: any = Object.getOwnPropertyDescriptor(s, "a");
  out.push(d.writable, d.enumerable, d.configurable);
  const f: any = { x: 1 };
  Object.freeze(f);
  out.push(Object.isSealed(f) ? 1 : 0, Object.isFrozen(f) ? 1 : 0);
  try { f.x = 2; out.push("ok"); } catch (e: any) { out.push(e.name); }
  out.push(f.x);
  try { const r: any = delete f.x; out.push("ok", r); } catch (e: any) { out.push(e.name); }
  out.push(f.x, Object.hasOwn(f, "x") ? 1 : 0);
  const fd: any = Object.getOwnPropertyDescriptor(f, "x");
  out.push(fd.writable, fd.enumerable, fd.configurable);
  return out.join("|");
}`,
  },
  {
    name: "define-properties-batch", fn: "f", ts: `export function f(): any {
  const out: any = [];
  const o: any = {};
  const r = Object.defineProperties(o, {
    a: { value: 1, writable: true, enumerable: true, configurable: true },
    b: { get: () => 2, enumerable: true, configurable: true },
  });
  out.push(r === o ? 1 : 0, o.a, o.b, Object.keys(o).join(","));
  let err = "ok";
  try {
    Object.defineProperties(o, { c: { value: 3 }, d: { get: 4 } });
  } catch (e: any) { err = e.name; }
  out.push(err, Object.hasOwn(o, "c") ? 1 : 0, Object.hasOwn(o, "d") ? 1 : 0);
  return out.join("|");
}`,
  },
];
