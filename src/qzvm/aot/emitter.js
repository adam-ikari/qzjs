#!/usr/bin/env node
/* emitter.js — tsc AST → wasm emitter (entry point).
 *
 * The implementation has been split under ./emit/; this file only forwards, keeping the
 * existing `require("./emitter.js")` call surface unchanged:
 *   emit/consts.js      qz.* contract surface, name encoding, builtin global set, source-text tools (leaf)
 *   emit/layout.js      heap/string/array layout constants and memory helper emission (<= consts)
 *   emit/emitter.js     Emitter core: AST → wasm instructions (<= layout)
 *   emit/tagged-core.js shared tagged methods (property-name folding/arena release), side-effect mounted on prototype (<= layout, emitter)
 *   emit/tagged.js      tagged-mode emission: dynamic-value statements/expressions (<= all of the above)
 * Dependencies are one-way and acyclic; `tagged-core.js`/`tagged.js` mount onto the prototype as
 * side effects, so compile-ts.js requires tagged.js at the top.
 *
 * Value model (dual mode):
 *   num fast path (all params annotated number): value = bare f64 local, arithmetic uses native wasm instructions (zero boundary crossing).
 *   tagged dynamic path (includes unknown/object/string): value = i64, via qz.* imports.
 *     f64 NaN-box: numbers = raw f64 bit pattern, handles = high 16 bits 0x7FF9 | low 32 offset; field 8 bytes.
 *     Independent of host word size (wasm f64 is always double), shared by 32/64-bit devices, see PORTABILITY_32BIT.md.
 */
"use strict";
const fs = require("fs");
const { compileTS } = require("./emit/compile-ts.js");
const { Emitter } = require("./emit/emitter.js");

module.exports = { compileTS, Emitter };

if (require.main === module) {
    const input = process.argv[2];
    const out = process.argv[3] || "/tmp/out.wasm";
    const r = compileTS(input, out, {});
    console.log("wrote", out, fs.statSync(out).size, "bytes; imports:", r.module.imports.length, "funcs:", r.module.funcs.length, "strings:", r.strings.length);
}
