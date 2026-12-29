// 尾递归优化回归（num / tagged）：自尾调用 → wasm loop；复杂形态保守回退普通递归。
module.exports = [
{ name: "tco num direct", fn: "f", ts: `export function f(n: number, acc: number): number {
  if (n <= 0) return acc;
  return f(n - 1, acc + n);
}`, args: [1000, 0]},
{ name: "tco num ternary", fn: "f", ts: `export function f(n: number, acc: number): number {
  return n <= 0 ? acc : f(n - 1, acc + 1);
}`, args: [1000, 0]},
{ name: "tco num swap args", fn: "f", ts: `export function f(a: number, b: number, n: number): number {
  if (n <= 0) return a * 100 + b;
  return f(b, a + 1, n - 1);
}`, args: [1, 2, 10]},
{ name: "tco num local init", fn: "f", ts: `export function f(n: number, acc: number): number {
  if (n <= 0) return acc;
  let x = 7;
  return f(n - 1, acc + x);
}`, args: [100, 0]},
{ name: "tco num nested branches", fn: "f", ts: `export function f(n: number, acc: number): number {
  if (n <= 0) { return acc; } else if (n % 2 === 0) { return f(n - 1, acc + 1); }
  return f(n - 1, acc + 2);
}`, args: [101, 0]},
{ name: "tco num inside while", fn: "f", ts: `export function f(n: number, acc: number): number {
  let i = 0;
  while (i < 2) { i++; if (n > 0 && i === 2) return f(n - 1, acc + i); }
  if (n <= 0) return acc;
  return f(n - 1, acc);
}`, args: [100, 0]},
{ name: "tco tagged string", fn: "f", ts: `export function f(n: number, s: string, acc: string): string {
  if (n <= 0) return acc;
  return f(n - 1, s, acc + s);
}`, args: [20, "a", ""]},
{ name: "tco tagged object arg", fn: "f", ts: `export function f(n: number, acc: { v: number }): number {
  if (n <= 0) return acc.v;
  return f(n - 1, { v: acc.v + n });
}`, args: [50]},
{ name: "tco tagged arena reset", fn: "f", ts: `export function f(n: number, acc: number): number {
  const o: any = { x: 1 };
  if (n <= 0) return acc + o.x;
  return f(n - 1, acc + o.x);
}`, args: [100, 0]},
{ name: "tco closure fallback", fn: "f", ts: `export function f(n: number, acc: number): number {
  const g = () => n;
  if (n <= 0) return acc;
  return f(n - 1, acc + g());
}`, args: [30, 0]},
{ name: "tco default fallback", fn: "f", ts: `export function f(n: number, acc: number = 0): number {
  if (n <= 0) return acc;
  return f(n - 1, acc + n);
}`, args: [30]},
{ name: "tco try fallback", fn: "f", ts: `export function f(n: number, acc: number): number {
  if (n <= 0) return acc;
  try { return f(n - 1, acc + 1); } catch { return -1; }
}`, args: [30, 0]},
];
