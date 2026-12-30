module.exports = [
  { name: "derived-cls-sealed", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  Object.defineProperty(C, "a", { configurable: false });
  Object.defineProperty(C, "length", { configurable: false });
  Object.defineProperty(C, "name", { configurable: false });
  Reflect.preventExtensions(C);
  return [Object.isSealed(C) ? 1 : 0, Object.isFrozen(C) ? 1 : 0].join("|");
}` },
  { name: "derived-cls-frozen", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  Object.defineProperty(C, "a", { configurable: false, writable: false });
  Object.defineProperty(C, "length", { configurable: false });
  Object.defineProperty(C, "name", { configurable: false });
  Reflect.preventExtensions(C);
  return [Object.isSealed(C) ? 1 : 0, Object.isFrozen(C) ? 1 : 0].join("|");
}` },
  { name: "derived-cls-prevents", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  Reflect.preventExtensions(C);
  return [Object.isExtensible(C) ? 1 : 0, Object.isSealed(C) ? 1 : 0, Object.isFrozen(C) ? 1 : 0].join("|");
}` },
  { name: "derived-cls-accessor", fn: "f", ts: `class C { static _v = 1; static get g() { return C._v; } }
export function f(): any {
  Object.defineProperty(C, "_v", { configurable: false, writable: false });
  Object.defineProperty(C, "g", { configurable: false });
  Object.defineProperty(C, "length", { configurable: false });
  Object.defineProperty(C, "name", { configurable: false });
  Reflect.preventExtensions(C);
  return [Object.isSealed(C) ? 1 : 0, Object.isFrozen(C) ? 1 : 0].join("|");
}` },
  { name: "derived-cls-method", fn: "f", ts: `class C { static m() { return 1; } }
export function f(): any {
  Object.defineProperty(C, "m", { configurable: false, writable: false });
  Object.defineProperty(C, "length", { configurable: false });
  Object.defineProperty(C, "name", { configurable: false });
  Object.preventExtensions(C);
  return [Object.isSealed(C) ? 1 : 0, Object.isFrozen(C) ? 1 : 0].join("|");
}` },
  { name: "derived-pojo-frozen", fn: "f", ts: `export function f(): any {
  const o: any = { a: 1 };
  Object.defineProperty(o, "a", { writable: false, configurable: false });
  Object.preventExtensions(o);
  return [Object.isSealed(o) ? 1 : 0, Object.isFrozen(o) ? 1 : 0].join("|");
}` },
  { name: "derived-pojo-sealed", fn: "f", ts: `export function f(): any {
  const o: any = { a: 1 };
  Object.defineProperty(o, "a", { configurable: false });
  Object.preventExtensions(o);
  return [Object.isSealed(o) ? 1 : 0, Object.isFrozen(o) ? 1 : 0].join("|");
}` },
  { name: "derived-pojo-accessor", fn: "f", ts: `export function f(): any {
  const o: any = {};
  Object.defineProperty(o, "g", { get() { return 1; }, configurable: false });
  Object.preventExtensions(o);
  return [Object.isSealed(o) ? 1 : 0, Object.isFrozen(o) ? 1 : 0, o.g].join("|");
}` },
  { name: "derived-pojo-symbol", fn: "f", ts: `export function f(): any {
  const o: any = {};
  Object.defineProperty(o, Symbol.toStringTag, { value: "S", writable: false, configurable: false });
  Object.preventExtensions(o);
  return [Object.isSealed(o) ? 1 : 0, Object.isFrozen(o) ? 1 : 0, o[Symbol.toStringTag]].join("|");
}` },
  { name: "derived-pojo-nonenum", fn: "f", ts: `export function f(): any {
  const o: any = {};
  Object.defineProperty(o, "hidden", { value: 1, enumerable: false, configurable: false, writable: false });
  Object.preventExtensions(o);
  return [Object.isSealed(o) ? 1 : 0, Object.isFrozen(o) ? 1 : 0].join("|");
}` },
  { name: "derived-inst-frozen", fn: "f", ts: `class C { x: any = 1; }
export function f(): any {
  const o: any = new C();
  Object.defineProperty(o, "x", { writable: false, configurable: false });
  Object.preventExtensions(o);
  return [Object.isSealed(o) ? 1 : 0, Object.isFrozen(o) ? 1 : 0].join("|");
}` },
  { name: "derived-pojo-extensible", fn: "f", ts: `export function f(): any {
  const o: any = { a: 1 };
  const before = [Object.isSealed(o) ? 1 : 0, Object.isFrozen(o) ? 1 : 0].join("|");
  Object.preventExtensions(o);
  return [before, Object.isSealed(o) ? 1 : 0, Object.isFrozen(o) ? 1 : 0].join("|");
}` },
  { name: "sym-read-pojo", fn: "f", ts: `export function f(): any {
  const o: any = { [Symbol.toStringTag]: "T" };
  const k: any = Symbol.toStringTag;
  return [o[Symbol.toStringTag], o[k], Object.getOwnPropertySymbols(o).length].join("|");
}` },
  { name: "sym-read-define", fn: "f", ts: `export function f(): any {
  const o: any = {};
  Object.defineProperty(o, Symbol.toStringTag, { value: "D", enumerable: true, configurable: true });
  const d = Object.getOwnPropertyDescriptor(o, Symbol.toStringTag);
  return [o[Symbol.toStringTag], d.value, d.enumerable ? 1 : 0].join("|");
}` },
  { name: "sym-read-class-desc", fn: "f", ts: `class C { static a = 1; }
export function f(): any {
  Object.defineProperty(C, Symbol.toStringTag, { value: "T", configurable: true });
  const ds = Object.getOwnPropertyDescriptors(C);
  return [ds.a && ds.a.value, ds[Symbol.toStringTag] && ds[Symbol.toStringTag].value,
    Object.keys(ds).join(",")].join("|");
}` },
  { name: "sym-read-class-method", fn: "f", ts: `class C {
  static [Symbol.toStringTag]() { return "M"; }
  static get [Symbol.species]() { return "S"; }
}
export function f(): any {
  const k: any = Symbol.toStringTag, s: any = Symbol.species;
  return [typeof C[Symbol.toStringTag], typeof C[k], C[k](), C[s]].join("|");
}` },
  { name: "sym-read-inst-getter", fn: "f", ts: `class C { get [Symbol.toStringTag]() { return "G"; } }
export function f(): any {
  const c: any = new C();
  return [c[Symbol.toStringTag], c[Symbol.toStringTag]].join("|");
}` },
  { name: "sym-read-inst-method-call", fn: "f", ts: `class C { [Symbol.toStringTag]() { return "M"; } }
export function f(): any {
  const c: any = new C();
  return [c[Symbol.toStringTag](), c[Symbol.toStringTag]()].join("|");
}` },
];
