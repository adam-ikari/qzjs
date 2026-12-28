#!/usr/bin/env node
// Builtin-module parity driver: runs builtin-parity.cjs on Node (the oracle)
// and on qzjs through the compat layer, then diffs the two outputs line by line.
//
// Usage:
//   node examples/node-compat/builtin-parity.mjs
//   QZJS=build-modes/qzjs node examples/node-compat/builtin-parity.mjs
//
// Needs no Next build. A qzjs mock-libuv build is fine: no sockets are opened.

import { spawn } from "node:child_process";
import { existsSync, mkdtempSync, readdirSync, rmSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(scriptDir, "../..");
const qzjsBin = resolve(repoRoot, process.env.QZJS || "build/qzjs");
const esbuildBin = process.env.ESBUILD || join(repoRoot, "src/polyfill/node_modules/@esbuild/linux-x64/bin/esbuild");
const compatEntry = join(scriptDir, "index.ts");
const parityEntry = join(scriptDir, "builtin-parity.cjs");

// Real differences that are architectural limits of the host, kept visible
// instead of silently dropped.
const KNOWN = {
    "timers.phase-order": "setImmediate is a zero-delay timeout: the host loop has no check phase, so a timeout queued with it can run first",
    "process.nexttick-before-promise": "a tick queued after a promise reaction runs after it: the host has no hook between microtasks",
    "child_process.execFileSync": "node-compat simulates processes over a virtual table and never invokes a shell or host process; unknown executables exit 127",
    "child_process.exec": "node-compat simulates processes over a virtual table and never invokes a shell or host process; unknown executables exit 127",
    "child_process.spawnSync": "node-compat simulates processes over a virtual table and never invokes a shell or host process; unknown executables exit 127",
    "child_process.execSync": "node-compat simulates processes over a virtual table and never invokes a shell or host process; unknown executables exit 127",
};

function fail(message) {
    console.error(`builtin-parity: ${message}`);
    process.exit(1);
}

// A run killed with SIGKILL cannot run finally, and SIGTERM/SIGINT only clean up
// when handled -- stale qz-builtin-parity-* directories otherwise pile up in
// /tmp. Names carry the owning pid, so a later run removes those whose process
// is gone (old pid-less names are removed once they are a day old).
let cleanupDir = null;
function cleanup() {
    if (!cleanupDir) return;
    try { rmSync(cleanupDir, { recursive: true, force: true }); } catch (e) {}
    cleanupDir = null;
}
process.on("SIGTERM", () => { cleanup(); process.exit(143); });
process.on("SIGINT", () => { cleanup(); process.exit(130); });
function cleanStaleParityDirs() {
    const root = tmpdir();
    let names = [];
    try { names = readdirSync(root); } catch (e) { return; }
    for (const name of names) {
        const m = /^qz-builtin-parity-(?:(\d+)-)?/.exec(name);
        if (!m) continue;
        const dir = join(root, name);
        const pid = m[1] ? Number(m[1]) : 0;
        if (pid) {
            let alive = false;
            try { process.kill(pid, 0); alive = true; } catch (e) { alive = e.code === "EPERM"; }
            if (alive) continue;
        } else {
            let age = 0;
            try { age = Date.now() - statSync(dir).mtimeMs; } catch (e) { continue; }
            if (age < 86400000) continue;
        }
        try { rmSync(dir, { recursive: true, force: true }); } catch (e) {}
    }
}

function run(cmd, args, options = {}) {
    return new Promise((resolveRun) => {
        const env = { ...process.env, PWD: process.cwd(), ...(options.env || {}) };
        const child = spawn(cmd, args, { stdio: ["ignore", "pipe", "pipe"], ...options, env });
        let output = "";
        child.stdout.on("data", (d) => { output += d; });
        child.stderr.on("data", (d) => { output += d; });
        child.on("error", (e) => resolveRun({ code: -1, output: output + String(e) }));
        child.on("close", (code, signal) => resolveRun({ code, signal, output }));
    });
}

// Runtime noise that is not part of the parity comparison.
function clean(output) {
    return output.split("\n").filter((line) => !/^qzjs: NOTE:/.test(line) &&
        !/^\(node:\d+\)/.test(line) && !/^\(Use `node --trace-deprecation/.test(line)).join("\n").trim();
}

async function main() {
    if (!existsSync(qzjsBin)) fail(`qzjs executable not found: ${qzjsBin} (run make build first, or set QZJS=...)`);
    // Exit 77 (ctest SKIP_RETURN_CODE) when the only missing piece is esbuild:
    // a fresh clone without src/polyfill/node_modules should skip, not fail.
    if (!existsSync(esbuildBin)) {
        console.error(`builtin-parity: esbuild not found: ${esbuildBin} (run npm ci --prefix src/polyfill first, or set ESBUILD=...) - skipping`);
        process.exit(77);
    }

    const oracle = await run(process.execPath, [parityEntry]);
    if (oracle.code !== 0) fail(`Node oracle failed (exit ${oracle.code}):\n${oracle.output}`);

    cleanStaleParityDirs();
    const dir = mkdtempSync(join(tmpdir(), "qz-builtin-parity-" + process.pid + "-"));
    cleanupDir = dir;
    const bundlePath = join(dir, "parity.bundle.js");
    try {
        const harness = join(dir, "entry.cjs");
        writeFileSync(harness, `require(${JSON.stringify(compatEntry)});\nrequire(${JSON.stringify(parityEntry)});\n`);
        const bundled = await run(esbuildBin, [harness, "--bundle", "--platform=node", "--format=iife",
            `--outfile=${bundlePath}`, "--log-limit=0"]);
        if (bundled.code !== 0) fail(`esbuild failed (exit ${bundled.code}):\n${bundled.output}`);

        const actual = await run(qzjsBin, [bundlePath]);
        const want = clean(oracle.output).split("\n");
        const got = clean(actual.output).split("\n");
        const wantMap = new Map(want.map((line) => [line.slice(0, line.indexOf("=")), line]));
        let failures = 0;
        for (const line of want) {
            const name = line.slice(0, line.indexOf("="));
            const other = got.find((l) => l.startsWith(name + "="));
            if (other === line) {
                console.log(`ok   ${line}`);
            } else if (other !== undefined && other.endsWith("=SKIP")) {
                console.log(`skip ${name}: lean build (host feature compiled out)`);
            } else if (KNOWN[name]) {
                console.log(`known ${name}: ${KNOWN[name]}\n  node: ${line.slice(name.length + 1)}\n  qzjs: ${other === undefined ? "<missing>" : other.slice(name.length + 1)}`);
            } else {
                failures++;
                console.log(`FAIL ${name}\n  node: ${line.slice(name.length + 1)}\n  qzjs: ${other === undefined ? "<missing>" : other.slice(name.length + 1)}`);
            }
        }
        for (const line of got) {
            const name = line.slice(0, line.indexOf("="));
            if (!wantMap.has(name)) { failures++; console.log(`FAIL ${name} only on qzjs: ${line.slice(name.length + 1)}`); }
        }
        if (actual.code !== 0) fail(`qzjs exited with code ${actual.code}${actual.signal ? ` signal ${actual.signal}` : ""}\n${clean(actual.output)}`);
        if (failures) fail(`${failures} case(s) differ between Node and qzjs`);
        const known = want.filter((line) => KNOWN[line.slice(0, line.indexOf("="))]).length;
        console.log(`\nbuiltin-parity: OK (${want.length - known} cases match Node${known ? `, ${known} known difference` : ""})`);
    } finally {
        cleanup();
    }
}

main();
