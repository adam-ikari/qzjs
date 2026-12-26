// Targeted diagnosis: modInterpBindings clash check. Constructs "wasm function inc() mutates the
// module-level mutable `counter`" + "async closure readAsync() (modInterpBinding) reads the same variable".
// Expected: clash check catches it → whole module falls back to interp (single domain, no dual state) → zero drift.
// If not caught (partial), drift appears at runtime.
//   Run: node src/qzvm/aot/test_interp_shared_clash.js   (0 = clash caught/no drift; 2 = drift reproduced)
const path = require("path");
const fs = require("fs");
const os = require("os");
const E = require(path.join(__dirname, "emitter.js"));
const { makeQzvm } = require(path.join(__dirname, "qzvm.js"));

const src = `
let counter = 0;
export function inc(): number { counter++; return counter; }
export const readAsync = async (): Promise<number> => counter;
`;
const tsfile = path.join(os.tmpdir(), "qz_aot_shared_clash.ts");
const wasm = path.join(os.tmpdir(), "qz_aot_shared_clash.wasm");
fs.writeFileSync(tsfile, src + "\n");

const r = E.compileTS(tsfile, wasm, {});
const nInterp = r.funcMeta.filter(m => m.mode === "interp").length;
const wholeModule = nInterp === r.funcMeta.length && r.funcMeta.length > 0;
console.log("COMPILE:", r.funcMeta.map(m => m.name + ":" + m.mode).join(","), "modIB=" + JSON.stringify(r.modInterpBindings || []));
console.log("  whole-module interp? " + (wholeModule ? "YES (clash caught -> rollback)" : "NO (partial -> clash MISSED)"));

(async () => {
  const qz = makeQzvm(r.strings, { fields: r.fields });
  const { instance } = await WebAssembly.instantiate(fs.readFileSync(wasm), { qz });
  if (instance.exports.memory) qz.bindMem(instance.exports.memory);
  if (instance.exports.__bump) qz.bindBump(instance.exports.__bump);
  qz.bindClosures(instance.exports, r.lamMeta);
  const iNames = [...(r.funcMeta || []).filter(f => f.mode === "interp").map(f => f.name), ...(r.modInterpBindings || [])];
  const imap = iNames.length ? new Function(r.interpJs + "\nreturn { " + iNames.map(n => n + ": typeof " + n + ' === "function" ? ' + n + " : undefined").join(", ") + " };")() : {};
  if (r.interpJs) qz.bindInterp(imap);
  qz.bindClasses(instance.exports, r.classMeta);

  // inc: uses the interp copy when whole-module interp; the wasm export when partial.
  const inc = wholeModule ? imap.inc : instance.exports.inc;
  let wasmCounter = 0;
  for (let i = 0; i < 3; i++) { const v = inc(wholeModule ? undefined : qz._fromJS(0)); const n = typeof v === "bigint" ? Number(v) : v; if (Number.isFinite(n)) wasmCounter = n; }
  // readAsync: reads the interp copy. Under whole-module interp, inc and readAsync share one copy → always consistent.
  const interpCounter = await imap.readAsync();
  const drift = wasmCounter !== interpCounter && !wholeModule;
  console.log("  inc counter =", Number(wasmCounter), "| readAsync() =", interpCounter);
  if (wholeModule) { console.log("PASS: clash caught -> whole-module interp (no dual state)"); process.exit(0); }
  console.log(drift ? "FAIL: DRIFT REPRODUCED (wasm=" + wasmCounter + " vs interp=" + interpCounter + ")" : "PASS: no drift");
  process.exit(drift ? 2 : 0);
})().catch(e => { console.error("ERR:", e.message); process.exit(1); });
