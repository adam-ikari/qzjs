"use strict";
const assert = require("assert");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { buildQzc, postQzcResult } = require("./qzc_driver.js");

const dir = fs.mkdtempSync(path.join(os.tmpdir(), "qzc-driver-"));
const input = path.join(dir, "main.ts");
fs.writeFileSync(input, `
export class Box { constructor(public value: number) {} double(): number { return this.value * 2; } }
export function main(): number { return new Box(21).double(); }
`);

try {
    const out = buildQzc(input, "main.wasm", "custom", "1.2.3");
    assert(out.wasm instanceof Uint8Array, "driver must return emitter bytes");
    assert.deepStrictEqual([...out.wasm.slice(0, 4)], [0, 97, 115, 109]);

    const meta = JSON.parse(out.meta);
    assert.strictEqual(meta.format, "qzc.meta");
    assert.strictEqual(meta.version, 1);
    assert.strictEqual(meta.entry, "main");
    assert.strictEqual(meta.module, "custom");
    assert.strictEqual(meta.moduleVersion, "1.2.3");
    assert(meta.funcs.some(f => f.name === "main"), "meta must record entry");
    assert(Array.isArray(meta.classes));
    assert(Array.isArray(meta.fields));
    assert(Array.isArray(meta.strings));
    assert(meta.imports.every(i => i.module === "qz" || i.module === "qz_host"),
           "meta must record only expected imports");

    assert(out.loader.includes('"main.wasm"'), "loader must read sibling wasm");
    assert(!out.loader.includes("__QZC_WASM_NAME__"), "loader placeholder must be replaced");
    assert(!out.loader.includes("qzvm.js"), "loader must not contain runtime JS");
    new Function(out.loader);  // syntax only

    const messages = [];
    const previousPostMessage = globalThis.postMessage;
    globalThis.postMessage = message => messages.push(message);
    try {
        const wasm = new Uint8Array(2 * 3 * 256 * 1024 + 17);
        for (let i = 0; i < wasm.length; i++) wasm[i] = i & 0xff;
        postQzcResult({ wasm, meta: '{"text":"世界"}', loader: "console.log('loader');" });
    } finally {
        globalThis.postMessage = previousPostMessage;
    }
    assert.strictEqual(messages[messages.length - 1].type, "qzc-complete");
    assert(messages.filter(m => m.type === "qzc-chunk" && m.field === "wasm").length > 1);
    for (const field of ["wasm", "meta", "loader"]) {
        const chunks = messages.filter(m => m.type === "qzc-chunk" && m.field === field);
        const bytes = Buffer.concat(chunks.map(m => Buffer.from(m.data, "base64")));
        assert.strictEqual(bytes.length, chunks[0].total);
        if (field === "wasm") assert.deepStrictEqual([...bytes.slice(0, 4)], [0, 1, 2, 3]);
        if (field === "meta") assert.strictEqual(bytes.toString("utf8"), '{"text":"世界"}');
    }
    assert(messages.filter(m => m.type === "qzc-chunk").every(m => m.data.length <= 1024 * 1024));
    console.log("PASS: qzc driver produces wasm, meta and loader");
} finally {
    fs.rmSync(dir, { recursive: true, force: true });
}
