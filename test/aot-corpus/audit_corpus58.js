module.exports = [
  { name: "p58-proto-own-keys", fn: "f", ts: `class C { m() { return 1; } get g() { return 2; } static s() { return 3; } }
export function f(): any {
  const p: any = C.prototype;
  return [Object.getOwnPropertyNames(p).join(","), Object.getOwnPropertySymbols(p).length].join("|");
}` },
  { name: "p58-proto-desc", fn: "f", ts: `class C { m() { return 1; } get g() { return 2; } }
export function f(): any {
  const p: any = C.prototype;
  const dm = Object.getOwnPropertyDescriptor(p, "m");
  const dg = Object.getOwnPropertyDescriptor(p, "g");
  return [dm.writable ? 1 : 0, dm.enumerable ? 1 : 0, dm.configurable ? 1 : 0,
    typeof dm.value, dg.enumerable ? 1 : 0, dg.configurable ? 1 : 0, typeof dg.get].join("|");
}` },
  { name: "p58-proto-constructor", fn: "f", ts: `class C {}
export function f(): any {
  const p: any = C.prototype;
  return [p.constructor === C ? 1 : 0, (new C() as any).constructor === C ? 1 : 0, Object.getOwnPropertyDescriptor(p, "constructor").enumerable ? 1 : 0].join("|");
}` },
  { name: "p58-proto-chain", fn: "f", ts: `class A {} class B extends A {}
export function f(): any {
  const pA: any = A.prototype, pB: any = B.prototype;
  return [Object.getPrototypeOf(pB) === pA ? 1 : 0, Object.getPrototypeOf(pA) === Object.prototype ? 1 : 0,
    Object.getPrototypeOf(B) === A ? 1 : 0, Object.getPrototypeOf(A) === Function.prototype ? 1 : 0].join("|");
}` },
  { name: "p58-proto-inst", fn: "f", ts: `class C { m() { return 1; } }
export function f(): any {
  const p: any = C.prototype, c: any = new C();
  return [Object.getPrototypeOf(c) === p ? 1 : 0, p.isPrototypeOf(c) ? 1 : 0].join("|");
}` },
  { name: "p58-proto-method-identity", fn: "f", ts: `class C { m() { return 1; } get g() { return 2; } }
export function f(): any {
  const p: any = C.prototype, c: any = new C();
  const dg = Object.getOwnPropertyDescriptor(p, "g");
  return [p.m === c.m ? 1 : 0, dg.get === p.m ? 1 : 0, p.g, c.g].join("|");
}` },
  { name: "p58-proto-data-assign", fn: "f", ts: `class C { m() { return 1; } }
export function f(): any {
  const p: any = C.prototype;
  p.x = 5;
  const c: any = new C();
  return [p.x, c.x, Object.getOwnPropertyDescriptor(p, "x").value, "x" in c ? 1 : 0].join("|");
}` },
  { name: "p58-proto-call", fn: "f", ts: `class C { m(a: any) { return (this as any).x + a; } }
export function f(): any {
  const p: any = C.prototype;
  const c: any = new C(); c.x = 10;
  return [typeof p.m, p.m.call(c, 3)].join("|");
}` },
  { name: "p58-proto-symbol", fn: "f", ts: `class C { [Symbol.iterator]() { return 1; } }
export function f(): any {
  const p: any = C.prototype, c: any = new C();
  return [Object.getOwnPropertySymbols(p).length, typeof p[Symbol.iterator], typeof c[Symbol.iterator], c[Symbol.iterator]()].join("|");
}` },
  { name: "p58-proto-override", fn: "f", ts: `class C { m() { return 1; } }
export function f(): any {
  const p: any = C.prototype;
  p.m = function () { return 99; };
  return [p.m === (new C()).m ? 1 : 0, (new C() as any).m()].join("|");
}` },
  { name: "p58-proto-getter-this", fn: "f", ts: `class C { x: any = 7; get g() { return this.x + 1; } }
export function f(): any {
  const p: any = C.prototype;
  const dg = Object.getOwnPropertyDescriptor(p, "g");
  return [dg.get.call({ x: 10 })].join("|");
}` },
];
