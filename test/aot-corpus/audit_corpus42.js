// Differential audit corpus (batch 42): every shape of destructuring **assignment** ([a,b]=, {x:...}=) and **parameter** forms -- nested patterns,
// defaults, array/object rest, member/element targets, computed keys, iterable sources, expression result values. The old implementation's assignment form only accepted
// "identifier + {key: identifier}", and parameter computed keys read the wrong key name (`{ [k]: v }` used to read undefined, a silent wrong value).
// It is now emitted by _emitDestructuringAssign + unified key-name classification.
module.exports = [
  { name: "assign-basic-swap", fn: "f", ts: `export function f(): any {
  let a = 1, b = 2;
  [a, b] = [b, a];
  return a + "," + b;
}` },
  { name: "assign-holes-indices", fn: "f", ts: `export function f(): any {
  let a = 0, c = 0;
  [a, , c] = [10, 20, 30];
  return a + "," + c;
}` },
  { name: "assign-array-defaults", fn: "f", ts: `export function f(): any {
  let a = 9, b = 9;
  [a = 5, b = 6] = [undefined, 1];
  return a + "," + b;
}` },
  { name: "assign-array-rest", fn: "f", ts: `export function f(): any {
  let d = 0; let rest: any = [];
  [d, ...rest] = [1, 2, 3];
  return d + "|" + rest.join(",");
}` },
  { name: "assign-object-rename", fn: "f", ts: `export function f(): any {
  let e = 0, g = 0;
  ({ x: e, y: g } = { x: 7, y: 8 });
  return e + "," + g;
}` },
  { name: "assign-object-shorthand-default", fn: "f", ts: `export function f(): any {
  let h = 0, i = 0;
  ({ h = 9 } = {});
  ({ i } = { i: 3 });
  return h + "," + i;
}` },
  { name: "assign-member-target", fn: "f", ts: `export function f(): any {
  const o: any = { p: 1 };
  ({ p: o.q } = { p: 42 });
  [o.r] = [7];
  return o.q + "," + o.r;
}` },
  { name: "assign-element-target", fn: "f", ts: `export function f(): any {
  const arr: any = [];
  ([arr[0], arr[1]] = [15, 16]);
  return arr.join("-");
}` },
  { name: "assign-nested-patterns", fn: "f", ts: `export function f(): any {
  let a = 0, b = 0;
  [[a], { z: b }] = [[11], { z: 12 }];
  const { deep: { k } } = { deep: { k: 0 } };
  ({ deep: [{ v: b }] } = { deep: [{ v: 99 }] });
  return a + "," + b;
}` },
  { name: "assign-computed-key", fn: "f", ts: `export function f(): any {
  let c = 0; const kk = "k";
  ({ [kk]: c } = { k: 13 });
  return c;
}` },
  { name: "assign-iterable-source", fn: "f", ts: `export function f(): any {
  let a = 0, b = 0;
  [a, b] = new Set([1, 2]);
  return a + "," + b;
}` },
  { name: "assign-expression-value", fn: "f", ts: `export function f(): any {
  let a = 0;
  const z: any = ([a] = [77]);
  const w: any = ({ a } = { a: 88 });
  return a + "|" + z[0] + "|" + w.a;
}` },
  { name: "param-computed-key", fn: "f", ts: `const k = "a";
function take({ [k]: v }: any): any { return v; }
export function f(): any { return take({ a: 5 }); }` },
  { name: "param-computed-key-decl", fn: "f", ts: `export function f(): any {
  const k = "b";
  const { [k]: v, ...rest } = { a: 1, b: 2 };
  return v + "|" + Object.keys(rest).join(",");
}` },
  { name: "param-rest-static-keys", fn: "f", ts: `export function f(): any {
  function take({ a, b, ...r }: any): any { return a + b + "|" + Object.keys(r).sort().join(","); }
  return take({ a: 1, b: 2, c: 3, d: 4 });
}` },
  { name: "param-nested-defaults", fn: "f", ts: `export function f(): any {
  function take([x, [y = 9, z]], { w: { v = 3 } }): any { return x + y + z + v; }
  return take([1, [undefined, 2]], { w: {} });
}` },
  { name: "assign-rest-object-multi", fn: "f", ts: `export function f(): any {
  let x = 0; let r: any = {};
  ({ x, ...r } = { x: 5, y: 6, z: 7 });
  return x + "|" + Object.keys(r).sort().join(",") + "|" + r.y + r.z;
}` },
  { name: "assign-computed-rest", fn: "f", ts: `export function f(): any {
  const k = "b"; let v = 0; let r: any = {};
  ({ [k]: v, ...r } = { a: 1, b: 2, c: 3 });
  return v + "|" + Object.keys(r).sort().join(",");
}` },
  { name: "param-computed-rest-nested", fn: "f", ts: `export function f(): any {
  const k = "a";
  const { [k]: { x, ...r2 }, ...r1 } = { a: { x: 1, y: 2 }, b: 3 };
  return x + "|" + Object.keys(r2).join(",") + "|" + Object.keys(r1).join(",");
}` },
  { name: "param-computed-key-eval-once", fn: "f", ts: `export function f(): any {
  let n = 0;
  const kk = () => { n++; return "a"; };
  const { [kk()]: v, ...r } = { a: 1, b: 2 };
  return v + "|" + n + "|" + Object.keys(r).join(",");
}` },
  { name: "param-computed-default-rest", fn: "f", ts: `export function f(): any {
  const k = "a";
  const { [k]: v = 9, ...r } = { b: 2 };
  return v + "|" + Object.keys(r).join(",");
}` },
  { name: "param-numeric-computed-rest", fn: "f", ts: `export function f(): any {
  const { [1]: v, ...r } = ["x", "y", "z"];
  return v + "|" + Object.keys(r).sort().join(",");
}` },
  { name: "assign-computed-rest-nested", fn: "f", ts: `export function f(): any {
  let x = 0; let r2: any = {}; let r1: any = {};
  ({ a: { ["x"]: x, ...r2 }, ...r1 } = { a: { x: 1, y: 2 }, b: 3 });
  return x + "|" + Object.keys(r2).join(",") + "|" + Object.keys(r1).join(",");
}` },
  { name: "param-computed-logical-key", fn: "f", ts: `export function f(): any {
  const a = 1;
  const { [a && "b"]: v, ...r } = { a: 1, b: 2, c: 3 };
  return v + "|" + Object.keys(r).sort().join(",");
}` },
  { name: "param-computed-rest-method", fn: "f", ts: `class C {
  m({ [this.k]: v, ...r }: any): any { return v + "|" + Object.keys(r).sort().join(","); }
  k = "b";
}
export function f(): any { return new C().m({ a: 1, b: 2, c: 3 }); }` },
  { name: "param-computed-rest-arrow", fn: "f", ts: `export function f(): any {
  const k = "a";
  const g = ({ [k]: v, ...r }: any) => v + "|" + Object.keys(r).sort().join(",");
  return g({ a: 1, b: 2, c: 3 });
}` },
];
