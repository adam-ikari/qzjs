#!/usr/bin/env node
// process.exit contract: Node's process.exit is uncatchable, but the runtime
// has no JS-visible exit, so the compat layer throws a marker error and the
// qzjs CLI turns it into the real exit code. Bundles an entry that calls
// process.exit(7) and asserts qzjs exits 7 without printing the marker.
import { spawn } from "node:child_process";
import { existsSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { tempDir, cleanTempDir, installCleanup } from "./tmpdir.mjs";
import { fileURLToPath } from "node:url";

const scriptDir = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(scriptDir, "../..");
const qzjsBin = resolve(repoRoot, process.env.QZJS || "build/qzjs");
const esbuildBin = process.env.ESBUILD || join(repoRoot, "src/polyfill/node_modules/@esbuild/linux-x64/bin/esbuild");
const compatEntry = join(scriptDir, "index.ts");

function fail(message) {
    console.error(`node-compat-exit: ${message}`);
    process.exit(1);
}
function run(cmd, args, options = {}) {
    return new Promise((resolveRun) => {
        const child = spawn(cmd, args, { stdio: ["ignore", "pipe", "pipe"], ...options });
        let output = "";
        child.stdout.on("data", (d) => { output += d; });
        child.stderr.on("data", (d) => { output += d; });
        child.on("error", (e) => resolveRun({ code: -1, output: output + String(e) }));
        child.on("close", (code) => resolveRun({ code, output }));
    });
}

if (!existsSync(qzjsBin)) fail(`qzjs executable not found: ${qzjsBin} (run make build first, or set QZJS=...)`);
if (!existsSync(esbuildBin)) {
    console.error(`node-compat-exit: esbuild not found: ${esbuildBin} - skipping`);
    process.exit(77);
}
installCleanup();
const dir = tempDir("qz-compat-exit-");
try {
    const entry = join(dir, "entry.cjs");
    writeFileSync(entry, `require(${JSON.stringify(compatEntry)});\nprocess.exit(7);\n`);
    const bundle = join(dir, "bundle.js");
    const bundled = await run(esbuildBin, [entry, "--bundle", "--platform=node", "--format=iife",
        `--outfile=${bundle}`, "--log-limit=0"]);
    if (bundled.code !== 0) fail(`esbuild failed (exit ${bundled.code}):\n${bundled.output}`);
    const result = await run(qzjsBin, [bundle]);
    if (result.code !== 7) fail(`qzjs exited ${result.code}, want 7\n${result.output}`);
    if (/__QZ_EXIT__/.test(result.output)) fail(`exit marker leaked to output:\n${result.output}`);
    console.log("node-compat-exit: OK (process.exit(7) -> exit 7, no marker printed)");
} finally {
    cleanTempDir();
}
