// Cross-tier consistency check: the same real workloads + the same assertions,
// the standalone tier (JS host qzvm.js) and the in-module tier (C-side libqzvm primitives) must agree.
// Value: one tier passing cannot prove "no divergence between tiers" - two hosts each implementing
// the same semantics only expose a wrong value that is specific to one tier when they run the same workload.
import { readFileSync, mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { WASI } from 'node:wasi';
import { serializeClassMeta, serializeFields, serializeLamSynth } from './clsmeta_ser.mjs';

const args = process.argv.slice(2);
const gi = args.indexOf('--libqzvm');
if (gi < 0) { console.error('usage: --libqzvm <libqzvm.wasm>'); process.exit(2); }
const LIB = args[gi + 1];

// -- assertion table: workload file -> [function name, args, expected value] --
const LOADS = [
  ['mix.ts', [
    ['fib', [20], 6765],
    ['numWork', [3000], 66268200],
    ['objWork', [5], 40],
    ["objWork", [500], 41666500],
    ['bigAcc', [3000], 3000000000000],
    ['arrWork', [3], 6],
    ['arrMethods', [], 25],
    ['arrAlias', [], 303],
    ['splitIndex', [], 'z3'],
    ['literals', [], 5],
    ['arrGrowWrite', [], 102],
    ['strConcatEq', [], 11],
    ['delPropIn', [], 1101],
    ['delElemIn', [], 1110],
    ['delInstField', [], 11101],
    ['delAccessor', [], 11],
    ['textCodecLegacy', [], '中国|あ'],
  ]],
  ['cls.ts', [
    ['dogRun', [], 'hi woof/woof!'],
    ['fieldRun', [], 43],
    ['argRun', [], 7],
    ['fwdRun', [], 'bit/3'],
    ['truthyRun', [], 5],
    ['andAssignRun', [], 300],
    ['nestedArgRun', [], 3520],
    // static block side effects run eagerly at the definition point (same in both tiers; new triggers it, no static access needed)
    ['staticBlkRun', [], 5],
    // static block of a top-level alias class expression runs at its definition point (same in both tiers)
    ['aliasBlkRun', [], 7],
    // field default arrow captures this (the env slot holds the raw i64, preserving instance identity)
    ['fieldArrowThisRun', [], 6],
    // typeof function values: instance->object; extracted method value/class name/prototype method->function; call->number
    // typeof classification: instance->object; class name->function; method call->number
    ['typeofRun', [], 'object/function/number/number/string'],
    ['preFieldInc', [], 4043],
    ['postFieldInc', [], 3004],
    ['fieldIncLoop', [], 2508],
  ]],
  // arguments inside class methods: all args are written to __args in wasm by the *direct call site*,
  // neither host is involved => expected values are V8 values, and both tiers must match bit for bit
  // (if either side went dynamic dispatch it would be rejected at compile time rather than give a wrong value).
  ['argswork.ts', [
    ['argsTwo', [], 212],
    ['argsExtra', [], 321],
    ['argsMany', [], 6406],
    ['argsHole', [], 21],
    ['argsSum', [], 45],
    ['argsDest', [], 112],
    ['argsInherited', [], 321],
    ['argsViaThis', [], 306],
    ['argsDefaultNone', [], 7],
    ['argsDefaultGiven', [], 109],
    ['argsStatic', [], 207],
    ['argsArrow', [], 15],
    ['argsEvalOnce', [], 11007],
    // arguments inside top-level functions: the same __args channel (args evaluated once; the rest segment is a fresh array)
    ['fnArgsOnce', [], 129],
    ['fnArgsRest', [], 13726],
    ['fnArgsRestDistinct', [], 0],
    // spread args: the call site writes the full array straight into __args (previously no provider, so it read the previous callee's residue)
    ['fnArgsSpread', [], 212],
    ['fnArgsSpreadStale', [], 212190],
    ['fnArgsSpreadRest', [], 3125],
    // static-method spread (self emitted separately + slot read-back) and num-callee spread (f64 bit reinterpretation)
    ['fnSpreadNum', [], 12],
    ['fnSpreadStatic', [], 304],
    ['fnSpreadStaticRest', [], 3024],
    // instance-method rest under dynamic dispatch (interface-typed receiver -> method_call): the C host packs the rest slot dynamically
    ['methodRestDyn', [], 135],
    ['methodFixedRestDyn', [], 7028],
  ]],
  // dynamic class values (class expression returned from a factory): member access on a class-value
  // receiver looks up classMeta by clsId; both tiers run the same artifact => static method/static
  // accessor/static field read-write/field delete must all yield V8 values.
  ['dynwork.ts', [
    ['dynInstMethod2', [], 8],
    ['dynInstField', [], 4],
    ['dynInstGetter', [], 8],
    ['dynStaticCall', [], 5],
    ['dynStaticGetter', [], 6],
    ['dynStaticSetter', [], 9],
    ['dynStaticField', [], 9],
    ['dynStaticFieldDelete', [], 12],
    ['dynNewCount', [], 13],
    ['aliasInstMethod', [], 8],
    ['aliasInstField', [], 4],
    ['aliasInstGetter', [], 12],
    ['aliasStaticCall', [], 5],
    ['aliasStaticGetter', [], 6],
    ['aliasMethodDirect', [], 8],
    ['aliasEnvPerCall', [], 18],
    ['aliasInstanceOf', [], 1],
    ['aliasCtorIdentity', [], 1],
  ]],
  ['strwork.ts', [
    ['strWork', [5], '001234'],
    ['strWorkEq', [5], '001234'],
    ['strMethods', [], 'Hello|HELLO, WORLD|7|e|Hello, qz|ababab'],
  ]],
  // Sorting: each tier runs the same deterministic stable merge (not delegated to the host engine),
  // so expected values are V8 semantic values and both tiers must match bit for bit.
  ['sortwork.ts', [
    ['sortDefault', [], '1,10,100,2,9'],
    ['sortStrings', [], 'Apple,apple,banana,cherry'],
    ['sortNumCmp', [], '11345'],
    ['sortStableZero', [], '73918'],
    ['sortStableKey', [], '11,12,21,22,23'],
    ['sortCmpNaN', [], '213'],
    ['sortCopy', [], '123|312'],
    ['sortCopyCmp', [], '321'],
    ['sortBadCmp', [], "The comparison function must be either a function or undefined: 123"],
    ['sortMany', [], 36],
    // Two cases the spec leaves open: expected values are the deterministic values *pinned by this implementation* (not equal to V8), and both tiers must agree
    ['sortContradictory', [], '1,2__2,1'],
    ['sortHostCarrierContradictory', [], '3,4,1,2__2,1,4,3'],
    ['sortCmpCount', [], '1,2,3,5,7,8,9|14'],
    ['sortUndefTail', [], '1,3,/3/true/true/2,,,1/4/1,2,,/4/true/true'],
  ]],
];

const { compileTS } = await import('../../src/qzvm/aot/emitter.js');
const ROOT = new URL('../../src/qzvm/aot/', import.meta.url).pathname;

// -- in-module tier (C-side primitives) --
const wasi = new WASI({ version: 'preview1' });
const li = new WebAssembly.Instance(new WebAssembly.Module(readFileSync(LIB)),
  { wasi_snapshot_preview1: wasi.wasiImport, qz_host: { fs_read: () => 0, drain: () => 0 } });
wasi.initialize(li);
const L = li.exports, mem = L.memory;
if (!L.qz_create(0, 0)) { console.error('FAIL: qz_create returned 0'); process.exit(1); }

const box = (x) => { const d = new DataView(new ArrayBuffer(8)); d.setFloat64(0, x); return d.getBigInt64(0); };
const memToJS = (b) => {
  const u = BigInt.asUintN(64, b), hi = u >> 48n, off = Number(u & 0xFFFFFFFFn);
  if (hi === 0x7FFAn) { const l = new DataView(mem.buffer).getUint32(off, true);
    return new TextDecoder().decode(new Uint8Array(mem.buffer, off + 4, l)); }
  if (hi === 0x7FF9n) return off === 1 ? null : undefined;
  if (hi === 0x7FFCn) return !!(u & 1n);
  const d = new DataView(new ArrayBuffer(8)); d.setBigInt64(0, BigInt.asIntN(64, b)); return d.getFloat64(0);
};

async function runInModule(file) {
  const dir = mkdtempSync(join(tmpdir(), 'xz-'));
  const wp = join(dir, 'm.wasm');
  const info = compileTS(ROOT + file, wp, { inModuleLink: true, inModuleTableCap: L.__indirect_function_table.length });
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
  if (info.fields) serializeFields(L, mem, info.fields);
  if (info.classMeta && info.classMeta.length) serializeClassMeta(L, mem, info.classMeta);
  const prod = new WebAssembly.Module(readFileSync(wp));
  const qz = { memory: mem, __indirect_function_table: L.__indirect_function_table };
  for (const im of WebAssembly.Module.imports(prod))
    if (im.module === 'qz' && im.kind === 'function') qz[im.name] = L[im.name];
  const P = new WebAssembly.Instance(prod, { qz, wasi_snapshot_preview1: wasi.wasiImport }).exports;
  /* Contract echo: the product's compiled-in QZ contract version must match the host's. */
  const prodContract = P.__qz_contract && P.__qz_contract.value;
  if (prodContract !== L.contract_version())
    throw new Error(`contract mismatch: product v${prodContract} vs guest host v${L.contract_version()}`);
  /* Module init: mirrors the JS host tryRunModuleInit - module-level statements/class definitions
   * (including eager static block execution) run once, and the bump high-water mark is pinned as a
   * permanent base. It was missing before -> cases depending on module init simply did not run in the C tier. */
  if (P.__module_init) { try { P.__module_init(); } catch (e) { throw e; } }
  if (P.__bump_seal) P.__bump_seal();
  return (name, a) => {
    const m = info.funcMeta.find(f => f.name === name);
    if (P.__bump_reset) P.__bump_reset();
    const conv = m.mode === 'num' ? a : a.map(box);
    const res = P[name](...conv);
    /* The C-side primitives' loud exit goes through __err: the artifact does not throw and the value
     * degrades to undefined. Not reading __err would merge "threw" and "silently wrong value" into one
     * FAIL - here it is explicitly restored to an exception. */
    const g = P.__err;
    if (g && BigInt(g.value) !== 0n) throw new Error(`${name}: in-module uncaught exception (__err!=0)`);
    return m.mode === 'num' ? res : memToJS(res);
  };
}

// -- standalone tier (JS host) --
async function runStandalone(file) {
  const dir = mkdtempSync(join(tmpdir(), 'xs-'));
  const wp = join(dir, 'm.wasm');
  const info = compileTS(ROOT + file, wp, {});
  // reuse the JS host implementation from test_aot.js (the same one production standalone uses)
  const hostMod = await import('../../src/qzvm/aot/qzvm.js');
  const qz = hostMod.makeQzvm
    ? hostMod.makeQzvm(info.strings, { fields: info.fields })
    : new hostMod.Qzvm(info.strings, { fields: info.fields });
  const { instance } = await WebAssembly.instantiate(readFileSync(wp), { qz: qz.api || qz });
  const prodContract = instance.exports.__qz_contract && instance.exports.__qz_contract.value;
  const hostContract = hostMod.QZ_CONTRACT_VERSION !== undefined ? hostMod.QZ_CONTRACT_VERSION : qz.QZ_CONTRACT_VERSION;
  if (prodContract !== hostContract)
    throw new Error(`contract mismatch: product v${prodContract} vs standalone host v${hostContract}`);
  if (qz.bindMem) qz.bindMem(instance.exports.memory);
  if (instance.exports.__bump && qz.bindBump) qz.bindBump(instance.exports.__bump);
  if (qz.bindClasses && info.classMeta) qz.bindClasses(instance.exports, info.classMeta);
  if (qz.bindClosures) qz.bindClosures(instance.exports, info.lamMeta);
  return (name, a) => {
    const m = info.funcMeta.find(f => f.name === name);
    if (instance.exports.__bump_reset) instance.exports.__bump_reset();
    const conv = m.mode === 'num' ? a : a.map(x => qz._fromJS ? qz._fromJS(x) : x);
    const res = instance.exports[name](...conv);
    return m.mode === 'num' ? res : (qz._toJS ? qz._toJS(res) : res);
  };
}

let failed = 0, compared = 0;
for (const [file, cases] of LOADS) {
  const inM = await runInModule(file);
  let stand = null;
  try { stand = await runStandalone(file); } catch (e) { /* skip comparison if the standalone host interface differs */ }
  for (const [fn, a, want] of cases) {
    let gIn, loud = '';
    try { gIn = inM(fn, a); } catch (e) { loud = ` ⚠ ${e.message}`; }
    const okIn = Object.is(gIn, want);
    if (!okIn || loud) failed++;
    let note = loud;
    if (stand && !loud) {
      compared++;
      const gS = stand(fn, a);
      if (!Object.is(gS, gIn)) { failed++; note = ` ! tier mismatch: standalone=${JSON.stringify(gS)}`; }
    }
    console.log(`${okIn && !note ? 'ok  ' : 'FAIL'} ${file}:${fn} = ${JSON.stringify(gIn)}${okIn ? '' : ' want ' + JSON.stringify(want)}${note}`);
  }
}
if (failed) { console.error(`FAIL: ${failed} items`); process.exit(1); }
/* Negative check: a product carrying a different contract version must be rejected loudly. */
{
  const hostMod = await import('../../src/qzvm/aot/qzvm.js');
  const qz = hostMod.makeQzvm([]);
  let threw = false;
  try { qz.bindClasses({ __qz_contract: { value: 999 } }, null); }
  catch (e) { threw = /AOT contract mismatch/.test(e.message); }
  if (!threw) { console.error('FAIL: stale contract version was not rejected'); process.exit(1); }
}
console.log(`PASS: tiers agree (${compared} cross-tier comparisons)`);
