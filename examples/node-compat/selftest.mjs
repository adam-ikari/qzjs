#!/usr/bin/env node
// Node-compat self-test driver: bundles selftest.cjs together with the
// compatibility layer using esbuild and runs it on qzjs. Fails unless the
// script prints ALL PASS and exits 0.
//
// Usage:
//   node examples/node-compat/selftest.mjs
//   QZJS=build-modes/qzjs node examples/node-compat/selftest.mjs
//
// It needs no Next build, so it also works on a mock-libuv qzjs.

import { spawn } from "node:child_process";
import { existsSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(scriptDir, "../..");
const qzjsBin = resolve(repoRoot, process.env.QZJS || "build/qzjs");
const esbuildBin = process.env.ESBUILD || join(repoRoot, "src/polyfill/node_modules/@esbuild/linux-x64/bin/esbuild");
const entry = join(scriptDir, "selftest.cjs");

function fail(message) {
    console.error(`node-compat-selftest: ${message}`);
    process.exit(1);
}

function run(cmd, args, options = {}) {
    return new Promise((resolveRun) => {
        const child = spawn(cmd, args, { stdio: ["ignore", "pipe", "pipe"], ...options });
        let output = "";
        child.stdout.on("data", (d) => { output += d; });
        child.stderr.on("data", (d) => { output += d; });
        child.on("error", (e) => resolveRun({ code: -1, output: output + String(e) }));
        child.on("close", (code, signal) => resolveRun({ code, signal, output }));
    });
}

async function main() {
    if (!existsSync(qzjsBin)) fail(`qzjs executable not found: ${qzjsBin} (run make build first, or set QZJS=...)`);
    if (!existsSync(esbuildBin)) {
        console.error(`node-compat-selftest: esbuild not found: ${esbuildBin} (run npm ci --prefix src/polyfill first, or set ESBUILD=...) - skipping`);
        process.exit(77);
    }
    const dir = mkdtempSync(join(tmpdir(), "qz-compat-selftest-"));
    const bundlePath = join(dir, "selftest.bundle.js");
    try {
        const bundled = await run(esbuildBin, [entry, "--bundle", "--platform=node", "--format=iife",
            `--outfile=${bundlePath}`, "--log-limit=0"]);
        if (bundled.code !== 0) fail(`esbuild failed (exit ${bundled.code}):\n${bundled.output}`);
        const result = await run(qzjsBin, [bundlePath]);
        const output = result.output.trimEnd();
        if (output) console.log(output);
        if (result.code !== 0) fail(`qzjs exited with code ${result.code}${result.signal ? ` signal ${result.signal}` : ""}`);
        if (!/ALL PASS/.test(output)) fail("selftest did not report ALL PASS");
        console.log("\nnode-compat-selftest: OK");
    } finally {
        rmSync(dir, { recursive: true, force: true });
    }
}

main();
