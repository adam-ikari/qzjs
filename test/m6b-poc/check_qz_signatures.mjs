// QZ contract-surface check: consts.js QZ table vs the real exports of libqzvm.wasm and qzvm.js.
// A signature mismatch only blows up at link time (Import ... does not match the expected type),
// and only if the artifact really imports that primitive; parameter counts alone also miss result
// type drift (JS cannot read wasm result types from function.length). This parses the wasm type /
// import / function / export sections and checks full param + result types against the table, then
// verifies the contract version echo in both hosts matches consts.js.
// Usage: node test/m6b-poc/check_qz_signatures.mjs --libqzvm <libqzvm.wasm>
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { WASI } from 'node:wasi';

const require = createRequire(import.meta.url);
const { QZ, QZ_CONTRACT_VERSION } = require('../../src/qzvm/aot/emit/consts.js');
const { makeQzvm, QZ_CONTRACT_VERSION: JS_HOST_VERSION } = require('../../src/qzvm/aot/qzvm.js');

const args = process.argv.slice(2);
const get = (k) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : null; };
const libPath = get('--libqzvm');
if (!libPath) { console.error('usage: --libqzvm <libqzvm.wasm>'); process.exit(2); }

const bytes = new Uint8Array(readFileSync(libPath));
const VT = { 0x7f: 'i32', 0x7e: 'i64', 0x7d: 'f32', 0x7c: 'f64' };

function parseSections(buf) {
  let at = 8;
  const uleb = () => { let v = 0, shift = 0; for (;;) { const b = buf[at++]; v += (b & 0x7f) * (2 ** shift); if (!(b & 0x80)) return v; shift += 7; } };
  const name = () => { const n = uleb(); const s = Buffer.from(buf.subarray(at, at + n)).toString('utf8'); at += n; return s; };
  const vec = (fn) => { const n = uleb(); const out = []; for (let i = 0; i < n; i++) out.push(fn()); return out; };
  const types = [], funcs = [], exports = [];
  let importedFuncs = 0;
  while (at < buf.length) {
    const id = buf[at++];
    const size = uleb();
    const end = at + size;
    if (id === 1) {
      const n = uleb();
      for (let i = 0; i < n; i++) {
        if (buf[at++] !== 0x60) throw new Error('unexpected type form');
        const ps = vec(() => VT[buf[at++]]);
        const rs = vec(() => VT[buf[at++]]);
        types.push({ params: ps, results: rs });
      }
    } else if (id === 2) {
      const n = uleb();
      for (let i = 0; i < n; i++) {
        name(); name();
        const kind = buf[at++];
        if (kind === 0) { importedFuncs++; uleb(); }
        else if (kind === 1) { at++; const fl = buf[at++]; uleb(); if (fl & 1) uleb(); }
        else if (kind === 2) { const fl = buf[at++]; uleb(); if (fl & 1) uleb(); }
        else if (kind === 3) { at++; at++; }
        else throw new Error('unknown import kind ' + kind);
      }
    } else if (id === 3) {
      const n = uleb();
      for (let i = 0; i < n; i++) funcs.push(uleb());
    } else if (id === 7) {
      const n = uleb();
      for (let i = 0; i < n; i++) {
        const nm = name(), kind = buf[at++], idx = uleb();
        if (kind === 0) exports.push({ name: nm, idx });
      }
    }
    at = end;   // jump to section end: other sections are not needed
  }
  const fnType = (idx) => {
    if (idx < importedFuncs) return null;   // imported function types are not part of the QZ export surface
    return types[funcs[idx - importedFuncs]];
  };
  return { fnType, exports };
}

const { fnType, exports } = parseSections(bytes);
const exportByName = new Map(exports.map((e) => [e.name, e.idx]));
const same = (a, b) => a.length === b.length && a.every((v, i) => v === b[i]);
const errs = [];
let n = 0;
for (const [name, sig] of Object.entries(QZ)) {
  n++;
  const idx = exportByName.get(name);
  if (idx === undefined) { errs.push(`${name}: not exported`); continue; }
  const t = fnType(idx);
  if (!t) { errs.push(`${name}: exported symbol is an imported function`); continue; }
  if (!same(t.params, sig.params))
    errs.push(`${name}: contract params (${sig.params.join(',')}) vs actual (${t.params.join(',')})`);
  if (!same(t.results, sig.results))
    errs.push(`${name}: contract results (${sig.results.join(',')}) vs actual (${t.results.join(',')})`);
}

const wasi = new WASI({ version: 'preview1' });
const li = new WebAssembly.Instance(new WebAssembly.Module(readFileSync(libPath)),
  { wasi_snapshot_preview1: wasi.wasiImport, qz_host: { fs_read: () => 0, drain: () => 0 } });
wasi.initialize(li);
const L = li.exports;

// Contract version echo: consts.js (compile time), guest C host (in-module tier), JS host (standalone tier).
if (typeof L.contract_version !== 'function') errs.push('contract_version: export missing from libqzvm.wasm');
else if (L.contract_version() !== QZ_CONTRACT_VERSION)
  errs.push(`contract_version: consts.js v${QZ_CONTRACT_VERSION} vs guest host v${L.contract_version()}`);
if (JS_HOST_VERSION !== QZ_CONTRACT_VERSION)
  errs.push(`contract_version: consts.js v${QZ_CONTRACT_VERSION} vs qzvm.js host v${JS_HOST_VERSION}`);

// Standalone host must implement every primitive in the QZ table.
const jsHost = makeQzvm([]);
for (const name of Object.keys(QZ))
  if (typeof jsHost[name] !== 'function') errs.push(`${name}: missing from qzvm.js host`);

if (errs.length) {
  for (const e of errs) console.error('FAIL: ' + e);
  console.error(`FAIL: QZ contract surface (${errs.length} mismatches, ${n} signatures, contract v${QZ_CONTRACT_VERSION})`);
  process.exit(1);
}
console.log(`PASS: QZ contract surface, ${n} full signatures match libqzvm exports; contract v${QZ_CONTRACT_VERSION} echoed by consts/guest/JS hosts`);
