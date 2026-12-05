#!/usr/bin/env node
"use strict";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { performance } from "node:perf_hooks";

const args = process.argv.slice(2);
const outIndex = args.indexOf("--out");
const outFile = outIndex >= 0 ? args[outIndex + 1] : null;
const baselineIndex = args.indexOf("--baseline");
const baselineFile = baselineIndex >= 0 ? args[baselineIndex + 1] : null;
const candidateIndex = args.indexOf("--candidate");
const candidateFile = candidateIndex >= 0 ? args[candidateIndex + 1] : null;
const gate = args.includes("--gate");
if (gate && !baselineFile) {
    console.error("bench/qzc-encoder: --gate requires --baseline FILE");
    process.exit(2);
}

function applyGate(result, baselineFile) {
    const baseline = JSON.parse(fs.readFileSync(baselineFile, "utf8"));
    const checks = {
        small: result.fixtures.small.p50_ms <= baseline.fixtures.small.p50_ms * 1.05,
        literal_1m: result.fixtures.literal_1m.p50_ms <= baseline.fixtures.literal_1m.p50_ms * 0.9,
        literal_17m: result.fixtures.literal_17m.p50_ms <= baseline.fixtures.literal_17m.p50_ms * 0.9,
    };
    result.gate = {
        passed: Object.values(checks).every(Boolean),
        checks,
        ratios: Object.fromEntries(Object.keys(checks).map(name =>
            [name, Number((result.fixtures[name].p50_ms / baseline.fixtures[name].p50_ms).toFixed(4))])),
    };
    return result;
}

if (gate && candidateFile) {
    const result = applyGate(JSON.parse(fs.readFileSync(candidateFile, "utf8")), baselineFile);
    const text = JSON.stringify(result, null, 2) + "\n";
    if (outFile) fs.writeFileSync(outFile, text);
    process.stdout.write(text);
    process.exitCode = result.gate.passed ? 0 : 1;
    process.exit(process.exitCode);
}
const root = path.resolve(import.meta.dirname, "..", "..");
const qzc = process.env.QZC || path.join(root, "build-qzc-release", "qzc");
const reps = 5;

function median(values) {
    const sorted = [...values].sort((a, b) => a - b);
    return sorted[Math.floor(sorted.length / 2)];
}

function makeFixture(dir, name, source) {
    const file = path.join(dir, `${name}.ts`);
    fs.writeFileSync(file, source);
    return file;
}

function compileOnce(fixture, prefix) {
    const started = performance.now();
    execFileSync(qzc, [fixture, "-o", prefix], { stdio: ["ignore", "ignore", "pipe"] });
    return performance.now() - started;
}

function assertTwoFiles(prefix) {
    const base = path.basename(prefix);
    const dir = path.dirname(prefix);
    const files = fs.readdirSync(dir).filter(name =>
        name === `${base}.js` || name === `${base}.wasm`);
    if (files.length !== 2) {
        throw new Error(`expected exactly two output files for ${prefix}, got ${files.join(",")}`);
    }
}

const work = fs.mkdtempSync(path.join(os.tmpdir(), "qzc-encoder-bench-"));
try {
    const fixtures = {
        small: makeFixture(work, "small", `export class B { constructor(public v: number) {} double(): number { return this.v * 2; } }\nexport function main(): void { console.log(new B(21).double()); }\n`),
        literal_1m: makeFixture(work, "literal_1m", `export const v = "${"x".repeat(1024 * 1024)}";\nexport function main(): void { console.log(v.length); }\n`),
        literal_17m: makeFixture(work, "literal_17m", `export const v = "${"x".repeat(17 * 1024 * 1024)}";\nexport function main(): void { console.log(v.length); }\n`),
    };
    const result = { qzc, reps, fixtures: {} };
    for (const [name, fixture] of Object.entries(fixtures)) {
        const warmDir = path.join(work, `${name}-warm`);
        fs.mkdirSync(warmDir, { recursive: true });
        compileOnce(fixture, path.join(warmDir, "out"));

        const samples = [];
        for (let i = 0; i < reps; i++) {
            const dir = path.join(work, `${name}-${i}`);
            fs.mkdirSync(dir, { recursive: true });
            const prefix = path.join(dir, "out");
            samples.push(compileOnce(fixture, prefix));
            assertTwoFiles(prefix);
        }
        result.fixtures[name] = {
            p50_ms: Number(median(samples).toFixed(2)),
            samples_ms: samples.map(v => Number(v.toFixed(2))),
        };
    }
    const text = JSON.stringify(result, null, 2) + "\n";
    if (outFile) fs.writeFileSync(outFile, text);
    if (gate) {
        const result = applyGate(result, baselineFile);
        const gated = JSON.stringify(result, null, 2) + "\n";
        if (outFile) fs.writeFileSync(outFile, gated);
        process.stdout.write(gated);
        if (!result.gate.passed) process.exitCode = 1;
    } else {
        process.stdout.write(text);
    }
} finally {
    fs.rmSync(work, { recursive: true, force: true });
}
