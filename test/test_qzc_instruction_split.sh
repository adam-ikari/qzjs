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
function scalarWork(n: number): number {
    const src = '{"id":7,"name":"alice","vals":[1,2]}';
    let t = 0;
    for (let i = 0; i < n; i++) {
        const o = JSON.parse(src);
        const m = { id: o.id + i, name: o.name, total: o.vals[0] + o.vals[1] };
        t = t + m.id + m.total + m.name.length;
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
function taggedLoopWork(n: number): number {
    const wire = [1, n, 3];
    let t = 0;
    for (let i = 0; i < n; i++) {
        let pos = 0;
        while (pos < wire.length) {
            const b = wire[pos++];
            t = t + b + wire.length;
        }
    }
    return t;
}
function literalArrayWork(n: number): number {
    const wire = [1, 2, 3];
    let t = 0;
    for (let i = 0; i < n; i++) {
        let pos = 0;
        while (pos < wire.length) {
            const b = wire[pos++];
            t = t + Math.pow(2, b) + wire.length;
        }
    }
    return t;
}
function finiteJsonWork(n: number): number {
    const payloads: string[] = ['{"x":1}', '{"x":2}'];
    let t = 0;
    for (let i = 0; i < n; i++) {
        const rec = JSON.parse(payloads[i & 1]);
        t = t + rec.x;
    }
    return t;
}
function modWork(n: number): number {
    let h = 2166136261 % 16777216;
    for (let i = 0; i < n; i++) {
        h = (h ^ (i * 7919)) % 16777216;
        h = (h * 33) % 16777216;
    }
    return h;
}
function remEdgeWork(): number {
    let t = 0;
    t = t + (-7 % 4);
    t = t + (7.5 % 4);
    t = t + (1e10 % 4);
    t = t + (1e10 % 3);
    return t;
}
function modSmallWork(n: number): number {
    let s = 0;
    for (let i = 0; i < n; i++) {
        s = (s + ((i * 7919) % 1000003)) % 1000003;
    }
    return s;
}
export function main(): void {
    console.log(jsonWork(21) + scalarWork(3) + objectWork(3) + numericWork(5) + nestedWork(3) + twoLoopWork(2) + taggedLoopWork(3) + literalArrayWork(3) + finiteJsonWork(4));
    console.log(modWork(200000));
    console.log(remEdgeWork());
    console.log(modSmallWork(200000));
}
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
assert.notStrictEqual(fn.mode, 'interp', 'constant JSON reads must fold before interp selection');
const scalar = (meta.funcs || []).find(f => f.name === 'scalarWork');
assert(scalar, 'scalarWork funcMeta missing');
assert.strictEqual(scalar.mode, 'num', 'JSON object reads must scalarize before mode selection');
for (const name of ['objectWork']) {
    const f = (meta.funcs || []).find(x => x.name === name);
    assert(f, name + ' funcMeta missing');
    assert.strictEqual(f.mode, 'num', name + ' scalarized object loop must stay numeric');
}
{
    const f = (meta.funcs || []).find(x => x.name === 'twoLoopWork');
    assert(f, 'twoLoopWork funcMeta missing');
    assert.strictEqual(f.mode, 'interp', 'non-scalarizable allocating loop must use whole-function bytecode');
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
assert(exports.has('jsonWork'), 'folded jsonWork wasm export missing');
assert(exports.has('objectWork'), 'scalarized objectWork wasm export missing');
assert(!exports.has('twoLoopWork'), 'twoLoopWork must not be a wasm export after whole-function interp');
{
    const f = (meta.funcs || []).find(x => x.name === 'taggedLoopWork');
    assert(f, 'taggedLoopWork funcMeta missing');
    assert.strictEqual(f.mode, 'interp', 'boundary-heavy loop with non-numeric free values must use whole-function bytecode');
    assert(!exports.has('taggedLoopWork'), 'taggedLoopWork must not be a wasm export after whole-function interp');
}
{
    const f = (meta.funcs || []).find(x => x.name === 'literalArrayWork');
    assert(f, 'literalArrayWork funcMeta missing');
    assert.strictEqual(f.mode, 'num', 'numeric literal arrays and Math.pow must stay on the f64 fast path');
    assert(exports.has('literalArrayWork'), 'literalArrayWork wasm export missing');
}
NODE

output=$(cd "$work" && "$build/qzjs" main.js 2>/dev/null)
test "$output" = "482
9149957
1.5
963804"

printf 'PASS: qzc splits wasm body and interp fragment at statement level\n'
