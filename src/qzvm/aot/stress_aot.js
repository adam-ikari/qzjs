#!/usr/bin/env node
/* stress_aot.js -- long-running AOT compile/run stress test (single core).
 *
 * Loop: compile the whole corpus TS→wasm + instantiate + execute + compare against the oracle,
 * repeated for several rounds. The goal is to expose failures that only appear under long
 * repetition: nondeterministic output, handle-table leaks, wasm memory growing without bound,
 * process-level crashes.
 *
 * Single core: pinned to CPU 0 with taskset (the script re-execs itself; CPU selectable via $QZ_STRESS_CPU).
 *
 * Usage:
 *   node src/qzvm/aot/stress_aot.js [--rounds N] [--minutes M] [--rss-limit MB]
 * Defaults: rounds=0 minutes=30; stops when either triggers.
 */
"use strict";
const fs = require("fs");
const os = require("os");
const path = require("path");
const { execFileSync } = require("child_process");

// ── single-core pinning: re-exec self on CPU 0 (or $QZ_STRESS_CPU) ──
if (!process.env.QZ_STRESS_PINNED) {
  const cpu = process.env.QZ_STRESS_CPU || "0";
  let st = 0;
  try {
    execFileSync("taskset", ["-c", cpu, process.execPath, __filename, ...process.argv.slice(2)], {
      stdio: "inherit", env: { ...process.env, QZ_STRESS_PINNED: "1", QZ_STRESS_CPU: cpu },
    });
  } catch (e) {
    if (typeof e.status !== "number") { console.error(`FAIL: taskset pinning to CPU ${cpu} failed: ${e.message}`); process.exit(2); }
    st = e.status;   // child exited normally with a non-zero code (diffs / rss exceeded) → pass through unchanged
  }
  process.exit(st);
}

const E = require("./emitter.js");
const { makeQzvm } = require("./qzvm.js");
const ts = require("./node_modules/typescript");

const argv = process.argv.slice(2);
const getArg = (k, d) => { const i = argv.indexOf(k); return i >= 0 ? Number(argv[i + 1]) : d; };
const MAX_ROUNDS = getArg("--rounds", 0);
const MAX_MINUTES = getArg("--minutes", 30);
const RSS_LIMIT_MB = getArg("--rss-limit", 2048);

// All corpora (audit_corpus.js + audit_corpus2..N.js)
const corpora = [];
for (let i = 1; ; i++) {
  const p = path.join(__dirname, "../../../test/aot-corpus", i === 1 ? "audit_corpus.js" : `audit_corpus${i}.js`);
  if (!fs.existsSync(p)) break;
  corpora.push({ file: path.basename(p), cases: require(p) });
}
const totalCases = corpora.reduce((a, c) => a + c.cases.length, 0);

function jsFn(src, fn) {
  const out = ts.transpileModule(src, { compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.CommonJS } }).outputText;
  const exp = {};
  new Function("exports", out)(exp);
  return exp[fn];
}
const j = (v) => { try { return JSON.stringify(v); } catch { return String(v); } };

async function runCase(c, dir, seq) {
  const file = path.join(dir, `c${seq}.ts`), wasm = path.join(dir, `c${seq}.wasm`);
  let got, aotErr = null, exp, jsErr = null;
  try {
    fs.writeFileSync(file, c.ts + "\n");
    const r = E.compileTS(file, wasm, {});
    const qz = makeQzvm(r.strings, { fields: r.fields });
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(wasm), { qz });
    if (instance.exports.memory) qz.bindMem(instance.exports.memory);
    if (instance.exports.__bump) qz.bindBump(instance.exports.__bump);
    qz.bindClosures(instance.exports, r.lamMeta);
    qz.bindClasses(instance.exports, r.classMeta);
    const m = (r.funcMeta || []).find(f => f.name === c.fn);
    if (m && m.mode === "interp") {
      // async/generator suspend semantics run on the host JS copy (same path as build.js glue)
      const rec = new Function(r.interpJs + `\nreturn typeof ${c.fn} === "function" ? ${c.fn} : undefined;`)();
      if (typeof rec !== "function") throw new Error("interp function missing: " + c.fn);
      const res = rec(...(c.args || []));
      got = res && typeof res.then === "function" ? await res : res;
    } else {
      // wasm exports are fixed arity: pad to the parameter count (num mode has no undefined → pad NaN, matching JS arithmetic with omitted args)
      const raw = (c.args || []).slice();
      const nPar = m ? m.params : raw.length;
      while (raw.length < nPar) raw.push(m && m.mode === "num" ? NaN : undefined);
      // num functions take f64 parameters: passing the tagged i64 bits (a BigInt)
      // throws "Cannot convert a BigInt value to a number" before the wasm runs.
      const args = m && m.mode === "num" ? raw.slice(0, nPar) : raw.slice(0, nPar).map(x => qz._fromJS(x));
      const res = instance.exports[c.fn](...args);
      if (qz.take_err) qz.take_err();          // host exit for cross-function throw (glue convention)
      got = m && m.mode === "num" ? res : qz._toJS(res);
    }
    fs.unlinkSync(wasm);
  } catch (e) { aotErr = "AOT:" + String(e && e.message || e).split("\n")[0].slice(0, 70); }
  try {                                        /* oracle always runs: both sides throwing counts as consistent (same criterion as audit_diff)*/
    let res = jsFn(c.ts, c.fn)(...(c.args || []));
    if (res && typeof res.then === "function") res = await res;   // async oracle: same await as AOT
    exp = res && typeof res === "object" ? JSON.parse(JSON.stringify(res)) : res;
  } catch (e) { jsErr = "JS:" + String(e && e.message || e).split("\n")[0].slice(0, 40); }
  const j = (v) => (typeof v === "number" ? (Number.isNaN(v) ? "NaN" : !isFinite(v) ? (v > 0 ? "Infinity" : "-Infinity") : (Object.is(v, -0) ? "-0" : String(v))) : JSON.stringify(v));
  /* Known gaps (corpus entry `unsupported`): AOT must fail explicitly to pass; silent wrong values still fail. */
  if (c.unsupported) return aotErr ? null : { name: c.name || c.fn, got: j(got), exp: "unsupported: " + c.unsupported };
  /* Unspecified-behavior registry (corpus entry `impldiff` + `want`): sort under a
   * contradictory comparator and call counts are not specified, so the pinned
   * deterministic value is the oracle (same contract as audit_diff). */
  if (c.impldiff) return (!aotErr && j(got) === j(c.want)) ? null
    : { name: c.name || c.fn, got: aotErr || j(got), exp: "impldiff(pinned " + j(c.want) + "): " + c.impldiff };
  const same = (aotErr || jsErr)
    ? (!!aotErr === !!jsErr)
    : (typeof got === "number" && typeof exp === "number")
      ? Object.is(got, exp) || (Number.isNaN(got) && Number.isNaN(exp))
      : j(got) === j(exp);
  return same ? null : { name: c.name || c.fn, got: aotErr || j(got), exp: jsErr || j(exp) };
}

(async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "qz-stress-"));
  const t0 = Date.now();
  const deadline = t0 + MAX_MINUTES * 60000;
  let round = 0, checked = 0, bad = 0;
  const failures = [];
  let peakRss = 0;
  console.log(`stress_aot: ${corpora.length} batches / ${totalCases} cases, single-core CPU ${process.env.QZ_STRESS_CPU}` +
    `, limits ${MAX_ROUNDS ? MAX_ROUNDS + " rounds" : ""}${MAX_ROUNDS && MAX_MINUTES ? " / " : ""}${MAX_MINUTES} minutes`);

  while (true) {
    if (MAX_ROUNDS && round >= MAX_ROUNDS) break;
    if (Date.now() > deadline) break;
    round++;
    let roundBad = 0;
    for (const { cases } of corpora) {
      for (let i = 0; i < cases.length; i++) {
        const r = await runCase(cases[i], dir, i);
        checked++;
        if (r) { bad++; roundBad++; if (failures.length < 30) failures.push({ round, ...r }); }
      }
    }
    const rss = process.memoryUsage().rss / 1048576;
    peakRss = Math.max(peakRss, rss);
    const el = ((Date.now() - t0) / 1000).toFixed(1);
    console.log(`round ${round}: ${checked} cases cumulative, diff ${bad}, this round ${roundBad}, rss ${rss.toFixed(0)}MiB, ${el}s`);
    if (rss > RSS_LIMIT_MB) { console.error(`FAIL: rss ${rss.toFixed(0)}MiB > ${RSS_LIMIT_MB}MiB (suspected leak)`); bad++; break; }
  }

  for (const f of failures) console.error(`DIFF r${f.round} ${f.name} wasm=${f.got} js=${f.exp}`);
  const el = ((Date.now() - t0) / 1000).toFixed(1);
  if (bad) { console.error(`FAIL: ${bad} inconsistent / ${checked} cases, ${round} rounds, ${el}s, peak rss ${peakRss.toFixed(0)}MiB`); process.exit(1); }
  console.log(`PASS: all ${checked} cases consistent (${round} rounds), ${el}s, peak rss ${peakRss.toFixed(0)}MiB`);
})();
