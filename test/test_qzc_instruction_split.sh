#!/usr/bin/env bash
set -euo pipefail
root=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
build=${1:-"$root/build-qzc-release"}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

cat > "$work/main.ts" <<'TS'
function jsonWork(n: number): number {
    let t = 0;
    for (let i = 0; i < n; i++) {
        const o = JSON.parse('{"x":2}');
        t = t + o.x + i;
    }
    return t;
}
function objectWork(n: number): number {
    let t = 0;
    for (let i = 0; i < n; i++) {
        const o = { a: i, b: 'xy' };
        t = t + o.a + o.b.length;
    }
    return t;
}
function numericWork(n: number): number {
    let s = 0;
    for (let i = 0; i < n; i++) {
        const a = 'abc'.length + 'de'.length;
        s = s + a + i * 2;
    }
    return s;
}
function nestedWork(n: number): number {
    let t = 0;
    for (let i = 0; i < n; i++) {
        if (i > 0) { let t = 5; t = t + 1; }
        const o = { v: i };
        t = t + o.v;
    }
    return t;
}
function twoLoopWork(n: number): number {
    let t = 0;
    for (let i = 0; i < n; i++) { const o = { x: i }; t = t + o.x; }
    for (let i = 0; i < n; i++) { const o = { x: i }; t = t + o.x; }
    return t;
}
export function main(): void { console.log(jsonWork(21) + objectWork(3) + numericWork(5) + nestedWork(3) + twoLoopWork(2)); }
TS

"$build/qzc" "$work/main.ts" -o "$work/main" >/dev/null
test -f "$work/main.js"
test -f "$work/main.wasm"

node - "$work/main.wasm" <<'NODE'
const assert = require('assert');
const fs = require('fs');
const bytes = fs.readFileSync(process.argv[2]);
let at = 8;
function uleb() {
    let n = 0, shift = 0;
    for (;;) {
        const b = bytes[at++];
        n += (b & 0x7f) * 2 ** shift;
        if (!(b & 0x80)) return n;
        shift += 7;
    }
}
let meta = null;
while (at < bytes.length) {
    const id = bytes[at++], size = uleb();
    const end = at + size;
    if (id === 0) {
        const nameLen = uleb();
        const name = new TextDecoder().decode(bytes.subarray(at, at + nameLen));
        at += nameLen;
        if (name === 'qzc.meta') {
            meta = JSON.parse(new TextDecoder().decode(bytes.subarray(at, end)));
            break;
        }
    }
    at = end;
}
assert(meta, 'qzc.meta missing');
const fn = (meta.funcs || []).find(f => f.name === 'jsonWork');
assert(fn, 'jsonWork funcMeta missing');
assert.strictEqual(fn.mode, 'interp', 'allocating jsonWork must move to whole-function bytecode');
for (const name of ['objectWork', 'twoLoopWork']) {
    const f = (meta.funcs || []).find(x => x.name === name);
    assert(f, name + ' funcMeta missing');
    assert.strictEqual(f.mode, 'interp', name + ' allocating loop must use whole-function bytecode');
}
const numeric = (meta.funcs || []).find(x => x.name === 'numericWork');
assert(numeric && numeric.mode !== 'interp', 'allocation-free numericWork must stay in wasm');
const frags = (meta.interpNames || []).filter(n => n.startsWith('__qzc_interp_frag_'));
assert.strictEqual(frags.length, 1, 'only the allocation-free boundary-heavy loop may split');
assert(meta.interpBc && meta.interpBc.length > 0, 'generated interp bytecode missing');
assert(!meta.interpJs && !meta.interpBoot, 'qzc.meta must not ship interp JS source');

const mod = new WebAssembly.Module(bytes);
const exports = new Set(WebAssembly.Module.exports(mod).map(e => e.name));
assert(exports.has('numericWork'), 'numericWork wasm export missing');
for (const name of ['jsonWork', 'objectWork', 'twoLoopWork']) {
    assert(!exports.has(name), name + ' must not be a wasm export after whole-function interp');
}
NODE

output=$(cd "$work" && "$build/qzjs" main.js 2>/dev/null)
test "$output" = "311"

printf 'PASS: qzc splits wasm body and interp fragment at statement level\n'
