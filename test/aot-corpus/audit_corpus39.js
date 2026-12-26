// Batch 39: the complete BigInt facade (wrapping up the tagged BIG backend).
// bigint-basic (batch 7) only covered literals+binary operators+toString; this batch covers comparison chains / typeof / radix and huge numbers /
// negative truncation / division by zero throwing (both sides throwing is a match). Known limits: mixed BIG x number arithmetic (JS should throw TypeError),
//the BigInt(...) constructor goes through builtin (it is not in BUILTIN_FNS) and is out of scope here.
module.exports = [
  { name: "bigint-binops", fn: "f", ts: `export function f(): any {
    const out: any = [];
    const a = 10n, b = 3n;
    out.push((a + b).toString());          // 13
    out.push((a - b).toString());          // 7
    out.push((a * b).toString());          // 30
    out.push((a / b).toString());          // 3（trunc）
    out.push((a % b).toString());          // 1
    out.push((0xffn + 1n).toString());     // 256 (hex literal)
    out.push((1_000n - 1n).toString());    // 999 (underscore-separated literal)
    return out.join("|");
  }` },
  { name: "bigint-neg-trunc", fn: "f", ts: `export function f(): any {
    const out: any = [];
    out.push((-7n / 2n).toString());       // -3 (truncation toward zero)
    out.push((-7n % 2n).toString());       // -1
    out.push((7n % -2n).toString());       // 1
    return out.join("|");
  }` },
  { name: "bigint-compare", fn: "f", ts: `export function f(): any {
    const out: any = [];
    const a = 10n, b = 3n;
    out.push(String(a === b)); out.push(String(a !== b));
    out.push(String(a < b)); out.push(String(a <= b));
    out.push(String(a > b)); out.push(String(a >= b));
    out.push(String(a === 10n)); out.push(String(a === a));
    out.push(String(10n == 10n)); out.push(String(10n != 3n));   // loose == between two BigInts is the same as ===
    return out.join("|");
  }` },
  { name: "bigint-typeof", fn: "f", ts: `export function f(): any {
    const x = 42n;
    return typeof x + "|" + typeof 1n + "|" + typeof (x * x);
  }` },
  { name: "bigint-tostring", fn: "f", ts: `export function f(): any {
    const out: any = [];
    const v = 255n;
    out.push(v.toString());                // "255"
    out.push(v.toString(16));              // "ff"
    out.push(v.toString(2));               // 11111111
    out.push("v=" + v.toString());         // string concatenation path
    return out.join("|");
  }` },
  { name: "bigint-huge", fn: "f", ts: `export function f(): any {
    const big = 123456789012345678901234567890n;
    const out: any = [];
    out.push(big.toString());              // a 30-digit integer (not representable as a number)
    out.push((big * big).toString()[0]);   // leading digit 1 (overflows number precision -> BigInt full precision)
    out.push(((big / 1000000000000n) % 1000000000n).toString());
    return out.join("|");
  }` },
  { name: "bigint-div-zero", fn: "f", ts: `export function f(): any {
    const a = 10n, z = 0n;
    return "unreachable:" + (a / z).toString();
  }` },
];
