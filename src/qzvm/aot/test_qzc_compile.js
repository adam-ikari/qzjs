"use strict";
const assert = require("assert");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { compileTS } = require("./emitter.js");

const dir = fs.mkdtempSync(path.join(os.tmpdir(), "qzc-compile-"));
const input = path.join(dir, "main.ts");
const output = path.join(dir, "main.wasm");
fs.writeFileSync(input, "export function add(a: number, b: number) { return a + b; }\nexport function main() { return add(2, 3); }\n");

try {
    const memory = compileTS(input, null, {
        inModuleLink: true,
        compilerOptions: { noLib: true },
    });
    assert(memory.wasm instanceof Uint8Array, "compileTS must return wasm bytes");
    assert.deepStrictEqual([...memory.wasm.slice(0, 4)], [0, 97, 115, 109]);
    assert(!fs.existsSync(output), "null output must not write a file");

    const disk = compileTS(input, output, {
        inModuleLink: true,
        compilerOptions: { noLib: true },
    });
    assert(disk.wasm instanceof Uint8Array, "disk compile must also return bytes");
    assert.deepStrictEqual(disk.wasm, memory.wasm, "memory and disk bytes must match");
    assert.deepStrictEqual(fs.readFileSync(output), Buffer.from(memory.wasm));

    const largeInput = path.join(dir, "large.ts");
    fs.writeFileSync(largeInput, `export const payload = "${"x".repeat(1024 * 1024)}";\nexport function main() { return payload.length; }\n`);
    const large = compileTS(largeInput, null, {
        inModuleLink: true,
        compilerOptions: { noLib: true },
    });
    assert(large.wasm.length > 1024 * 1024, "large literals must survive wasm serialization");
    const { buildQzc } = require("./qzc_driver.js");
    globalThis.__native__ = { fsReadSync: f => fs.readFileSync(f, "utf8") };
    const jsonInput = path.join(dir, "json.ts");
    fs.writeFileSync(jsonInput, `function jsonWork(n: number): number {
  let t = 0;
  for (let i = 0; i < n; i++) {
    const o = JSON.parse('{"x":1}');
    t = t + o.x;
  }
  return t;
}
export function main() { return jsonWork(3); }
`);
    const qzc = buildQzc(jsonInput, "main.wasm", "json", null);
    const qzcMeta = JSON.parse(qzc.meta);
    const jsonFn = qzcMeta.funcs.find(f => f.name === "jsonWork");
    assert(jsonFn && jsonFn.mode !== "interp", "JSON loop stays in wasm");
    assert(qzcMeta.interpNames.some(n => n.startsWith("__qzc_interp_frag_")),
        "JSON boundary loop must be extracted as a JS fragment");
    assert(String(qzcMeta.interpBoot).includes("JSON.parse"), "fragment source must be present in the boot script before bytecode compilation");
    assert(!("interpJs" in qzcMeta), "qzc meta must not carry raw interp JS source");

    const stringFreeInput = path.join(dir, "string-free.ts");
    fs.writeFileSync(stringFreeInput, `function stringWork(n: number): number {
  const src = '{"x":1}';
  let t = 0;
  for (let i = 0; i < n; i++) { const o = JSON.parse(src); t = t + o.x; }
  return t;
}
export function main() { return stringWork(3); }
`);
    const stringQzc = buildQzc(stringFreeInput, "string.wasm", "string", null);
    const stringMeta = JSON.parse(stringQzc.meta);
    const stringFn = stringMeta.funcs.find(f => f.name === "stringWork");
    assert(stringFn && stringFn.mode !== "interp", "string-free loop must stay in wasm");
    assert(!stringMeta.interpNames.some(n => n.startsWith("__qzc_interp_frag_")),
        "non-numeric free variables must not cross the interp bridge");

    console.log("PASS: qzc compileTS memory output");
} finally {
    fs.rmSync(dir, { recursive: true, force: true });
}
