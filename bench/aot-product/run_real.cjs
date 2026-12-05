#!/usr/bin/env node
// Real-world workload bench for qzc.
//
// Unlike the aotp microbench, these inputs are dynamic: JSON payloads are
// selected from an array at runtime, HPACK/protobuf bytes come from RFC/test
// wire fixtures, and policy values vary per iteration.  A compiler cannot
// constant-fold the hot loops.  The same JS-valid source runs under node and
// qzjs as the interp baseline; qzc compiles it to JS+wasm and the loader runs
// it in the qzjs guest.
//
// Usage:
//   QZC=build-qzc/qzc QZJS=build-qzc-release/qzjs node bench/aot-product/run_real.cjs
//   WAMRC=/path/to/wamrc ...   # optional native AOT tier
//
// The script fails if any tier disagrees on a checksum.
"use strict";

const fs = require("fs");
const os = require("os");
const path = require("path");
const { spawnSync } = require("child_process");

const ROOT = path.resolve(__dirname, "..", "..");
const SRC = path.join(__dirname, "workloads", "real.ts");
const QZC = path.resolve(process.env.QZC || path.join(ROOT, "build-qzc", "qzc"));
const QZJS = path.resolve(process.env.QZJS || path.join(ROOT, "build-qzc-release", "qzjs"));
const WAMRC = process.env.WAMRC || "";
const TIMEOUT = 180000;
// The workload is TypeScript.  qzc consumes it directly; the node/qzjs
// baseline is the same source through the standard TypeScript transpiler.
const ts = require(path.join(ROOT, "src/qzvm/aot/node_modules/typescript"));

function run(cmd, args, cwd) {
    const r = spawnSync(cmd, args, { cwd, encoding: "utf8", timeout: TIMEOUT });
    if (r.error) throw new Error(`${path.basename(cmd)}: ${r.error.message}`);
    if (r.status !== 0) {
        throw new Error(`${path.basename(cmd)} exited ${r.status}\n${(r.stderr || r.stdout || "").slice(-2000)}`);
    }
    return (r.stdout || "") + (r.stderr || "");
}

function resultOf(stdout, label) {
    const line = (stdout || "").split("\n").filter(l => l.trim().startsWith("RESULT ")).pop();
    if (!line) throw new Error(`${label}: no RESULT line\n${(stdout || "").slice(-1200)}`);
    return JSON.parse(line.trim().slice("RESULT ".length));
}

function sourceForBaseline(src) {
    const js = ts.transpileModule(src.replace(/^export\s+/gm, ""), {
        compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.None },
    }).outputText;
    return js + "\nmain();\n";
}

function main() {
    for (const p of [SRC, QZC, QZJS]) {
        if (!fs.existsSync(p)) throw new Error(`missing ${p}`);
    }
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), "qzc-real-"));
    const ts = path.join(dir, "real.ts");
    const baseline = path.join(dir, "baseline.js");
    const prefix = path.join(dir, "qzc-real");
    const src = fs.readFileSync(SRC, "utf8");
    fs.writeFileSync(ts, src);
    fs.writeFileSync(baseline, sourceForBaseline(src));

    try {
        const t0 = Date.now();
        run(QZC, [ts, "-o", prefix], dir);
        const compileMs = Date.now() - t0;
        const loader = prefix + ".js";
        const wasm = prefix + ".wasm";
        if (!fs.existsSync(loader) || !fs.existsSync(wasm)) throw new Error("qzc did not write JS+wasm");

        const nodeOut = resultOf(run(process.execPath, [baseline], dir), "node");
        const qzjsOut = resultOf(run(QZJS, [baseline], dir), "qzjs");
        const qzcOut = resultOf(run(QZJS, [loader], dir), "qzc");

        let aotOut = null;
        if (WAMRC) {
            const aot = prefix + ".aot";
            run(WAMRC, ["-o", aot, wasm], dir);
            if (!fs.existsSync(aot)) throw new Error("wamrc did not write .aot");
            aotOut = resultOf(run(QZJS, [loader], dir), "qzc-AOT");
        }

        const byLoad = (rows, label) => {
            const m = new Map();
            for (const r of rows) {
                if (r.error) throw new Error(`${label}.${r.load}: ${r.error}`);
                m.set(r.load, r);
            }
            return m;
        };
        const maps = {
            "node": byLoad(nodeOut, "node"),
            "qzjs-interp": byLoad(qzjsOut, "qzjs-interp"),
            "qzc-wasm": byLoad(qzcOut, "qzc-wasm"),
            ...(aotOut ? { "qzc-AOT": byLoad(aotOut, "qzc-AOT") } : {}),
        };
        const loads = [...maps.node.keys()];
        for (const [tier, m] of Object.entries(maps)) {
            for (const load of loads) {
                const row = m.get(load);
                const ref = maps.node.get(load);
                if (!row || !ref) throw new Error(`${tier}.${load}: missing result`);
                if (row.check !== ref.check) {
                    throw new Error(`${tier}.${load}: check ${row.check} != node ${ref.check}`);
                }
            }
        }

        const rows = [];
        for (const load of loads) {
            const n = maps.node.get(load);
            const q = maps["qzjs-interp"].get(load);
            const z = maps["qzc-wasm"].get(load);
            const a = maps["qzc-AOT"] && maps["qzc-AOT"].get(load);
            rows.push({
                load,
                N: n.N,
                node_p50: n.p50_ms,
                qzjs_p50: q.p50_ms,
                qzc_p50: z.p50_ms,
                qzc_aot_p50: a ? a.p50_ms : "-",
                qzjs_over_qzc: +(q.p50_ms / z.p50_ms).toFixed(2),
                node_over_qzc: +(n.p50_ms / z.p50_ms).toFixed(2),
                check: z.check,
            });
        }

        console.log("\n=== qzc real workloads (dynamic data, no constant folding) ===");
        console.table(rows);
        console.log(`qzc compile: ${compileMs} ms; wasm: ${fs.statSync(wasm).size} B; loader: ${fs.statSync(loader).size} B`);
        console.log("columns: */_p50 in ms; >1 means qzc is faster");
        console.log("note: qzc chooses interp for boundary-heavy loops (see qzc.meta); jsonIngest is always auto-interp");
    } finally {
        fs.rmSync(dir, { recursive: true, force: true });
    }
}

try {
    main();
} catch (e) {
    console.error("real-bench:", e.message || e);
    process.exit(1);
}
