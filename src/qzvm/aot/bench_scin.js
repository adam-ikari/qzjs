#!/usr/bin/env node
/* bench_scin.js -- scientific-computing performance benchmark (AOT wasm vs qzjs interpreter vs V8 JIT).
 *
 * Workloads in scin.ts: numeric integration / matrix multiply / N-body / prime sieve / Lorenz ODE /
 * Monte Carlo π / Mandelbrot fractal.
 *
 * Usage:
 *   node src/qzvm/aot/bench_scin.js             # use existing build/aot/scin.{glue.js,wasm,aot}
 *   node src/qzvm/aot/bench_scin.js --build     # rebuild AOT artifacts first
 *
 * Env: QZJS=<qzjs binary> (default build/qzjs); WAMRC=<wamrc> (for --build).
 */
"use strict";
const fs = require("fs");
const os = require("os");
const path = require("path");
const { spawnSync } = require("child_process");

const ROOT = path.join(__dirname, "..", "..", "..");
const OUT = path.join(ROOT, "build", "aot");
const QZJS = path.resolve(process.env.QZJS || path.join(ROOT, "build", "qzjs"));

// [name, args, description]. Mode labels in descriptions are filled in dynamically from glue's
// __meta (see aotMode below). The first 7 are natural style (arrays/arrow functions); the last 4
// are pure-scalar controls.
const CASES = [
    ["integrate", [100000], "Simpson π"],
    ["matmul", [120], "120×120 matmul"],
    ["nbody", [60], "32-body gravity, 60 steps"],
    ["sieve", [200000], "prime sieve ≤2e5"],
    ["lorenz", [20000], "Lorenz RK4, 2e4 steps"],
    ["mcpi", [500000], "Monte Carlo π, 5e5 points"],
    ["mandel", [300, 200], "Mandelbrot 300×200"],
    ["nbodyNum", [60], "32-body gravity, 60 steps · scalar"],
    ["mcpiNum", [500000], "Monte Carlo π, 5e5 points · scalar"],
    ["sieveNum", [3000], "trial-division primes ≤3e3 · scalar"],
    ["matmulNum", [120], "triple tensor sum 120³ · scalar"],
];

const REPEAT = 3;   // run each workload REPEAT times and keep the best

function hookBody() {
    return `
globalThis.__main = function (__call) {
  const CASES = ${JSON.stringify(CASES)};
  for (const [n, a] of CASES) {
    let best = Infinity, val = null;
    for (let i = 0; i < ${REPEAT}; i++) {
      const t = performance.now();
      val = __call(n, a);
      const d = performance.now() - t;
      if (d < best) best = d;
    }
    console.log(n, "ms=", best.toFixed(2), "val=", typeof val === "number" ? val.toFixed(6) : val);
  }
};`;
}

function parse(stdout) {
    const out = {};
    for (const line of (stdout || "").trim().split("\n")) {
        const m = line.match(/^(\w+) ms= ([\d.]+) val= (\S+)/);
        /* Normalize val to a number: the TS/V8 side prints integers as `17984`, the C side as
         * `17984.000000`, Python may print either. Text comparison would call these differences,
         * so compare numerically. */
        if (m) out[m[1]] = { ms: parseFloat(m[2]), val: m[3], num: parseFloat(m[3]) };
    }
    return out;
}

// Extract real compile modes (num/tagged/interp) from the artifact glue's __meta; labels are no longer hardcoded.
function aotModes() {
    const glue = path.join(OUT, "scin.glue.js");
    if (!fs.existsSync(glue)) return {};
    const m = fs.readFileSync(glue, "utf8").match(/const __meta = (\[.*?\]);/);
    if (!m) return {};
    try { return Object.fromEntries(JSON.parse(m[1]).map(f => [f.name, f.mode])); } catch { return {}; }
}

// AOT: append the __main hook to the end of glue, restore afterwards.
function benchAot() {
    const glue = path.join(OUT, "scin.glue.js");
    if (!fs.existsSync(glue)) throw new Error(`missing ${glue}, run --build first`);
    const bak = glue + ".benchbak";
    fs.copyFileSync(glue, bak);
    try {
        fs.writeFileSync(glue, fs.readFileSync(bak, "utf8") + hookBody());
        const r = spawnSync(QZJS, [glue], { encoding: "utf8", cwd: OUT, timeout: 1800000 });
        if (r.status !== 0) throw new Error(`AOT failed: ${(r.stderr || "").trim().slice(0, 400)}`);
        return parse(r.stdout);
    } finally {
        fs.renameSync(bak, glue);
    }
}

// Interpreter baseline: qzjs runs plain JS directly (same-semantics workloads, type annotations stripped)
function benchInterp() {
    const js = interpSource();
    const f = path.join(os.tmpdir(), "bench_scin_interp.js");
    fs.writeFileSync(f, js);
    try {
        const r = spawnSync(QZJS, [f], { encoding: "utf8", timeout: 1800000 });
        if (r.status !== 0) throw new Error(`qzjs interpreter failed: ${(r.stderr || "").trim().slice(0, 400)}`);
        return parse(r.stdout);
    } finally {
        fs.unlinkSync(f);
    }
}

// Native V8 baseline: same source on node (real JIT), the upper bound for AOT
function benchV8() {
    const js = interpSource();
    const f = path.join(os.tmpdir(), "bench_scin_v8.js");
    fs.writeFileSync(f, js);
    try {
        const r = spawnSync(process.execPath, [f], { encoding: "utf8", timeout: 1800000 });
        return parse(r.stdout);
    } finally {
        fs.unlinkSync(f);
    }
}

// Strip TS type annotations to get plain JS runnable by V8/qzjs (including the REPEAT timing logic)
function interpSource() {
    let src = fs.readFileSync(path.join(__dirname, "scin.ts"), "utf8");
    src = src
        .replace(/^export /gm, "")
        .replace(/: number\[\]/g, "")
        .replace(/: boolean\[\]/g, "")
        .replace(/: number/g, "")
        .replace(/: void/g, "")
        .replace(/: any/g, "");
    return src + `
const CASES = ${JSON.stringify(CASES)};
for (const [n, a] of CASES) {
  const fn = eval(n);
  let best = Infinity, val = null;
  for (let i = 0; i < ${REPEAT}; i++) {
    const t = performance.now();
    val = fn(...a);
    const d = performance.now() - t;
    if (d < best) best = d;
  }
  console.log(n, "ms=", best.toFixed(2), "val=", typeof val === "number" ? val.toFixed(6) : val);
}
`;
}

function build() {
    const wamrc = process.env.WAMRC || path.join(ROOT, "deps", "wamr", "wamr-compiler", "build", "wamrc");
    const r = spawnSync(process.execPath, [path.join(__dirname, "build.js"), "build",
        path.join(__dirname, "scin.ts"), "scin"], { encoding: "utf8", env: { ...process.env, WAMRC: wamrc } });
    if (r.status !== 0) throw new Error(`build failed: ${(r.stderr || r.stdout || "").trim().slice(0, 600)}`);
}

/* CPython baseline: Python reference implementation of the same algorithms/args (bench_scin.py),
 * comparing language implementations only, with no AOT mechanism -- it shows the scale of
 * "AOT relative to a scripting-language baseline". */
function benchPython() {
    const py = process.env.PYTHON || "python3";
    const r = spawnSync(py, [path.join(__dirname, "bench_scin.py")], { encoding: "utf8", timeout: 1800000 });
    if (r.error || r.status !== 0) return {};   // skip the column if python3 is unavailable
    return parse(r.stdout);
}

/* C baseline: gcc -O2 on the same algorithms (bench_scin.c). The modulo form is already aligned
 * (floor version, an inline instruction like wasm f64.rem / V8 %, not libm fmod), so it is a
 * strictly isomorphic comparison. */
function benchC() {
    const cc = process.env.CC || "cc";
    const exe = path.join(os.tmpdir(), "bench_scin_c");
    const src = path.join(__dirname, "bench_scin.c");
    const c = spawnSync(cc, ["-O2", "-o", exe, src, "-lm"], { encoding: "utf8" });
    if (c.error || c.status !== 0) return {};
    const r = spawnSync(exe, [], { encoding: "utf8", timeout: 1800000 });
    if (r.error || r.status !== 0) return {};
    return parse(r.stdout);
}

const t0 = Date.now();
if (process.argv.includes("--build")) { console.log("> rebuilding AOT artifacts…"); build(); }
console.log(`> AOT  (${path.basename(QZJS)})…`);
const aot = benchAot();
console.log("> qzjs interpreter…");
const interp = benchInterp();
console.log("> V8 JIT (node)…");
const v8 = benchV8();
console.log("> CPython…");
const py = benchPython();
console.log("> C (gcc -O2)…");
const cc = benchC();
const modes = aotModes();
const pad = (s, n) => String(s).padEnd(n);
const padL = (s, n) => String(s).padStart(n);
const hasPy = Object.keys(py).length > 0, hasCC = Object.keys(cc).length > 0;
console.log("");
console.log(pad("load", 26) + padL("AOT ms", 9) + padL("interp ms", 9) + padL("V8 ms", 8)
    + (hasPy ? padL("CPy ms", 9) : "") + (hasCC ? padL("C ms", 8) : "")
    + padL("AOT/interp", 10) + padL("AOT/V8", 8) + "  check");
console.log("-".repeat(hasPy && hasCC ? 108 : 92));
let okAll = true;
const diverged = [];
for (const [n, a, desc] of CASES) {
    const A = aot[n], I = interp[n], V = v8[n], P = py[n], CC = cc[n];
    if (!A || !I || !V) { console.log(pad(n, 26) + "  missing result"); okAll = false; continue; }
    /* Text comparison would call `17984` and `17984.000000` different (C/Python formatting differs),
     * so compare numerically; floating point gets a 1e-12 relative tolerance (fmod vs f64.rem may differ by 1ulp). */
    const close = (x, y) => {
        if (x.num === y.num) return true;
        const scale = Math.max(Math.abs(x.num), Math.abs(y.num), 1e-300);
        return Math.abs(x.num - y.num) / scale < 1e-12;
    };
    const parts = [{ v: A, n: "AOT" }, { v: I, n: "interp" }, { v: V, n: "V8" }];
    if (P) parts.push({ v: P, n: "CPy" });
    if (CC) parts.push({ v: CC, n: "C" });
    const same = parts.every(p => close(p.v, A));
    const chk = same ? "OK" : `DIFF ${parts.map(p => p.n + "=" + p.v.val).join(" / ")}`;
    if (!same) { okAll = false; diverged.push(n); }
    console.log(
        pad(`${n} ${desc}${modes[n] ? " · " + modes[n] : ""}`, 34)
        + padL(A.ms, 9) + padL(I.ms, 9) + padL(V.ms, 8)
        + (hasPy ? padL((P ? P.ms : "-"), 9) : "") + (hasCC ? padL((CC ? CC.ms : "-"), 8) : "")
        + padL((I.ms / A.ms).toFixed(2) + "×", 10) + padL((V.ms / A.ms).toFixed(2) + "×", 8)
        + "  " + chk
    );
}
console.log("");
console.log(okAll ? "value check: all consistent" : `value check: differences (${diverged.join(", ")})`);
if (hasCC) console.log("note: all columns use the same algorithms and args; the C modulo uses the floor form (an inline instruction like wasm f64.rem), not libm fmod.");
console.log(`Wall time: ${((Date.now() - t0) / 1000).toFixed(1)}s`);
if (!okAll) process.exitCode = 1;
