// In-module tier differential check: compile each TS corpus case (ES2023 explicit-undefined,
// array holes/copy methods, object key order/reflection) with the in-module emitter, run it on
// libqzvm.wasm, and compare against V8. Catches C-side materialization / key-list / POJO cache drift.
import { readFileSync, writeFileSync, mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { WASI } from 'node:wasi';
import { createRequire } from 'node:module';
import { serializeClassMeta, serializeFields, serializeLamSynth } from './clsmeta_ser.mjs';

const args = process.argv.slice(2);
const gi = args.indexOf('--libqzvm');
if (gi < 0) { console.error('usage: --libqzvm <libqzvm.wasm>'); process.exit(2); }
const LIB = args[gi + 1];

const require = createRequire(import.meta.url);
const ts = require('typescript');
const { compileTS } = await import('../../src/qzvm/aot/emitter.js');

const wasi = new WASI({ version: 'preview1' });
const li = new WebAssembly.Instance(new WebAssembly.Module(readFileSync(LIB)),
  { wasi_snapshot_preview1: wasi.wasiImport, qz_host: { fs_read: () => 0, drain: () => 0 } });
wasi.initialize(li);
const L = li.exports, mem = L.memory;
if (!L.qz_create(0, 0)) { console.error('FAIL: qz_create returned 0'); process.exit(1); }

const memToJS = (b) => {
  const u = BigInt.asUintN(64, b), hi = u >> 48n, off = Number(u & 0xFFFFFFFFn);
  if (hi === 0x7FFAn) { const l = new DataView(mem.buffer).getUint32(off, true);
    return new TextDecoder().decode(new Uint8Array(mem.buffer, off + 4, l)); }
  if (hi === 0x7FF9n) return off === 1 ? null : undefined;
  if (hi === 0x7FFCn) return !!(u & 1n);
  const d = new DataView(new ArrayBuffer(8)); d.setBigInt64(0, BigInt.asIntN(64, b)); return d.getFloat64(0);
};

const oracle = (src, fn) => {
  const out = ts.transpileModule(src, { compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.CommonJS } }).outputText;
  const exp = {};
  new Function('exports', out)(exp);
  return exp[fn]();
};

const corpus = [
  ...require('../../test/aot-corpus/audit_corpus10.js'),
  ...require('../../test/aot-corpus/audit_corpus48.js'),
  ...require('../../test/aot-corpus/audit_corpus49.js'),
  ...require('../../test/aot-corpus/audit_corpus50.js'),
  ...require('../../test/aot-corpus/audit_corpus51.js'),
  ...require('../../test/aot-corpus/audit_corpus52.js'),
  ...require('../../test/aot-corpus/audit_corpus54.js'),
  ...require('../../test/aot-corpus/audit_corpus55.js'),
  ...require('../../test/aot-corpus/audit_corpus56.js'),
  ...require('../../test/aot-corpus/audit_corpus57.js'),
  ...require('../../test/aot-corpus/audit_corpus58.js'),
  { name: 'pojo-identity', fn: 'f', ts: `export function f(): any {
  const a: any = { x: 1 }, b: any = { x: 1 };
  const m: any = new Map();
  m.set(a, "A"); m.set(b, "B");
  return m.get(a) + "," + m.get(b) + "," + m.size + "," + (a === b ? 1 : 0);
}` },
  { name: 'p60-bitwise-toint32', fn: 'f', ts: `export function f(): any {
  const out: any = [];
  out.push(-1 >>> 0, 2147483648 | 0, 4294967296 | 0, 1 << 31);
  out.push(2147483649 >> 0, 5.9 & 3.9, ~5.9, NaN | 0, Infinity | 0);
  out.push(-2147483649 >> 0, -1 << 1, 4294967297 >>> 1);
  return out.join("|");
}` },
  { name: 'p61-closure-env-isolation', fn: 'f', ts: `export function f(): any {
  function make() { let n = 0; return function () { n++; return n; }; }
  const c1 = make(), c2 = make();
  const a = c1() + "," + c1() + "," + c2();
  function makePair() {
    let n = 0;
    const inc = () => { n++; return n; };
    const get = () => n;
    return { inc: inc, get: get };
  }
  const p = makePair(); p.inc(); p.inc();
  const q = makePair();
  return a + "|" + p.get() + "|" + q.get() + "|" + p.inc();
}` },
  { name: 'p62-instanceof-parent', fn: 'f', ts: `class A { x: any = 1; }
class B extends A { y: any = 2; }
class C extends B { z: any = 3; }
class D {}
export function f(): any {
  const c = new C();
  const values: any = [
    c instanceof C, c instanceof B, c instanceof A, c instanceof D,
    new B() instanceof A, new B() instanceof C,
  ];
  return values.map((v: any) => v ? 1 : 0).join("");
}` },
  { name: 'p63-string-relational', fn: 'f', ts: `export function f(): any {
  const out: any = [];
  out.push("a" < "b" ? 1 : 0, "Z" < "a" ? 1 : 0, "10" < "9" ? 1 : 0);
  out.push("b" > "a" ? 1 : 0, "a" <= "a" ? 1 : 0, "b" >= "c" ? 1 : 0);
  out.push("\\u00e9" < "z" ? 1 : 0, "z" < "\\u00e9" ? 1 : 0);
  out.push("2" < 10 ? 1 : 0, "10" < "2" ? 1 : 0);
  return out.join("|");
}` },
  { name: 'p64-add-toprimitive', fn: 'f', ts: `class N {
  v: any;
  constructor(v: any) { this.v = v; }
  valueOf(): any { return this.v * 2; }
  toString(): any { return "N" + this.v; }
}
export function f(): any {
  const n = new N(5);
  const out: any = [];
  out.push(1 + true, "1" + true, 1 + "2", 1 + 2);
  out.push([] + 1, [1, 2] + "", {} + "");
  out.push(n + 1, "" + n, String(n));
  return out.join("|");
}` },
  { name: 'p65-array-length-forin', fn: 'f', ts: `class A { x: any = 1; }
class B extends A { y: any = 2; }
export function f(): any {
  const out: any = [];
  const a: any = [5, 1, 4, 2];
  const b: any = a.slice();
  b.length = 2;
  out.push(b.join(","));
  const c = new B();
  const keys: any = [];
  for (const k in c) keys.push(k);
  out.push(keys.sort().join(","));
  const o: any = { p: 1, q: 2 };
  const pk: any = [];
  for (const k in o) pk.push(k);
  out.push(pk.sort().join(","));
  return out.join("|");
}` },
  { name: 'p66-symbol-toprimitive', fn: 'f', ts: `class T {
  v: any;
  constructor(v: any) { this.v = v; }
  [Symbol.toPrimitive](hint: any): any { return hint === "number" ? 42 : "H" + hint; }
}
export function f(): any {
  const t = new T(1);
  const out: any = [];
  out.push(t + 0);
  out.push(\`\${t}\`);
  out.push(t == "Hdefault" ? 1 : 0);
  out.push(Number(t));
  return out.join("|");
}` },
  { name: 'p67-closure-arguments', fn: 'f', ts: `export function f(): any {
  function g() { return arguments.length + ":" + arguments[0]; }
  return g(9, 8);
}` },
  { name: 'p68-static-method-chain', fn: 'f', ts: `class M {
  static n: any = 0;
  static inc(): any { M.n++; return M; }
  static get(): any { return M.n; }
}
export function f(): any {
  const out: any = [];
  out.push(M.inc().inc().get());
  out.push(M.n);
  return out.join("|");
}` },
  { name: 'p69-json-circular', fn: 'f', ts: `export function f(): any {
  const o: any = {};
  o.self = o;
  try { JSON.stringify(o); return "threw-expected"; }
  catch (e: any) { return "caught:" + (e instanceof TypeError ? 1 : 0); }
}` },
  { name: 'p70-class-expr-typeof', fn: 'f', ts: `export function f(): any {
  const C: any = class { v: any = 10; };
  return new C().v + "|" + typeof C;
}` },
  { name: 'p71-optional-chain-receiver', fn: 'f', ts: `export function f(): any {
  const out: any = [];
  const o: any = { fn: (x: any) => x * 2, nested: { fn2: (x: any) => x + 1 } };
  out.push(o.fn?.(5), o.missing?.(5));
  out.push(o.nested?.fn2?.(10), o.missing?.fn2?.(10));
  out.push(o.fn?.(o.nested?.fn2?.(3)));
  const arr: any = [1, 2];
  out.push(arr?.[0], arr?.[5]);
  out.push(arr?.map?.((x: any) => x * 10).join(","));
  return out.join("|");
}` },
  { name: 'p72-custom-symbol-iterator', fn: 'f', ts: `export function f(): any {
  const range: any = {
    from: 1, to: 3,
    [Symbol.iterator]() {
      let cur = this.from, last = this.to;
      return { next: () => cur <= last ? { value: cur++, done: false } : { value: undefined, done: true } };
    }
  };
  const out: any = [];
  out.push([...range].join(","));
  out.push(Array.from(range).join(","));
  let sum = 0;
  for (const v of range) sum += v;
  out.push(sum);
  return out.join("|");
}` },
  { name: 'p73-spread-getters-order', fn: 'f', ts: `export function f(): any {
  let reads = 0;
  const src: any = { get a(): any { reads++; return 1; }, b: 2 };
  const copy: any = { ...src };
  const o: any = {};
  const keys: any = ["z", "y", "x"];
  for (const k of keys) o[k] = k.toUpperCase();
  delete o.y;
  o.y2 = "!";
  const { a, ...rest } = { a: 1, b: 2, c: 3 };
  const merged: any = { ...rest, d: 4 };
  return [
    reads, copy.a, copy.b, Object.keys(copy).join(","),
    Object.keys(o).join(","), JSON.stringify(o),
    a, Object.keys(rest).join(","), JSON.stringify(merged), Object.keys(merged).join(",")
  ].join("|");
}` },
  { name: 'p74-map-foreach-callback', fn: 'f', ts: `export function f(): any {
  const m: any = new Map();
  m.set("a", 1); m.set("b", 2);
  const arr: any = [];
  m.forEach((v: any, k: any) => arr.push(k + ":" + v));
  return arr.join(",");
}` },
  { name: 'p75-object-array-identity', fn: 'f', ts: `export function f(): any {
  const src: any = { n: { k: 1 }, s: "x" };
  const tgt: any = Object.assign({}, src);
  tgt.n.k = 42;
  const m: any = new Map();
  const arr: any = [1, 2];
  m.set("k", arr);
  const got: any = m.get("k");
  got.push(3);
  const holder: any = { get a(): any { return 1; }, b: 2 };
  const wrap: any = [...[holder]];
  return [
    src.n.k, tgt.n.k, src.n === tgt.n ? 1 : 0,
    JSON.stringify(m.get("k")), arr.length,
    wrap.length, wrap[0] === holder ? 1 : 0
  ].join("|");
}` },
  { name: 'p76-dynamic-rest-closure', fn: 'f', ts: `export function f(): any {
  const apply6 = (cb: any): any => cb(1, 2, 3, 4, 5, 6);
  const a = apply6((...xs: any[]) => xs.length + ":" + xs.join(""));
  const b = apply6((head: any, ...xs: any[]) => head + "|" + xs.length + ":" + xs.join(""));
  return a + "#" + b;
}` },
  { name: 'p77-nullish-property-throws', fn: 'f', ts: `export function f(): any {
  const out: any = [];
  try { (null as any).x; } catch (e: any) { out.push(e instanceof TypeError ? 1 : 0); }
  try { (undefined as any).foo = 1; } catch (e: any) { out.push(e instanceof TypeError ? 1 : 0); }
  const u: any = undefined;
  try { u.a; } catch (e: any) { out.push(e instanceof TypeError ? 1 : 0); }
  return out.join("");
}` },
  { name: 'p78-object-assign-multi', fn: 'f', ts: `export function f(): any {
  const r: any = Object.assign({}, { a: 1 }, { b: 2 }, null, undefined, { a: 3 });
  const parts: any = Object.assign({}, { a: 1 }, { b: 2 }, { c: 3 }, { d: 4 });
  return [r.a, r.b, parts.a + parts.b + parts.c + parts.d].join("|");
}` },
  { name: 'p79-object-string-spread', fn: 'f', ts: `export function f(): any {
  const s: any = { ..."xy" };
  const a: any = Object.assign({}, "xy");
  return [JSON.stringify(s), a[0], a[1], s[0]].join("|");
}` },
  { name: 'p80-dynamic-rest-small-args', fn: 'f', ts: `export function f(): any {
  const once = (fn: any): any => { let called = false, res: any; return (...xs: any[]) => { if (!called) { called = true; res = fn(...xs); } return res; }; };
  const o = once((x: any) => x * 2);
  const apply1 = (cb: any): any => cb(5);
  const apply0 = (cb: any): any => cb();
  return [o(5), o(9), apply1((...xs: any[]) => xs.length), apply0((...xs: any[]) => xs.length)].join("|");
}` },
  { name: 'p81-array-live-iterator-holes', fn: 'f', ts: `export function f(): any {
  const a: any = [1, 2, 3];
  const it = a.values();
  const out: any = [];
  out.push(it.next().value);
  a.push(4);
  out.push(it.next().value);
  out.push([...it].join(","));
  const sp: any = [...[1, , 3]];
  out.push(sp.length, sp.map((x: any) => x === undefined ? "u" : x).join(","));
  return out.join("|");
}` },
  { name: 'p82-missing-host-method-throws', fn: 'f', ts: `export function f(): any {
  const o: any = Object.create(null);
  o.a = 1;
  try { o.hasOwnProperty("a"); return "no"; }
  catch (e: any) { return e instanceof TypeError ? "throw" : "other"; }
}` },
  { name: 'p83-class-hasinstance-and-prototype', fn: 'f', ts: `export function f(): any {
  class Even { static [Symbol.hasInstance](x: any) { return typeof x === "number" && x % 2 === 0; } }
  class A {} class B extends A {}
  return [4 instanceof Even, 5 instanceof Even, B.prototype instanceof A, new B() instanceof A].join("|");
}` },
  { name: 'p84-destructure-closes-iterator', fn: 'f', ts: `export function f(): any {
  let closed = 0;
  const mk = (vals: any) => ({
    [Symbol.iterator]() {
      let i = 0;
      return {
        next: () => (i < vals.length ? { value: vals[i++], done: false } : { value: undefined, done: true }),
        return: () => { closed++; return { value: undefined, done: true }; }
      };
    }
  });
  for (const v of mk([1, 2, 3])) { if (v === 2) break; }
  const [first] = mk([9, 8]) as any;
  return [closed, first].join("|");
}` },
  { name: 'p85-bigint-huge-arithmetic', fn: 'f', ts: `export function f(): any {
  const big = 123456789012345678901234567890n;
  return [big.toString(), (big * big).toString()[0], ((big / 1000000000000n) % 1000000000n).toString()].join("|");
}` },
  { name: 'p86-reflect-construct-class', fn: 'f', ts: `export function f(): any {
  class P { a: any; b: any; constructor(a: any, b: any) { this.a = a; this.b = b; } sum() { return this.a + this.b; } }
  const obj: any = Reflect.construct(P, [3, 4]);
  return [obj.a, obj.b, obj.sum(), obj instanceof P].join("|");
}` },
  { name: 'p87-spread-accessor-object-identity', fn: 'f', ts: `export function f(): any {
  let reads = 0;
  const src: any = { get a(): any { reads++; return 1; }, b: 2 };
  const out: any = [];
  const arr: any = [...[src]];
  const copy: any = { ...src };
  return [arr.length, arr[0] === src, arr[0] === undefined, copy.a, copy.b, reads].join("|");
}` },
  { name: 'p88-instanceof-invalid-rhs-throws', fn: 'f', ts: `export function f(): any {
  class C {}
  const mark = (fn: () => any) => { try { fn(); return "no"; } catch (e: any) { return e instanceof TypeError ? "T" : "E"; } };
  return [mark(() => ({} as any) instanceof (undefined as any)), mark(() => ({} as any) instanceof (null as any)),
    mark(() => ({} as any) instanceof ({} as any)), mark(() => ({} as any) instanceof (new C() as any)),
    (new C() as any) instanceof C].join("|");
}` },
  { name: 'p89-in-arrow-prototype-false', fn: 'f', ts: `export function f(): any {
  const F = () => 1;
  const G = function () { return 1; };
  return [("prototype" in (F as any)), ("prototype" in (G as any))].join("|");
}` },
  { name: 'p90-closure-length-name-fresh', fn: 'f', ts: `export function f(): any {
  function g(a: any, b: any, c: any): any { return 0; }
  const h = (x: any) => x;
  return [g.length, h.length, g.name, h.name, g.name === "g" ? 1 : 0].join("|");
}` },
  { name: 'p91-local-class-shadows-top-level', fn: 'f', ts: `class C { m(): any { return 9; } }
function mk(): any { return class { m(): any { return 5; } }; }
export function f(): any {
  const C = mk();
  const c = new C();
  return [c.m(), new C().m(), c instanceof C].join("|");
}` },
  { name: 'p92-nested-closure-arguments-provider', fn: 'f', ts: `export function f(): any {
  const fn = function (a: number, b: number) { const g = () => arguments.length; return g(); };
  function decl(x: number) { return arguments[0] + ":" + arguments.length; }
  return fn(4, 5, 6) + "|" + decl(7, 8);
}` },
  { name: 'p93-class-method-overflow-params', fn: 'f', ts: `class C {
  m(a: any, b: any, c: any, d: any, e: any): any { return [a, b, c, d, e].join(""); }
  static s(a: any, b: any, c: any, d: any, e: any): any { return [a, b, c, d, e].join(""); }
}
export function f(): any {
  const c = new C();
  const m: any = c.m.bind(c);
  return [c.m("1", "2", "3", "4", "5"), C.s("a", "b", "c", "d", "e"), m("x", "y", "z", "w", "v")].join("|");
}` },
  { name: 'p94-class-arguments-overflow-params', fn: 'f', ts: `class C {
  m(a: any, b: any, c: any, d: any, e: any): any { return arguments.length + ":" + arguments[4]; }
}
export function f(): any { const c = new C(); return c.m(1, 2, 3, 4, 5); }` },
  { name: 'p95-nested-class-captures-and-statics', fn: 'f', ts: `export function f(): any {
  const n = 4;
  class K {
    x: any = n + 1;
    static s: any = n + 2;
    m(): any { return this.x + K.s; }
  }
  const mk = (v: number) => class { m(): any { return v + 1; } };
  const E = mk(9);
  return [new K().m(), K.s, new E().m()].join("|");
}` },
  { name: 'p96-dynamic-super-props-and-method-value', fn: 'f', ts: `export function f(): any {
  class A { v: any = 7; m(): any { return 3; } }
  const mk = (B: any) => class extends B {
    m(): any { super.v = 2; return super.v === undefined ? "u" : "d"; }
  };
  const C = mk(A);
  class D extends A { f(): any { const g = super.m; return typeof g; } }
  const c: any = new C();
  const d: any = new D();
  return c.m() + ":" + c.v + ":" + d.f();
}` },
  { name: 'p97-computed-class-method-captures', fn: 'f', ts: `export function f(): any {
  const mk = (k: string, n: number) => class {
    [k](): any { return n; }
    static [k + "S"](): any { return n + 1; }
  };
  const C = mk("go", 4);
  const c: any = new C();
  return c.go() + ":" + C.goS();
}` },
  { name: 'p98-arguments-provider-fallbacks', fn: 'f', ts: `export function f(): any {
  class C {
    m(a: any): any { return arguments.length + ":" + arguments[0]; }
    get p(): any { return arguments.length; }
  }
  const c: any = new C();
  const g = c.m;
  const r = [3];
  return g(3) + "|" + c.m(...r) + "|" + c.p;
}` },
  { name: 'p99-topfn-values-call-this-new-instanceof', fn: 'f', ts: `function Animal(this: any, name: string): void {
  this.name = name;
}
(Animal as any).prototype.speak = function () { return this.name; };
function Dog(this: any, name: string): void {
  (Animal as any).call(this, name);
}
(Dog as any).prototype = Object.create((Animal as any).prototype);
function badProto(): number { return 1; }
(badProto as any).prototype = 3;
export function f(): any {
  const d: any = new (Dog as any)("Rex");
  const inst: any = (d instanceof (Animal as any)) ? 1 : 0;
  let msg = "";
  try { ({}) instanceof (badProto as any); } catch (e: any) { msg = e.message; }
  return d.speak() + "|" + inst + "|" + msg;
}` },
  { name: 'p100-instance-setter-only', fn: 'f', ts: `class C {
  v: any = 0;
  set p(x: any) { this.v = x; }
}
export function f(): any {
  const c: any = new C();
  c.p = 7;
  return c.v;
}` },
  { name: 'p101-closure-tostring-source', fn: 'f', ts: `export function f(): any {
  const add = (x: any) => x + 1;
  return add.toString();
}` },
  { name: 'p102-iterator-close-natural-done', fn: 'f', ts: `export function f(): any {
  let closed = 0;
  const mk = (vals: any) => ({
    [Symbol.iterator]() {
      let i = 0;
      return {
        next: () => (i < vals.length ? { value: vals[i++], done: false } : { value: undefined, done: true }),
        return: () => { closed++; return { value: undefined, done: true }; }
      };
    }
  });
  for (const v of mk([1, 2, 3])) { if (v === 2) break; }
  const [first] = mk([9, 8]) as any;
  let sum = 0;
  for (const v of mk([1, 2, 3])) sum += v;
  return closed + "|" + first + "|" + sum;
}` },
  { name: 'p103-non-iterable-spread-throws', fn: 'f', ts: `export function f(): any {
  const s: any = { 0: "x", 1: "y", length: 2 };
  const mark = (fn: () => any) => { try { fn(); return "no"; } catch (e: any) { return e instanceof TypeError ? "T" : "E"; } };
  return [
    mark(() => [...s]),
    mark(() => { const [a, b] = s; return a + b; }),
    mark(() => Array.from(s).join(""))
  ].join("|");
}` },
  { name: 'p104-noncallable-new-and-primitive-write-throw', fn: 'f', ts: `export function f(): any {
  const cb: any = undefined, C: any = undefined, s: any = "abc";
  const mark = (fn: () => any) => { try { fn(); return "no"; } catch (e: any) { return e instanceof TypeError ? "T" : "E"; } };
  return [
    mark(() => cb()), mark(() => new C()), mark(() => { s[0] = "z"; return s; })
  ].join("|");
}` },
  { name: 'p105-brand-check-nonobject-throws', fn: 'f', ts: `class V { #v: any = 1; static has(x: any): any { return #v in x; } }
export function f(): any {
  const mark = (fn: () => any) => { try { fn(); return "no"; } catch (e: any) { return e instanceof TypeError ? "T" : "E"; } };
  return [mark(() => V.has(null)), mark(() => V.has(5)), V.has(new V())].join("|");
}` },
  { name: 'p106-bigint-ushr-throws', fn: 'f', ts: `export function f(): any {
  const mark = (fn: () => any) => { try { fn(); return "no"; } catch (e: any) { return e instanceof TypeError ? "T" : "E"; } };
  const a: any = 10n, b: any = 3n;
  return [mark(() => a >>> b), mark(() => a >>> 1), mark(() => String(a & b)), mark(() => String(a << b))].join("|");
}` },
  { name: 'p107-finally-pending-error-continues', fn: 'f', ts: `export function f(): any {
  const log: any = [];
  try {
    try { throw "x"; } catch (e: any) { throw "y"; } finally { log.push("f:" + (1 + 1)); log.push("g"); }
  } catch (e: any) { log.push("c:" + e); }
  return log.join("|");
}` },
  { name: 'p108-callback-throw-aborts', fn: 'f', ts: `export function f(): any {
  const log: any = [];
  try {
    [1, 2, 3, 4].forEach((x: any) => { log.push(x); if (x === 2) throw new RangeError("stop"); });
    return "no:" + log.join("");
  } catch (e: any) {
    return (e instanceof RangeError ? "R:" : "E:") + log.join("");
  }
}` },
  { name: 'p109-map-sort-reduce-callback-throw', fn: 'f', ts: `export function f(): any {
  const out: any = [];
  try { [1, 2, 3].map((x: any) => { if (x === 1) throw new RangeError("m"); return x; }); out.push("m:no"); }
  catch (e: any) { out.push("m:" + (e instanceof RangeError)); }
  try { [3, 1, 2].sort((a: any, b: any) => { if (a === 1) throw new RangeError("s"); return a - b; }); out.push("s:no"); }
  catch (e: any) { out.push("s:" + (e instanceof RangeError)); }
  try { [1, 2, 3].reduce((a: any, b: any) => { if (b === 2) throw new RangeError("r"); return a + b; }, 0); out.push("r:no"); }
  catch (e: any) { out.push("r:" + (e instanceof RangeError)); }
  return out.join("|");
}` },
  { name: 'p110-iterator-next-return-throw', fn: 'f', ts: `export function f(): any {
  const out: any = [];
  const s1: any = { [Symbol.iterator]() { let i = 0; return { next() { if (i++ === 1) throw new RangeError("n"); return { value: i, done: false }; } }; } };
  try { for (const x of s1) {} out.push("n:no"); }
  catch (e: any) { out.push("n:" + (e instanceof RangeError)); }
  const s2: any = { [Symbol.iterator]() { return { next() { return { value: 1, done: false }; }, return() { throw new RangeError("c"); } }; } };
  try { for (const x of s2) break; out.push("c:no"); }
  catch (e: any) { out.push("c:" + (e instanceof RangeError)); }
  return out.join("|");
}` },
  { name: 'p111-finally-pending-survives-calls', fn: 'f', ts: `function retOverride(): any {
  try { try { throw new RangeError("q"); } finally { return "ret"; } } catch (e: any) { return "caught"; }
}
export function f(): any {
  const log: any = [];
  const o: any = { m() { log.push("m"); return 1; } };
  try {
    try { throw new RangeError("x"); } finally { log.push("a"); o.m(); log.push("c"); }
  } catch (e: any) { log.push("caught:" + e.message); }
  log.push(retOverride());
  try { try { throw new RangeError("q"); } finally { throw new TypeError("w"); } }
  catch (e: any) { log.push((e instanceof TypeError ? "T:" : "E:") + e.message); }
  return log.join("|");
}` },
];

let fail = 0;
for (const c of corpus) {
  const dir = mkdtempSync(join(tmpdir(), 'qzsem-'));
  const tsPath = join(dir, 'c.ts'), wp = join(dir, 'c.wasm');
  writeFileSync(tsPath, c.ts + '\n');
  try {
    const info = compileTS(tsPath, wp, { inModuleLink: true, inModuleTableCap: L.__indirect_function_table.length });
    {
      const names = info.strings || [], blob = names.map(n => Buffer.from(n, 'utf8'));
      const tbl = 4 + blob.length * 8;
      const base = L.alloc(tbl + blob.reduce((a, b) => a + b.length, 0) + 16);
      const v = new DataView(mem.buffer);
      v.setUint32(base, blob.length, true); let cur = base + tbl;
      blob.forEach((b, i) => { v.setUint32(base + 4 + i * 8, cur, true); v.setUint32(base + 8 + i * 8, b.length, true);
        new Uint8Array(mem.buffer, cur, b.length).set(b); cur += b.length; });
      L.__set_strtab(base);
    }
    if (info.fields) serializeFields(L, mem, info.fields);
    if (info.classMeta && info.classMeta.length) serializeClassMeta(L, mem, info.classMeta);
    if (info.trampSlots && info.lamMeta) serializeLamSynth(L, mem, info.lamMeta, info.trampSlots);
    const prod = new WebAssembly.Module(readFileSync(wp));
    const qz = { memory: mem, __indirect_function_table: L.__indirect_function_table };
    for (const im of WebAssembly.Module.imports(prod))
      if (im.module === 'qz' && im.kind === 'function') qz[im.name] = L[im.name];
    const P = new WebAssembly.Instance(prod, { qz, wasi_snapshot_preview1: wasi.wasiImport }).exports;
    if (P.__module_init) P.__module_init();
    if (P.__bump_seal) P.__bump_seal();
    const m = info.funcMeta.find(f => f.name === c.fn);
    if (P.__bump_reset) P.__bump_reset();
    const res = P[c.fn](...(c.args || []));
    const g = P.__err;
    if (g && BigInt(g.value) !== 0n) throw new Error('__err set');
    const got = m.mode === 'num' ? res : memToJS(res);
    const want = oracle(c.ts, c.fn);
    if (JSON.stringify(got) !== JSON.stringify(want)) { fail++; console.log(`DIFF ${c.name} got=${JSON.stringify(got)} want=${JSON.stringify(want)}`); }
    else console.log(`ok ${c.name}`);
  } catch (e) { fail++; console.log(`ERR ${c.name} ${e.message}`); }
}
if (fail) { console.error(`FAIL: ${fail}/${corpus.length} in-module semantics mismatches`); process.exit(1); }
console.log(`PASS: e2e_esemantics (${corpus.length}/${corpus.length} in-module match)`);
