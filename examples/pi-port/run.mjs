#!/usr/bin/env node
// pi port driver: bundles the pi CLI / agent entry together with the qzjs
// Node compat layer using esbuild, then runs the bundle on qzjs.
//
//   PI_ROOT=/path/to/node_modules node examples/pi-port/run.mjs cli --version
//   node examples/pi-port/run.mjs cli --help
//   node examples/pi-port/run.mjs agent        # one faux-provider agent turn
//   node examples/pi-port/run.mjs aot          # qzc --wasm the agent entry, run it
//
// PI_ROOT must contain @mariozechner/pi-{coding-agent,agent-core,ai,tui}.
// QZJS selects the runtime binary (default build/qzjs); QZC the AOT compiler;
// ESBUILD the bundler. The aot mode compiles with qzc --wasm and runs the
// resulting loader on QZJS; the faux-provider agent turn completes there.

import { spawnSync } from "node:child_process";
import { existsSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(scriptDir, "../..");
const piRoot = process.env.PI_ROOT || "/home/gem/.omp/plugins/node_modules";
const qzjsBin = resolve(repoRoot, process.env.QZJS || "build/qzjs");
const esbuildBin = process.env.ESBUILD || join(repoRoot, "src/polyfill/node_modules/@esbuild/linux-x64/bin/esbuild");
const buildDir = join(scriptDir, ".build");

function fail(message) {
    console.error(`pi-port: ${message}`);
    process.exit(1);
}
function fill(templatePath) {
    return readFileSync(join(scriptDir, templatePath), "utf8")
        .split("__PI_ROOT__").join(piRoot)
        .split("__REPO__").join(repoRoot);
}
function run(cmd, args, options = {}) {
    const r = spawnSync(cmd, args, { stdio: "inherit", ...options });
    if (r.error) fail(`${cmd}: ${r.error.message}`);
    return r.status === null ? -1 : r.status;
}
function bundle(entry, outfile, extraArgs = []) {
    const status = run(esbuildBin, [entry, "--bundle", "--platform=node", "--format=iife", "--log-limit=0",
        "--external:@mariozechner/clipboard", "--external:koffi", "--external:@silvia-odwyer/photon-node",
        ...extraArgs, `--outfile=${outfile}`]);
    if (status !== 0) fail(`esbuild failed (${status})`);
}
// Packages resolve from the generated entry's directory through this link.
function linkPackages() {
    const link = join(buildDir, "node_modules");
    if (!existsSync(link)) {
        mkdirSync(buildDir, { recursive: true });
        if (run("ln", ["-s", piRoot, link]) !== 0) fail(`cannot link ${piRoot}`);
    }
}

if (!existsSync(piRoot)) fail(`PI_ROOT not found: ${piRoot} (point it at the node_modules containing @mariozechner/pi-*)`);
if (!existsSync(qzjsBin)) fail(`qzjs not found: ${qzjsBin} (set QZJS=...)`);
if (!existsSync(esbuildBin)) fail(`esbuild not found: ${esbuildBin} (run npm ci --prefix src/polyfill or set ESBUILD=...)`);
mkdirSync(buildDir, { recursive: true });
linkPackages();

const mode = process.argv[2] || "cli";
const rest = process.argv.slice(3);

if (mode === "cli") {
    const entry = join(buildDir, "cli-entry.cjs");
    writeFileSync(entry, fill("cli-entry.cjs"));
    const outfile = join(buildDir, "pi-cli.bundle.js");
    bundle(entry, outfile, [
        `--define:import.meta.url="file://${piRoot}/@mariozechner/pi-coding-agent/dist/cli.js"`,
        "--define:import.meta.resolve=globalThis.__piResolve__",
    ]);
    process.exit(run(qzjsBin, [outfile, ...(rest.length ? rest : ["--version"])]));
} else if (mode === "agent") {
    const entry = join(buildDir, "agent-entry.mjs");
    writeFileSync(entry, fill("agent-entry.mjs"));
    const outfile = join(buildDir, "pi-agent.bundle.js");
    bundle(entry, outfile);
    process.exit(run(qzjsBin, [outfile]));
} else if (mode === "aot") {
    const entry = join(buildDir, "agent-entry.mjs");
    writeFileSync(entry, fill("agent-entry.mjs"));
    const outfile = join(buildDir, "pi-agent.bundle.js");
    bundle(entry, outfile);
    const aotDir = join(buildDir, "aot");
    mkdirSync(aotDir, { recursive: true });
    const qzcBin = resolve(repoRoot, process.env.QZC || "build/qzc");
    if (!existsSync(qzcBin)) fail(`qzc not found: ${qzcBin} (make qzc)`);
    if (run(qzcBin, [outfile, "--wasm", "-o", join(aotDir, "agent")]) !== 0) fail("qzc compile failed");
    process.exit(run(qzjsBin, [join(aotDir, "agent.js")], { cwd: aotDir }));
} else {
    fail(`unknown mode ${mode} (cli | agent | aot)`);
}
