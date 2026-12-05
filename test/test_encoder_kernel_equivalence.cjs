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

function unpack(packed) {
    const bytes = [];
    let n = packed;
    if (n === 0) n = 1;
    while (n > 0) {
        bytes.push(n % 256);
        n = Math.floor(n / 256);
    }
    bytes.pop(); // sentinel
    return bytes;
}

assert.deepStrictEqual(
    [0, 127, 128, 16383, 16384, 0xffffffff].map(value => unpack(kernel.ulebPack(value))),
    [[0], [0x7f], [0x80, 1], [0xff, 0x7f], [0x80, 0x80, 1], [0xff, 0xff, 0xff, 0xff, 0x0f]],
);
assert.deepStrictEqual(
    [0, -1, -64, -65, 63, 64].map(value => unpack(kernel.slebPack(value))),
    [[0], [0x7f], [0x40], [0xbf, 0x7f], [0x3f], [0xc0, 0]],
);

console.log("PASS: encoder kernel is byte-equivalent");
