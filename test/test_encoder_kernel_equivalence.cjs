"use strict";
const assert = require("assert");
const fs = require("fs");
const path = require("path");
const ts = require("../src/qzvm/aot/node_modules/typescript");

const sourcePath = path.join(__dirname, "..", "src/qzvm/aot/encoder-kernel/encode.ts");
const source = fs.readFileSync(sourcePath, "utf8");
const js = ts.transpileModule(source, {
    compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2020 },
}).outputText;
const loaded = { exports: {} };
new Function("module", "exports", "require", js)(loaded, loaded.exports, require);
const kernel = loaded.exports;

function encodeWith(fn, values) {
    const out = new Uint8Array(16);
    return values.map(value => {
        out.fill(0);
        const end = fn(value, out, 0);
        return Array.from(out.subarray(0, end));
    });
}

assert.deepStrictEqual(
    encodeWith(kernel.uleb, [0, 127, 128, 16383, 16384, 0xffffffff]),
    [[0], [0x7f], [0x80, 1], [0xff, 0x7f], [0x80, 0x80, 1], [0xff, 0xff, 0xff, 0xff, 0x0f]],
);
assert.deepStrictEqual(
    encodeWith(kernel.sleb, [0, -1, -64, -65, 63, 64]),
    [[0], [0x7f], [0x40], [0xbf, 0x7f], [0x3f], [0xc0, 0]],
);

const out = new Uint8Array(10);
assert.strictEqual(kernel.emitBytes(out, 2, new Uint8Array([9, 8, 7])), 5);
assert.deepStrictEqual(Array.from(out), [0, 0, 9, 8, 7, 0, 0, 0, 0, 0]);

const bitsView = new DataView(new ArrayBuffer(8));
const expectedBits = value => {
    bitsView.setFloat64(0, value, true);
    return bitsView.getBigUint64(0, true);
};
for (const value of [0, -0, 1.5, NaN]) {
    assert.strictEqual(kernel.f64Bits(value), expectedBits(value));
}

console.log("PASS: encoder kernel is byte-equivalent");
