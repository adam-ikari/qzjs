// M6b e2e: real workload mix.ts (the repo's existing benchmark workload) run through the full in-module chain.
// Same assertions as runTagged in test_aot.js, but the host is libqzvm.wasm (C-side primitives),
// not the JS-side qzvm.js - proving the primitive layer can carry a real program, not just synthetic cases.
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

const { compileTS } = await import('../../src/qzvm/aot/emitter.js');
const dir = mkdtempSync(join(tmpdir(), 'qzmix-'));
const wasmPath = join(dir, 'mix.wasm');
// mix.ts functions are not exported -> compile the repo file directly (the emitter also emits exports for non-export functions, see funcMeta)
const info = compileTS(new URL('../../src/qzvm/aot/mix.ts', import.meta.url).pathname, wasmPath, { inModuleLink: true, inModuleTableCap: L.__indirect_function_table.length });

// strtab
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
if (info.classMeta && info.classMeta.length) serializeClassMeta(L, mem, info.classMeta);
if (info.fields) serializeFields(L, mem, info.fields);
if (info.trampSlots && info.lamMeta) serializeLamSynth(L, mem, info.lamMeta, info.trampSlots);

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

const box = (x) => { const d = new DataView(new ArrayBuffer(8)); d.setFloat64(0, x); return d.getBigInt64(0); };
const unbox = (b) => { const d = new DataView(new ArrayBuffer(8)); d.setBigInt64(0, BigInt.asIntN(64, b)); return d.getFloat64(0); };
// tagged string handle 0x7FFA|off -> JS string
const toJS = (b) => {
  const u = BigInt.asUintN(64, b), hi = u >> 48n, off = Number(u & 0xFFFFFFFFn);
  if (hi === 0x7FFAn) { const l = new DataView(mem.buffer).getUint32(off, true);
    return new TextDecoder().decode(new Uint8Array(mem.buffer, off + 4, l)); }
  if (hi === 0x7FFCn) return !!(u & 1n);
  if (hi === 0x7FF9n) return off === 1 ? null : off === 0 ? undefined : undefined;
  return unbox(b);
};
let failed = 0;
const chk = (l, got, want) => { const ok = Object.is(got, want); if (!ok) failed++;
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${l} = ${JSON.stringify(got)}${ok ? '' : ' want ' + JSON.stringify(want)}`); };

const meta = (n) => info.funcMeta.find(f => f.name === n);
const call = (n, a = []) => {
  const m = meta(n);
  if (P.__bump_reset) P.__bump_reset();
  /* num mode: wasm signature is f64 -> pass number.
   * tagged mode: signature is i64 -> must pass BigInt; numeric args are converted per the NaN-box convention. */
  const conv = m.mode === 'num' ? a : a.map(x => typeof x === 'number' ? box(x) : x);
  const res = P[n](...conv);
  /* num mode returns wasm f64 = plain number; tagged mode returns i64 bits -> decode. */
  return m.mode === 'num' ? res : toJS(res);
};

call('fib', [20]);   // warm-up (first call allocates the table entry)
chk('fib(20)', call('fib', [20]), 6765);
chk('numWork(3000)', call('numWork', [3000]), 66268200);
chk('objWork(5)', call('objWork', [5]), 40);
chk('bigAcc(3000)', call('bigAcc', [3000]), 3000000000000);
chk('arrWork(3)', call('arrWork', [3]), 6);
chk('arrGrowWrite()', call('arrGrowWrite', []), 102);
chk('strConcatEq()', call('strConcatEq', []), 11);
chk('nullArgPresence()', call('nullArgPresence', []), '2|1,,|2|xnull1');
chk('argPresenceArr()', call('argPresenceArr', []), '1,2,3|1,2,3|0|1,2,3|undefined:2|0');
chk('argPresenceVal()', call('argPresenceVal', []), '3|3|undefined|null|xundefinednull1');
chk('matchAllIter()', call('matchAllIter', []), '1|2|true');
chk('arrApplyMulti()', call('arrApplyMulti', []), '3|3,7,1,2|4,9');
chk('cbReduceRight()', call('cbReduceRight', []), 's:3:2:2:1:1:0|undefined:2');
chk('cbThisArg()', call('cbThisArg', []), '8,10|1,2');
chk('errFromHostMethod()', call('errFromHostMethod', []), 'true:RangeError');
chk('elemKeyRead()', call('elemKeyRead', []), 'function|null|7|undefined');
chk('symEq()', call('symEq', []), 'true|false');
// new Promise(executor): the executor runs synchronously with a callable resolve.
chk('promiseCtor()', call('promiseCtor', []), '7|object|function');
// setTimeout arms a host timer and returns a number id; qz_tick fires it.
chk('timerStart()', call('timerStart', []), 'number');
{
  let value = 0;
  for (let i = 0; i < 100 && value === 0; i++) { L.qz_tick(rt); value = call('timerValue', []); }
  chk('timerValue()', value, 1);
  chk('timerCleared()', call('timerCleared', []), 1);
  for (let i = 0; i < 100; i++) L.qz_tick(rt);
  chk('timerValue() after clear', call('timerValue', []), 1);
}
chk('microtaskStart()', call('microtaskStart', []), 0);
chk('immediateStart()', call('immediateStart', []), 0);
L.qz_tick(rt);
chk('microtaskValue()', call('microtaskValue', []), 1);
chk('immediateValue()', call('immediateValue', []), 1);
chk('perfNow()', call('perfNow', []), 'number|true');
chk('textCodec()', call('textCodec', []), '13|héllo 世界|3|a\uFFFDb');
chk('textCodecLegacy()', call('textCodecLegacy', []), '中国|あ');
chk('builtinCapture(2)', call('builtinCapture', [2]), 3);
chk('builtinCapture(9)', call('builtinCapture', [9]), 9);

L.qz_destroy(rt);
if (failed) { console.error(`FAIL: ${failed} items`); process.exit(1); }
console.log('PASS: real workload mix.ts end to end via in-module tier (C-side primitives)');
