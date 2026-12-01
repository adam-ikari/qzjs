#!/usr/bin/env bash
set -euo pipefail
root=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
build=${1:-"$root/build-qzc"}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

cat > "$work/main.ts" <<'TS'
export class Box {
    constructor(public value: number) {}
    double(): number { return this.value * 2; }
}
export function main(): void {
    console.log(new Box(21).double());
}
TS

"$build/qzc" "$work/main.ts" -o "$work/main"
test -f "$work/main.js"
test -f "$work/main.wasm"
test "$(find "$work" -maxdepth 1 -type f | wc -l)" -eq 3
"$build/qzc" "$work/main.ts" -o "$work/nested/dist/main" >/dev/null
test -f "$work/nested/dist/main.js"
test -f "$work/nested/dist/main.wasm"
"$build/qzc" "$work/main.ts" --module-name named --module-version 2.0 -o "$work/named.js" >/dev/null
test -f "$work/named.js"
test -f "$work/named.wasm"
grep -a -q '"module":"named"' "$work/named.wasm"
grep -a -q '"moduleVersion":"2.0"' "$work/named.wasm"

node - "$work/main.wasm" <<'NODE'
const assert = require('assert');
const fs = require('fs');
const bytes = new Uint8Array(fs.readFileSync(process.argv[2]));
const mod = new WebAssembly.Module(bytes);
for (const item of WebAssembly.Module.imports(mod)) {
    assert.strictEqual(item.module, 'qz_host', `unexpected import ${item.module}.${item.name}`);
}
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
let found = false;
while (at < bytes.length) {
    const id = bytes[at++];
    const size = uleb();
    const end = at + size;
    if (id === 0) {
        const len = uleb();
        const name = new TextDecoder().decode(bytes.subarray(at, at + len));
        at += len;
        if (name === 'qzc.meta') {
            const meta = JSON.parse(new TextDecoder().decode(bytes.subarray(at, end)));
            assert.strictEqual(meta.format, 'qzc.meta');
            assert.strictEqual(meta.entry, 'main');
            assert.match(meta.contentHash, /^[0-9a-f]{64}$/);
            found = true;
        }
    }
    at = end;
}
assert(found, 'qzc.meta missing');
NODE

output=$(cd "$work" && "$build/qzjs" main.js)
test "$output" = "42"

mkdir "$work/tampered"
cp "$work/main.js" "$work/main.wasm" "$work/tampered/"
node - "$work/tampered/main.wasm" <<'NODE'
const fs = require('fs');
const path = process.argv[2];
const bytes = fs.readFileSync(path);
bytes[1000] ^= 0xff;
fs.writeFileSync(path, bytes);
NODE
(cd "$work/tampered" && "$build/qzjs" main.js) >"$work/tampered.out" 2>"$work/tampered.err" || true
grep -q 'content hash mismatch' "$work/tampered.err"
test ! -s "$work/tampered.out"

cat > "$work/interp.ts" <<'TS'
function* values(): Generator<number> {
    yield 1;
    yield 2;
}
export async function main(): Promise<void> {
    let sum = 0;
    for (const value of values()) sum += value;
    await Promise.resolve();
    console.log("sum", sum);
}
TS
"$build/qzc" "$work/interp.ts" -o "$work/interp" >/dev/null
interp_output=$(cd "$work" && "$build/qzjs" interp.js)
test "$interp_output" = "sum 3"

cat > "$work/objmethod.ts" <<'TS'
const keep: unknown[] = [];
for (let i = 0; i < 40; i++) keep.push({ x: i });
const o = {
    v: 5,
    add(x: number): number { return x + this.v; },
};
export function main(): void { console.log(o.add(37)); }
TS
"$build/qzc" "$work/objmethod.ts" -o "$work/objmethod" >/dev/null
objmethod_output=$(cd "$work" && "$build/qzjs" objmethod.js)
test "$objmethod_output" = "42"

cat > "$work/objmany.ts" <<'TS'
const o = { m(a: number, b: number, c: number, d: number): number { return a + b + c + d; } };
export function main(): void { console.log(o.m(1, 2, 3, 4)); }
TS
if "$build/qzc" "$work/objmany.ts" -o "$work/objmany" >"$work/objmany.out" 2>"$work/objmany.err"; then
    echo "qzc accepted an object method with 4 params" >&2
    exit 1
fi
grep -q '对象字面量方法最多 3 个形参' "$work/objmany.err"

cat > "$work/objrest.ts" <<'TS'
const o = { m(...xs: number[]): number { return xs.length; } };
export function main(): void { console.log(o.m(1, 2, 3)); }
TS
if "$build/qzc" "$work/objrest.ts" -o "$work/objrest" >"$work/objrest.out" 2>"$work/objrest.err"; then
    echo "qzc accepted an object method with a rest parameter" >&2
    exit 1
fi
grep -q '对象字面量方法暂不支持 rest 形参' "$work/objrest.err"

mkdir -p "$work/src/lib"
cat > "$work/src/lib/box.ts" <<'TS'
export class Box {
    constructor(public value: number) {}
    double(): number { return this.value * 2; }
}
TS
cat > "$work/src/main.ts" <<'TS'
import { Box } from "./lib/box";
export function main(): void { console.log(new Box(21).double()); }
TS
"$build/qzc" "$work/src/main.ts" -o "$work/multi/main" >/dev/null
multi_output=$(cd "$work/multi" && "$build/qzjs" main.js)
test "$multi_output" = "42"

node - "$work/large.ts" <<'NODE'
const fs = require('fs');
const size = 17 * 1024 * 1024;
fs.writeFileSync(process.argv[2], `export const payload = "${'x'.repeat(size)}";\nexport function main(): void { console.log(payload.length); }\n`);
NODE
"$build/qzc" "$work/large.ts" -o "$work/large" >/dev/null
large_output=$(cd "$work" && "$build/qzjs" large.js)
test "$large_output" = "17825792"
test "$(stat -c %s "$work/large.wasm")" -gt $((16 * 1024 * 1024))

! grep -q 'qzvm.js' "$work/main.js"
printf 'PASS: qzc emits loader JS and self-contained wasm\n'
