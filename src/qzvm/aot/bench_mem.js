#!/usr/bin/env node
/* bench_mem.js -- memory footprint: AOT(TS→wasm) vs interpreter(TS→JS).
 *
 * Same TS workload, two execution forms, each in its own qzjs process, taking the
 * process peak RSS via wait4's ru_maxrss (including real residency of wasm linear memory).
 *
 *   AOT  : TS → wasm(+wamrc .aot) → <prefix>.glue.js, qzjs runs the glue
 *   interp: TS with types stripped → plain JS, interpreted directly by qzjs
 *
 * Usage:
 *   node src/qzvm/aot/bench_mem.js            # use existing build/aot artifacts
 *   node src/qzvm/aot/bench_mem.js --build    # rebuild first
 * Env: QZJS=<qzjs binary> (default build/qzjs), WAMRC=<wamrc>
 */
"use strict";
const fs = require("fs");
const os = require("os");
const path = require("path");
const { execSync, spawnSync } = require("child_process");

const ROOT = path.join(__dirname, "..", "..", "..");
const OUT = path.join(ROOT, "build", "aot");
const QZJS = path.resolve(process.env.QZJS || path.join(ROOT, "build", "qzjs"));
const ts = require("./node_modules/typescript");

// Same workloads as bench_mix (numeric / object / string); small args to keep the memory curve clean
const LOADS = [
  { shim: "mix", src: "mix.ts", name: "numWork", arg: 3000 },
  { shim: "mix", src: "mix.ts", name: "objWork", arg: 30000 },
  { shim: "str", src: "strwork.ts", name: "strWork", arg: 200000 },
];

// Get the child's peak RSS via fork+wait4 (node's spawnSync cannot see ru_maxrss)
function runPeak(cmd, args, cwd) {
  const py = `
import os, sys, json, time
cmd = json.loads(sys.argv[1]); cwd = sys.argv[2]
t0 = time.time()
pid = os.fork()
if pid == 0:
    os.chdir(cwd)
    os.execvp(cmd[0], cmd)
_, st, ru = os.wait4(pid, 0)
print(json.dumps({"rss_mib": ru.ru_maxrss/1024.0, "wall": time.time()-t0, "status": st}))
`;
  const r = spawnSync("python3", ["-c", py, JSON.stringify([cmd, ...args]), cwd], { encoding: "utf8", timeout: 900000 });
  const line = (r.stdout || "").trim().split("\n").pop();
  try { return JSON.parse(line); } catch { throw new Error(`runPeak failed: ${(r.stderr || "").trim()}`); }
}

function stripTypes(tsSrc, outPath) {
  const js = ts.transpileModule(tsSrc, {
    compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.None, removeComments: true },
  }).outputText;
  fs.writeFileSync(outPath, js);
  return js;
}

function mainHook(name, arg) {
  return `
globalThis.__main = (__call) => {
  const r = __call("${name}", [${arg}]);
  console.log("${name} check=", typeof r === "string" ? r.length : r);
};`;
}

function benchAot(prefix, name, arg) {
  const glue = path.join(OUT, `${prefix}.glue.js`);
  if (!fs.existsSync(glue)) throw new Error(`missing ${glue}, run --build first`);
  const base = fs.readFileSync(glue, "utf8");
  const bak = glue + ".bak";
  fs.renameSync(glue, bak);
  try {
    fs.writeFileSync(glue, base + mainHook(name, arg));
    return runPeak(QZJS, [glue], OUT);
  } finally { fs.renameSync(bak, glue); }
}

function benchInterp(srcFile, name, arg) {
  const js = path.join(os.tmpdir(), `bench_mem_interp_${path.basename(srcFile)}.js`);
  stripTypes(fs.readFileSync(path.join(__dirname, srcFile), "utf8"), js);
  const code = fs.readFileSync(js, "utf8") + `
{ const r = ${name}(${arg}); console.log("${name} check=", typeof r === "string" ? r.length : r); }`;
  const f = path.join(os.tmpdir(), `bench_mem_run_${name}.js`);
  fs.writeFileSync(f, code);
  try { return runPeak(QZJS, [f], os.tmpdir()); }
  finally { fs.unlinkSync(f); fs.unlinkSync(js); }
}

function benchBuild() {
  const seen = new Set();
  for (const l of LOADS) {
    if (seen.has(l.shim)) continue;
    seen.add(l.shim);
    execSync(`node ${path.join(__dirname, "build.js")} build ${path.join(__dirname, l.src)} ${l.shim}`,
      { stdio: "inherit", env: process.env });
  }
}

if (process.argv.includes("--build")) benchBuild();

console.log(`qzjs: ${QZJS}`);
console.log("baseline (qzjs idle):", JSON.stringify(runPeak(QZJS, ["-e", "0"], ROOT)));
console.log("");
const rows = [];
for (const l of LOADS) {
  const a = benchAot(l.shim, l.name, l.arg);
  const i = benchInterp(l.src, l.name, l.arg);
  rows.push({ load: `${l.shim}.${l.name}(${l.arg})`, aot: a.rss_mib, interp: i.rss_mib, diff: a.rss_mib - i.rss_mib,
              aotWall: a.wall, interpWall: i.wall });
}
const pad = (s, n) => String(s).padEnd(n);
console.log(pad("load", 28) + pad("AOT RSS", 12) + pad("interp RSS", 12) + pad("diff", 10) + pad("AOT time", 12) + "interp time");
for (const r of rows) {
  console.log(pad(r.load, 28) + pad(r.aot.toFixed(1) + " MiB", 12) + pad(r.interp.toFixed(1) + " MiB", 12)
    + pad((r.diff >= 0 ? "+" : "") + r.diff.toFixed(1) + " MiB", 10)
    + pad(r.aotWall.toFixed(2) + "s", 12) + r.interpWall.toFixed(2) + "s");
}
