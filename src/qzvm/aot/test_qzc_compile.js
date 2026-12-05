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
    assert(jsonFn && jsonFn.mode !== "interp",
        "constant JSON reads fold before the interp decision, so the loop stays in wasm");
    assert(!qzcMeta.interpNames.includes("jsonWork"),
        "folded constant JSON must not be exposed to the interp loader");
    assert(!String(qzcMeta.interpBoot).includes("JSON.parse"),
        "folded constant JSON must not ship a parse call");
    assert(!("interpJs" in qzcMeta), "qzc meta must not carry raw interp JS source");

    const mutateInput = path.join(dir, "json-mutate.ts");
    fs.writeFileSync(mutateInput, `function jsonMutate(n: number): number {
  let t = 0;
  for (let i = 0; i < n; i++) {
    const o = JSON.parse('{"x":1}');
    o.x = i;
    t = t + o.x;
  }
  return t;
}
export function main() { return jsonMutate(3); }
`);
    const qzcMut = JSON.parse(buildQzc(mutateInput, "mutate.wasm", "mutate", null).meta);
    assert(!String(qzcMut.interpBoot).includes("__qzc_inv_"),
        "mutating the parsed object must block JSON hoisting");
    assert(String(qzcMut.interpBoot).includes("JSON.parse"),
        "non-hoisted loop must still parse in place");

    const dynamicInput = path.join(dir, "json-dynamic.ts");
    fs.writeFileSync(dynamicInput, `function jsonDynamic(n: number): number {
  const payloads: string[] = [
    '{"id":101,"status":"ok","value":17}',
    '{"id":102,"status":"degraded","value":-4}'
  ];
  let t = 0;
  for (let i = 0; i < n; i++) {
    const o = JSON.parse(payloads[i & 1]);
    t = t + o.id + o.value;
  }
  return t;
}
export function main() { return jsonDynamic(3); }
`);
    const qzcDynamic = JSON.parse(buildQzc(dynamicInput, "dynamic.wasm", "dynamic", null).meta);
    const dynamicFn = qzcDynamic.funcs.find(f => f.name === "jsonDynamic");
    assert(dynamicFn && dynamicFn.mode === "interp",
        "dynamic JSON.parse must run in interp; wasm host-object access corrupts after GC");
    assert(qzcDynamic.interpNames.includes("jsonDynamic"),
        "dynamic JSON.parse must be exposed to the interp loader");
    assert(String(qzcDynamic.interpBoot).includes("JSON.parse"),
        "dynamic JSON.parse must stay in the interp source");
    assert(String(qzcDynamic.interpBoot).includes("__qzc_memo"),
        "finite-domain read-only JSON.parse must be memoized");

    const arrayMutateInput = path.join(dir, "json-array-mutate.ts");
    fs.writeFileSync(arrayMutateInput, `function jsonArrayMutate(n: number): number {
  const payloads: string[] = ['{"x":1}', '{"x":2}'];
  let t = 0;
  for (let i = 0; i < n; i++) {
    const o = JSON.parse(payloads[i & 1]);
    payloads[i & 1] = '{"x":9}';
    t = t + o.x;
  }
  return t;
}
export function main() { return jsonArrayMutate(3); }
`);
    const qzcArrayMut = JSON.parse(buildQzc(arrayMutateInput, "array-mutate.wasm", "array-mutate", null).meta);
    assert(!String(qzcArrayMut.interpBoot).includes("__qzc_memo"),
        "mutating the finite-domain payload array must block memoization");

    const builtinInput = path.join(dir, "builtin.ts");
    fs.writeFileSync(builtinInput, `function strWork(n: number): number {
  let t = 0;
  for (let i = 0; i < n; i++) {
    const s = String.fromCharCode(65);
    const o = { x: i };
    t = t + s.length + o.x;
  }
  return t;
}
export function main() { return strWork(3); }
`);
    const qzcBuiltin = JSON.parse(buildQzc(builtinInput, "builtin.wasm", "builtin", null).meta);
    assert(String(qzcBuiltin.interpBoot).includes("__qzc_inv_"),
        "constant pure builtin calls must be hoisted without a JSON-only rule");

    console.log("PASS: qzc compileTS memory output");
} finally {
    fs.rmSync(dir, { recursive: true, force: true });
}
