// M6b e2e: class static fields (lazy init + read/write) + object literal accessors.
import { readFileSync, writeFileSync, mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { WASI } from 'node:wasi';
import { serializeClassMeta, serializeFields, serializeLamSynth } from './clsmeta_ser.mjs';

const args = process.argv.slice(2);
const get = (k) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : null; };
const libPath = get('--libqzvm');
if (!libPath) { console.error('usage: --libqzvm <libqzvm.wasm>'); process.exit(2); }

const wasi = new WASI({ version: 'preview1' });
const li = new WebAssembly.Instance(new WebAssembly.Module(readFileSync(libPath)),
  { wasi_snapshot_preview1: wasi.wasiImport, qz_host: { fs_read: () => 0, drain: () => 0 } });
wasi.initialize(li);
const L = li.exports, mem = L.memory;
const rt = L.qz_create(0, 0);
if (!rt) { console.error('FAIL: qz_create returned 0'); process.exit(1); }
const box = (x) => { const d = new DataView(new ArrayBuffer(8)); d.setFloat64(0, x); return d.getBigInt64(0); };
const unbox = (b) => { const d = new DataView(new ArrayBuffer(8)); d.setBigInt64(0, BigInt.asIntN(64, b)); return d.getFloat64(0); };
let failed = 0;
const chk = (l, g, w) => { const ok = Object.is(g, w); if (!ok) failed++;
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${l} = ${JSON.stringify(g)}${ok ? '' : ' want ' + JSON.stringify(w)}`); };

const { compileTS } = await import('../../src/qzvm/aot/emitter.js');
const dir = mkdtempSync(join(tmpdir(), 'qzst-'));
const tsPath = join(dir, 'c.ts'), wasmPath = join(dir, 'c.wasm');
writeFileSync(tsPath, `
class C {
  static n: number = 7;
  static inc(): number { C.n = C.n + 1; return C.n; }
}
export function statRead(): number { return C.n; }
export function statIncTwice(): number { C.inc(); return C.inc(); }
class Acc {
  private _v: number = 3;
  get v(): number { return this._v * 10; }
  set v(x: number) { this._v = x; }
}
export function accRead(): number { return new Acc().v; }
export function accWriteThenRead(): number { const a = new Acc(); a.v = 5; return a.v; }
class Keyed {
  static x: number = 5;
  static getX(): number { return this.x; }
  static setX(v: number): void { this.x = v; }
}
class KeyedSub extends Keyed {}
class Priv {
  static #n: number = 5;
  static get(): number { return this.#n; }
  static set(v: number): void { this.#n = v; }
}
const KA = class { static x: number = 4; static get(): number { return this.x; } };
export function keyedRead(): number { return Keyed.getX(); }
export function keyedDerivedRead(): number { return KeyedSub.getX(); }
export function keyedDerivedWrite(): number { Keyed.setX(3); KeyedSub.setX(9); return Keyed.x * 100 + KeyedSub.x; }
export function keyedInc(): number { KeyedSub.setX(1); KeyedSub.x++; ++KeyedSub.x; return KeyedSub.x; }
export function privRead(): number { return Priv.get(); }
export function privWriteRead(): number { Priv.set(8); return Priv.get(); }
export function aliasClassExprRead(): number { KA.x = 6; return KA.get(); }
class InBase { static sf: number = 1; static sm(): number { return 2; } static get sg(): number { return 3; } }
class InSub extends InBase {}
export function inStaticField(): number { return "sf" in InBase ? 1 : 0; }
export function inStaticMethod(): number { return "sm" in InBase ? 1 : 0; }
export function inStaticGetter(): number { return "sg" in InBase ? 1 : 0; }
export function inStaticInherited(): number { return "sf" in InSub ? 1 : 0; }
export function inStaticAbsent(): number { return "zzz" in InBase ? 1 : 0; }
export function inFnInherent(): number { return ("prototype" in InBase && "name" in InBase && "length" in InBase) ? 1 : 0; }
`);
const info = compileTS(tsPath, wasmPath, { inModuleLink: true, inModuleTableCap: L.__indirect_function_table.length });
{
  const names = info.strings, blob = names.map(n => Buffer.from(n, 'utf8'));
  const tbl = 4 + blob.length * 8;
  const base = L.alloc(tbl + blob.reduce((a, b) => a + b.length, 0) + 16);
  const v = new DataView(mem.buffer);
  v.setUint32(base, blob.length, true); let cur = base + tbl;
  blob.forEach((b, i) => { v.setUint32(base + 4 + i * 8, cur, true); v.setUint32(base + 8 + i * 8, b.length, true);
    new Uint8Array(mem.buffer, cur, b.length).set(b); cur += b.length; });
  L.__set_strtab(base);
}
if (info.trampSlots && info.lamMeta) serializeLamSynth(L, mem, info.lamMeta, info.trampSlots);
serializeClassMeta(L, mem, info.classMeta);
if (info.fields) serializeFields(L, mem, info.fields);

const prod = new WebAssembly.Module(readFileSync(wasmPath));
const qz = { memory: mem, __indirect_function_table: L.__indirect_function_table };
const missing = [];
for (const im of WebAssembly.Module.imports(prod)) {
  if (im.module !== 'qz' || im.kind !== 'function') continue;
  if (typeof L[im.name] === 'function') qz[im.name] = L[im.name];
  else missing.push(im.name);
}
if (missing.length) { console.error('FAIL: libqzvm missing primitives ' + missing.join(' ')); process.exit(1); }
const P = new WebAssembly.Instance(prod, { qz, wasi_snapshot_preview1: wasi.wasiImport }).exports;

chk('statRead() static field initial value', unbox(P.statRead()), 7);
chk('statIncTwice() static field write-back', unbox(P.statIncTwice()), 9);
chk('accRead() getter', unbox(P.accRead()), 30);
chk('accWriteThenRead() setter+getter', unbox(P.accWriteThenRead()), 50);
chk('keyedRead() postfix class static this.x (class key = clsId)', unbox(P.keyedRead()), 5);
chk('keyedDerivedRead() derived class reads parent static', unbox(P.keyedDerivedRead()), 5);
chk('keyedDerivedWrite() this.x writes to the receiver own', unbox(P.keyedDerivedWrite()), 309);
chk('keyedInc() derived class static this.x++', unbox(P.keyedInc()), 3);
chk('privRead() this.#n private static', unbox(P.privRead()), 5);
chk('privWriteRead() this.#n write then read', unbox(P.privWriteRead()), 8);
chk('aliasClassExprRead() module-level class expression static', unbox(P.aliasClassExprRead()), 6);
chk('inStaticField() "sf" in InBase', unbox(P.inStaticField()), 1);
chk('inStaticMethod() "sm" in InBase', unbox(P.inStaticMethod()), 1);
chk('inStaticGetter() "sg" in InBase', unbox(P.inStaticGetter()), 1);
chk('inStaticInherited() "sf" in InSub', unbox(P.inStaticInherited()), 1);
chk('inStaticAbsent() "zzz" in InBase', unbox(P.inStaticAbsent()), 0);
chk('inFnInherent() prototype/name/length in C', unbox(P.inFnInherent()), 1);

L.qz_destroy(rt);
if (failed) { console.error(`FAIL: ${failed} items`); process.exit(1); }
console.log('PASS: class static fields + object accessors via C-side static/accessor tables');
