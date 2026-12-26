#!/usr/bin/env bash
set -euo pipefail
umask 022
root=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
build=${1:-"$root/build-qzc"}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# -h / --help are supported; the usage text must advertise them.
help_out=$("$build/qzc" --help)
printf '%s' "$help_out" | grep -q -- "--help"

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
test "$(stat -c %a "$work/main.js")" -eq 644
test "$(stat -c %a "$work/main.wasm")" -eq 644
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

mkdir "$work/tampered-meta"
cp "$work/main.js" "$work/main.wasm" "$work/tampered-meta/"
node - "$work/tampered-meta/main.wasm" <<'NODE'
const fs = require('fs');
const path = process.argv[2];
const bytes = fs.readFileSync(path);
const marker = Buffer.from('"module":"main"');
const at = bytes.indexOf(marker);
if (at < 0) throw new Error('module marker missing');
bytes[at + marker.length - 2] = 'x'.charCodeAt(0);
fs.writeFileSync(path, bytes);
NODE
(cd "$work/tampered-meta" && "$build/qzjs" main.js) >"$work/tampered-meta.out" 2>"$work/tampered-meta.err" || true
grep -q 'content hash mismatch' "$work/tampered-meta.err"
test ! -s "$work/tampered-meta.out"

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
"$build/qzc" "$work/objmany.ts" -o "$work/objmany" >/dev/null
objmany_output=$(cd "$work" && "$build/qzjs" objmany.js)
test "$objmany_output" = "10"

cat > "$work/objrest.ts" <<'TS'
const o = { m(...xs: number[]): number { return xs.length; } };
export function main(): void { console.log(o.m(1, 2, 3)); }
TS
"$build/qzc" "$work/objrest.ts" -o "$work/objrest" >/dev/null
objrest_output=$(cd "$work" && "$build/qzjs" objrest.js)
test "$objrest_output" = "3"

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

cat > "$work/paren.ts" <<'TS'
export function main(): void {
    const o = JSON.parse('{"x":1}');
    let t = 0;
    t = t + (o.x);
    console.log(t);
}
TS
"$build/qzc" "$work/paren.ts" -o "$work/paren" >/dev/null
paren_output=$(cd "$work" && "$build/qzjs" paren.js)
test "$paren_output" = "1"

cat > "$work/capture.ts" <<'TS'
let n = 0;
function bump(): void { n = n + 1; }
export function main(): void {
    const o = { v: n };
    bump();
    console.log(o.v);
}
TS
"$build/qzc" "$work/capture.ts" -o "$work/capture" >/dev/null
capture_output=$(cd "$work" && "$build/qzjs" capture.js)
test "$capture_output" = "0"

cat > "$work/pow.ts" <<'TS'
export function main(): void {
    let x = 0;
    for (let i = 0; i < 2; i++) x = x + Math.pow(2);
    console.log(x);
}
TS
"$build/qzc" "$work/pow.ts" -o "$work/pow" >/dev/null
pow_output=$(cd "$work" && "$build/qzjs" pow.js)
test "$pow_output" = "NaN"

cat > "$work/pow-side-effect.ts" <<'TS'
let n = 0;
function bump(): void { n = n + 1; }
export function main(): void {
    let x = 0;
    for (let i = 0; i < 2; i++) x = x + Math.pow(bump());
    console.log(x);
    console.log(n);
}
TS
"$build/qzc" "$work/pow-side-effect.ts" -o "$work/pow-side-effect" >/dev/null
pow_side_output=$(cd "$work" && "$build/qzjs" pow-side-effect.js)
test "$pow_side_output" = $'NaN\n2'

node - "$work/large.ts" <<'NODE'
const fs = require('fs');
const size = 17 * 1024 * 1024;
fs.writeFileSync(process.argv[2], `export const payload = "${'x'.repeat(size)}";\nexport function main(): void { console.log(payload.length); }\n`);
NODE
"$build/qzc" "$work/large.ts" -o "$work/large" >/dev/null
large_output=$(cd "$work" && "$build/qzjs" large.js)
test "$large_output" = "17825792"
test "$(stat -c %s "$work/large.wasm")" -gt $((16 * 1024 * 1024))

if [[ -n "${WAMRC:-}" && -x "$WAMRC" ]]; then
  "$WAMRC" -o "$work/main.aot" "$work/main.wasm" >/dev/null 2>&1
  aot_output=$(cd "$work" && QZC_TRACE_AOT=1 "$build/qzjs" main.js 2>"$work/aot.err")
  test "$aot_output" = "42"
  grep -q 'qzc: using sibling AOT' "$work/aot.err"
  rm "$work/main.aot"
  wasm_output=$(cd "$work" && "$build/qzjs" main.js)
  test "$wasm_output" = "42"
fi

old_wasm_hash=$(sha256sum "$work/main.wasm" | cut -d' ' -f1)
rm "$work/main.js"
mkdir "$work/main.js"
if "$build/qzc" "$work/main.ts" -o "$work/main" >"$work/rollback.out" 2>"$work/rollback.err"; then
    echo "qzc unexpectedly committed over a directory" >&2
    exit 1
fi
test "$(sha256sum "$work/main.wasm" | cut -d' ' -f1)" = "$old_wasm_hash"
rmdir "$work/main.js"
"$build/qzc" "$work/main.ts" -o "$work/main" >/dev/null
test -f "$work/main.js"

! grep -q 'qzvm.js' "$work/main.js"

# Explicit modes: --bytecode strips TS types then compiles bytecode; --wasm accepts JS (parsed as TS).
cat > "$work/modes.ts" <<'TS'
let t: number = 0;
for (let i = 0; i < 10; i++) t = t + i;
console.log(t);
TS
"$build/qzc" "$work/modes.ts" --bytecode -o "$work/modes.bc" >/dev/null
test "$(cd "$work" && "$build/qzjs" --bytecode modes.bc)" = "45"
cat > "$work/modes.js" <<'JS'
export function main() { console.log(7); }
JS
"$build/qzc" "$work/modes.js" --wasm -o "$work/modesout" >/dev/null
test "$(cd "$work" && "$build/qzjs" modesout.js)" = "7"
printf 'import { x } from "./x";\nexport function main(): void { console.log(x); }\n' > "$work/modes-import.ts"
if "$build/qzc" "$work/modes-import.ts" --bytecode -o "$work/none.bc" >/dev/null 2>&1; then
    echo "qzc --bytecode accepted an import" >&2
    exit 1
fi
cat > "$work/modes-types.ts" <<'TS'
import type { X } from "./missing";
let t: number = 0;
for (let i = 0; i < 3; i++) t = t + i;
console.log(t);
TS
"$build/qzc" "$work/modes-types.ts" --bytecode -o "$work/modes-types.bc" >/dev/null
test "$(cd "$work" && "$build/qzjs" --bytecode modes-types.bc)" = "3"
printf 'type OnlyAType = number;\n' > "$work/modes-empty.ts"
"$build/qzc" "$work/modes-empty.ts" --bytecode -o "$work/modes-empty.bc" >/dev/null
test -f "$work/modes-empty.bc"
# Storing a function value in a variable and calling it: currently unsupported (wasm functions are not JS globals), but it must fail loudly,
# never silently return 0 or print nothing. This assertion can be deleted once it is supported.
cat > "$work/fnvalue.ts" <<'TS'
function add1(x: number): number { return x + 1; }
export function main(): void { const g: any = add1; console.log(g(41)); }
TS
"$build/qzc" "$work/fnvalue.ts" -o "$work/fnvalue" >/dev/null
(cd "$work" && "$build/qzjs" fnvalue.js) >"$work/fnvalue.out" 2>&1 || true
grep -q 'entry execution failed' "$work/fnvalue.out"

# Same-named export from same-named files (two route.ts): after inline renaming it must still be unique, or the wasm exports collide.
mkdir -p "$work/r1" "$work/r2"
printf 'export function GET(): number { return 1; }\n' > "$work/r1/route.ts"
printf 'export function GET(): number { return 2; }\n' > "$work/r2/route.ts"
cat > "$work/two-routes.ts" <<'TS'
import { GET as g1 } from "./r1/route";
import { GET as g2 } from "./r2/route";
export function main(): void { console.log(g1() + "," + g2()); }
TS
"$build/qzc" "$work/two-routes.ts" -o "$work/two-routes" >/dev/null
test "$(cd "$work" && "$build/qzjs" two-routes.js)" = "1,2"

# An event-driven module without main: only module init runs, the loader does not require an entry point.
cat > "$work/nomain.ts" <<'TS'
console.log("init-only");
export function ping(): number { return 7; }
TS
"$build/qzc" "$work/nomain.ts" -o "$work/nomain" >/dev/null
test "$(cd "$work" && "$build/qzjs" nomain.js)" = "init-only"

cp "$work/main.ts" "$work/collide.js"
if "$build/qzc" "$work/collide.js" --wasm -o "$work/collide" >/dev/null 2>&1; then
    echo "qzc --wasm overwrote its input" >&2
    exit 1
fi
test -f "$work/collide.js"
printf 'PASS: qzc explicit --wasm/--bytecode modes\n'

# The guest runtime ships the native WHATWG Encoding implementation: legacy labels
# work through the generated loader and match Node/WHATWG expectations.
cat > "$work/codec.ts" <<'TS'
export function main(): void {
  const gbk = new TextDecoder("gbk").decode(new Uint8Array([0xD6, 0xD0, 0xB9, 0xFA]));
  const sjis = new TextDecoder("shift_jis").decode(new Uint8Array([0x82, 0xA0]));
  const enc = new TextEncoder().encode("hé");
  console.log(gbk + "|" + sjis + "|" + enc.length + "|" + enc[1] + "," + enc[2]);
}
TS
"$build/qzc" "$work/codec.ts" -o "$work/codec" >/dev/null
test "$(cd "$work" && "$build/qzjs" codec.js)" = "中国|あ|3|195,169"

printf 'PASS: qzc emits loader JS and self-contained wasm\n'
