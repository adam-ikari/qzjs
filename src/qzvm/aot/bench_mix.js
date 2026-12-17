#!/usr/bin/env node
/* bench_mix.js -- mixed-workload AOT performance benchmark (AOT vs the qzjs interpreter on plain JS).
 *
 * Reuses workloads already in the repo:
 *   mix.ts      : numWork (pure numeric / num fast path), objWork (tagged object loop), bigAcc (precision)
 *   strwork.ts  : strWork (tagged in-place string append)
 *
 * Each workload runs in its own child process: the in-wasm bump allocator (global0) is now reset to
 * the start by glue before every __call (no GC in statically compiled code; a call's arena usage is
 * decoupled from its duration). Out-of-bounds traps explicitly via qzs_ckmem.
 *
 * Usage:
 *   node src/qzvm/aot/bench_mix.js            # use existing build/aot/{mix,str}.glue.js
 *   node src/qzvm/aot/bench_mix.js --build    # rebuild AOT artifacts first
 *
 * Env: QZJS=<qzjs binary> (default build/dbg/qzjs); WAMRC=<wamrc> (for --build).
 */
"use strict";
const fs = require("fs");
const os = require("os");
const path = require("path");
const { execSync, spawnSync } = require("child_process");

const ROOT = path.join(__dirname, "..", "..", "..");
const OUT = path.join(ROOT, "build", "aot");
const QZJS = path.resolve(process.env.QZJS || path.join(ROOT, "build", "dbg", "qzjs"));

// Per workload: [glue prefix, export name, arg, interp fallback list]
// interp: these functions are not compiled to wasm and run on the host interpreter (`--interp`).
// strWork was once dropped from wasm because each round's `s = s + i` went through `qz.str_dup`,
// copying the whole string (Θ(n²); 200000 rounds overflowed the arena outright). After escape
// analysis was relaxed for "pure return at function end", the accumulator uses `qzs_append`
// in-place append (O(n)): measured 28ms for 200000 vs 24ms interpreted -- same tier, so it is back
// in AOT coverage. Pure numeric/object loops still go AOT (numWork 30x / objWork ~3x vs interpreter).
const LOADS = [
    { shim: "mix", name: "numWork", arg: 3000, interp: [] },
    { shim: "mix", name: "objWork", arg: 30000, interp: [] },
    { shim: "str", name: "strWork", arg: 200000, interp: [] },
];

function runQzjs(script, cwd) {
    const r = spawnSync(QZJS, [script], { encoding: "utf8", timeout: 300000, cwd });
    const line = (r.stdout || "").trim().split("\n").filter(l => l.includes("ms=")).pop();
    if (!line) throw new Error(`no result from ${path.basename(script)}: ${(r.stderr || "").trim()}`);
    return line.trim();
}

// Generate the main hook: one call + timing (the workload is itself the loop; glue resets bump per __call).
// performance.now() gives float milliseconds: Date.now is only 1ms precise, distorting fast workloads like objWork.
function mainHook(name, arg) {
    return `
globalThis.__main = function (__call) {
  const t = performance.now();
  const r = __call("${name}", [${arg}]);
  console.log("${name} ms=", (performance.now() - t).toFixed(2), "check=", typeof r === "string" ? r.length : r);
};
`;
}

// At runtime glue reads sibling .wasm/.aot by its own basename, so <prefix>.glue.js must be rewritten in place.
function benchAot() {
    const out = {};
    for (const l of LOADS) {
        const glue = path.join(OUT, `${l.shim}.glue.js`);
        if (!fs.existsSync(glue)) throw new Error(`missing ${glue}, run --build first`);
        const base = fs.readFileSync(glue, "utf8");
        const bak = glue + ".bak";
        fs.renameSync(glue, bak);
        try {
            fs.writeFileSync(glue, base + mainHook(l.name, l.arg));
            out[l.name] = runQzjs(glue, OUT);
        } finally {
            fs.renameSync(bak, glue);
        }
    }
    return out;
}

// Interpreter baseline: qzjs runs plain JS directly (same-semantics workloads)
function benchInterp() {
    const js = `
function fib(n){ if(n<2) return n; return fib(n-1)+fib(n-2); }
function numWork(it){ let s=0; for(let i=0;i<it;i++) s=s+fib(20+(i%5)); return s; }
function objWork(n){ let t=0; for(let i=0;i<n;i++){ const r={id:i,sq:i*i,tag:"r"}; t=t+r.id+r.sq; } return t; }
function strWork(n){ let s="0"; for(let i=0;i<n;i++) s=s+i; return s; }
for (const [name, fn, arg] of [["numWork",numWork,3000],["objWork",objWork,30000],["strWork",strWork,200000]]) {
  fn(arg); fn(arg);   // warmup
  const t=performance.now(); const r=fn(arg);
  console.log(name, "ms=", (performance.now()-t).toFixed(2), "check=", typeof r==="string"?r.length:r);
}
`;
    const f = path.join(os.tmpdir(), "bench_mix_interp.js");
    fs.writeFileSync(f, js);
    const r = spawnSync(QZJS, [f], { encoding: "utf8", timeout: 600000 });
    fs.unlinkSync(f);
    const out = {};
    for (const line of (r.stdout || "").trim().split("\n")) {
        const m = line.match(/^(\w+) ms= ([\d.]+) check= (\S+)/);
        if (m) out[m[1]] = line.trim();
    }
    return out;
}

// Native V8 baseline: same workloads, same semantics, run on node (real JIT) -- the upper bound for AOT.
function benchNative() {
    const js = `
function fib(n){ if(n<2) return n; return fib(n-1)+fib(n-2); }
function numWork(it){ let s=0; for(let i=0;i<it;i++) s=s+fib(20+(i%5)); return s; }
function objWork(n){ let t=0; for(let i=0;i<n;i++){ const r={id:i,sq:i*i,tag:"r"}; t=t+r.id+r.sq; } return t; }
function strWork(n){ let s="0"; for(let i=0;i<n;i++) s=s+i; return s; }
function run(name,fn,arg){ fn(arg); fn(arg); const t=performance.now(); const r=fn(arg); console.log(name,"ms=",(performance.now()-t).toFixed(2),"check=",typeof r==="string"?r.length:r); }
for (const [name,fn,arg] of [["numWork",numWork,3000],["objWork",objWork,30000],["strWork",strWork,200000]]) run(name,fn,arg);
`;
    const f = path.join(os.tmpdir(), "bench_mix_native.js");
    fs.writeFileSync(f, js);
    const r = spawnSync(process.execPath, [f], { encoding: "utf8", timeout: 600000 });
    fs.unlinkSync(f);
    const out = {};
    for (const line of (r.stdout || "").trim().split("\n")) {
        const m = line.match(/^(\w+) ms= ([\d.]+) check= (\S+)/);
        if (m) out[m[1]] = m[2];
    }
    return out;
}

(function main() {
    if (process.argv.includes("--build")) {
        // Collect the interp list of all workloads under each shim (each .ts is compiled once)
        const perShim = new Map();
        for (const l of LOADS) {
            const cur = perShim.get(l.shim) || { src: l.shim + ".ts", interp: new Set() };
            if (l.shim === "str") cur.src = "strwork.ts";
            for (const n of l.interp) cur.interp.add(n);
            perShim.set(l.shim, cur);
        }
        for (const [prefix, { src, interp }] of perShim) {
            const flag = interp.size ? ` --interp ${[...interp].join(",")}` : "";
            execSync(`node ${path.join(__dirname, "build.js")} build ${path.join(__dirname, src)} ${prefix}${flag}`,
                { stdio: "inherit", env: process.env, cwd: ROOT });
        }
    }
    console.log("qzjs:", QZJS);
    const aot = benchAot();
    const interp = benchInterp();
    const native = benchNative();
    const ms = (s) => { const m = /ms= ([\d.]+)/.exec(s || ""); return m ? Number(m[1]) : NaN; };
    console.log("\nload          AOT(qzjs)    interp(qzjs)  nativeV8(node)  AOT:interp  AOT:V8");
    for (const l of LOADS) {
        const a = ms(aot[l.name]), i = ms(interp[l.name]), n = Number(native[l.name]);
        // Speedup = rival time / AOT time: >1 = AOT faster, <1 = AOT slower
        const sp = (x) => { if (!(Number.isFinite(x) && Number.isFinite(a) && a > 0)) return "?"; const r = x / a; return r >= 1 ? r.toFixed(2) + "x faster" : "1/" + (1 / r).toFixed(1) + "x slower"; };
        console.log(`${l.name.padEnd(10)}  ${(a.toFixed(2) + "ms").padEnd(12)}  ${(i.toFixed(2) + "ms").padEnd(12)}  ${(n.toFixed(2) + "ms").padEnd(12)}  ${sp(i).padEnd(10)}  ${sp(n)}`);
    }
})();
