// Batch 40: wrapping up the BigInt facade -- mixed-type strong/weak channels, bitwise ops, exponentiation, unary ~, the BigInt() constructor, loose ==.
// Prerequisite: batch 39 (literals/binops/typeof/toString/prefix minus). Core mechanism: BIG goes into _emitIsHandle
// -> mixed values go through the host toJS to restore native JS semantics (TypeError thrown precisely), while BIG on both sides takes the in-wasm fast path.
module.exports = [
  { name: "bigint-ctor", fn: "f", ts: `export function f(): any {
    const out: any = [];
    out.push(String(BigInt("31")));
    out.push(String(BigInt(9)));
    out.push(String(BigInt(10n)));
    out.push(typeof BigInt(1));
    out.push(String(String(10n)));            // String(10n) = "10"
    return out.join("|");
  }` },
  { name: "bigint-mixed-typeerror", fn: "f", ts: `export function f(): any {
    const out: any = [];
    const a = 10n;
    out.push(a + 1);          // BigInt+number -> TypeError (both sides throw)
    out.push(1 - a);
    out.push(a < 10);
    out.push(10 <= a);
    out.push(+a);             // unary + -> TypeError
    return out.join("|");
  }` },
  { name: "bigint-eq-mixed", fn: "f", ts: `export function f(): any {
    const out: any = [];
    out.push(String(10n == 10));            // true (number-bigint == is defined)
    out.push(String(10n == "10"));          // true (string->bigint value comparison)
    out.push(String(10n === 10));           // false (different types)
    out.push(String(10n != 11));            // true
    out.push(String(0n == false));          // true
    return out.join("|");
  }` },
  { name: "bigint-string-plus", fn: "f", ts: `export function f(): any {
    const out: any = [];
    const v = 10n;
    out.push("x" + v);                     // concatenation (no type error in JS)
    out.push(v + "x");
    out.push("" + v);
    out.push([10n, 20n].join(","));        // implicit ToString inside join
    out.push(\`\${v}!\`);                    // interpolation inside a template
    return out.join("|");
  }` },
  { name: "bigint-bitwise", fn: "f", ts: `export function f(): any {
    const out: any = [];
    out.push((~5n).toString());            // -6
    out.push((10n & 3n).toString());       // 2
    out.push((10n | 3n).toString());       // 11
    out.push((10n ^ 3n).toString());       // 9
    out.push((1n << 40n).toString());      // 1099511627776 (>32 bits)
    out.push((16n >> 2n).toString());      // 4
    out.push((9n ** 2n).toString());       // 81
    return out.join("|");
  }` },
  { name: "bigint-ushr-throw", fn: "f", ts: `export function f(): any {
    const a = 10n, b = 3n;
    return (a >>> b).toString();           // BigInt has no >>> -> TypeError on both sides
  }` },
  { name: "bigint-compound", fn: "f", ts: `export function f(): any {
    const out: any = [];
    let a = 10n; a += 2n;  out.push(a.toString());
    a *= 3n;               out.push(a.toString());
    a <<= 4n;              out.push(a.toString());
    a &= 255n;             out.push(a.toString());
    let b = 2n; b **= 5n;  out.push(b.toString());
    return out.join("|");
  }` },
  { name: "bigint-primitive-eq", fn: "f", ts: `export function f(): any {
    const out: any = [];                    // JS BigInt primitive semantics: different construction paths with the same value are equal
    out.push(String(BigInt("10") === 10n));
    out.push(String(BigInt(7) + 0n));
    out.push(String(typeof (BigInt("5") % 3n)));
    return out.join("|");
  }` },
];
