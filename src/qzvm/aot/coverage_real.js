#!/usr/bin/env node
/* coverage_real.js -- measure AOT compile coverage on a real TS codebase.
 *
 * Runs compileTS independently on each .ts file and tallies: compile success / failure / first error kind.
 * This is the objective "how far from production-grade" metric -- a self-made corpus only proves known
 * paths, while a real codebase exposes uncovered syntax and semantics.
 *
 * Usage: node src/qzvm/aot/coverage_real.js <ts dir or file> [--limit N] [--top N] [--include-tests]
 *
 * Excludes tests/ and benchmarks/ by default (see the INCLUDE_TESTS comment below).
 */
"use strict";
const fs = require("fs");
const os = require("os");
const path = require("path");
const E = require("./emitter.js");

// A coverage tool's job is to explain "why did this not get into wasm", so interp attribution tracking is on by default.
process.env.QZDBG_INTERP = process.env.QZDBG_INTERP || "1";

const argv = process.argv.slice(2);
const target = argv[0];
if (!target) { console.error("usage: coverage_real.js <ts dir|file> [--limit N] [--top N] [--include-tests]"); process.exit(2); }
const argVal = (k, d) => { const i = argv.indexOf(k); return i >= 0 ? Number(argv[i + 1]) : d; };
const LIMIT = argVal("--limit", 0);
const TOP = argVal("--top", 25);

function walk(p, out) {
  const st = fs.statSync(p);
  if (st.isFile()) { if (p.endsWith(".ts") && !p.endsWith(".d.ts")) out.push(p); return; }
  for (const e of fs.readdirSync(p, { withFileTypes: true })) {
    if (e.name === "node_modules" && p !== target) continue;
    walk(path.join(p, e.name), out);
  }
  return out;
}

// Test/benchmark dirs are excluded by default: they import vitest / benchmark / node:buffer etc.,
// so failures reflect "those deps are absent", not compiler gaps. Mixing them in dilutes the
// coverage denominator into noise. Pass --include-tests to include test files.
const INCLUDE_TESTS = argv.includes("--include-tests");
const files = walk(path.resolve(target), [])
  .filter(f => INCLUDE_TESTS || !/[/\\](tests?|benchmarks?)[/\\]/.test(path.relative(path.resolve(target), f)));
const list = LIMIT ? files.slice(0, LIMIT) : files;
const dir = fs.mkdtempSync(path.join(os.tmpdir(), "qz-cov-"));
const wasm = path.join(dir, "o.wasm");

let ok = 0;
let funcs = 0, interpFuncs = 0, filesWithInterp = 0, wholeInterp = 0;
const failByKind = new Map();
const samples = new Map();
const reasonCounts = new Map();   // attribution kind → function count
const reasonDetails = new Map();  // kind → (callee/context → function count)
const reasonFiles = new Map();    // kind → set of files hit

for (const f of list) {
  try {
    const r = E.compileTS(f, wasm, {});
    ok++;
    // "Compiled" is not the same as "got into wasm": functions with no wasm channel (async/classes etc.)
    // fall back to interp (host JS copy). Reporting only the success rate would call "pipeline didn't crash"
    // "AOT coverage", so the real emission distribution must be reported too.
    const n = r.funcMeta.length;
    const ni = r.funcMeta.filter(m => m.mode === "interp").length;
    funcs += n;
    interpFuncs += ni;
    if (ni > 0) filesWithInterp++;
    if (n > 0 && ni === n) wholeInterp++;
    if (r.dbgInterp) {
      const rel = path.relative(path.resolve(target), f);
      for (const why of r.dbgInterp.values()) {
        const i = why.indexOf(":");
        const kind = i >= 0 ? why.slice(0, i) : why;
        const detail = i >= 0 ? why.slice(i + 1) : "";
        reasonCounts.set(kind, (reasonCounts.get(kind) || 0) + 1);
        if (detail) {
          if (!reasonDetails.has(kind)) reasonDetails.set(kind, new Map());
          const d = reasonDetails.get(kind);
          d.set(detail, (d.get(detail) || 0) + 1);
        }
        if (!reasonFiles.has(kind)) reasonFiles.set(kind, new Set());
        reasonFiles.get(kind).add(rel);
      }
    }
  } catch (e) {
    const msg = String((e && e.message) || e).split("\n")[0].replace(/^[^:]+:\s*/, "").trim();
    // Normalize: strip concrete identifiers/paths to group same-kind failures
    const kind = msg
      .replace(/\/[^\s:]+/g, "<path>")
      .replace(/'[^']*'/g, "'<id>'")
      .replace(/"[^"]*"/g, '"<id>"')
      .replace(/\b\d+\b/g, "N")
      .slice(0, 110);
    failByKind.set(kind, (failByKind.get(kind) || 0) + 1);
    if (!samples.has(kind)) samples.set(kind, path.relative(process.cwd(), f) + " :: " + msg.slice(0, 120));
  }
  try { fs.unlinkSync(wasm); } catch {}
}

const total = list.length;
const bad = total - ok;
console.log(`sample: ${total} .ts files (${path.resolve(target)})`);
console.log(`compiled: ${ok} (${((ok / total) * 100).toFixed(1)}%)   failed: ${bad} (${((bad / total) * 100).toFixed(1)}%)`);
const wasmFuncs = funcs - interpFuncs;
console.log(`functions emitted: ${funcs}, of which wasm ${wasmFuncs} (${funcs ? ((wasmFuncs / funcs) * 100).toFixed(1) : "0.0"}%)`
  + ` / interp ${interpFuncs} (${funcs ? ((interpFuncs / funcs) * 100).toFixed(1) : "0.0"}%)`);
console.log(`files containing interp: ${filesWithInterp} (whole-module interp: ${wholeInterp}) -- interp is a correctness fallback, not AOT coverage`);
console.log("");
const reasonSorted = [...reasonCounts.entries()].sort((a, b) => b[1] - a[1]).slice(0, TOP);
if (reasonSorted.length) {
  console.log(`top ${reasonSorted.length} interp attributions:`);
  for (const [kind, n] of reasonSorted) {
    console.log(`  ${String(n).padStart(5)}  ${kind} (${reasonFiles.get(kind).size} files)`);
    const d = reasonDetails.get(kind);
    if (d) {
      const top = [...d.entries()].sort((a, b) => b[1] - a[1]).slice(0, 3);
      console.log(`         e.g. ${top.map(([k, v]) => `${k} ×${v}`).join(", ")}`);
    }
  }
  console.log("");
}
const sorted = [...failByKind.entries()].sort((a, b) => b[1] - a[1]).slice(0, TOP);
console.log(`top ${sorted.length} failure kinds:`);
for (const [kind, n] of sorted) {
  console.log(`  ${String(n).padStart(5)}  ${kind}`);
  console.log(`         e.g. ${samples.get(kind)}`);
}

// Machine-readable summary (used by brain/aot-readiness to record the wasm ratio)
if (argv.includes("--json")) {
  console.log(JSON.stringify({
    corpus: path.resolve(target),
    files: total, compiled: ok, failed: bad,
    funcs, wasmFuncs, interpFuncs,
    wasmRatio: funcs ? +(wasmFuncs / funcs * 100).toFixed(1) : 0,
    wholeInterp,
    interpReasons: Object.fromEntries(reasonSorted),
  }));
}
