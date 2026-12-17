// Batch 41: host containers holding object-literal handles across the boundary -- the regression gate for POJO materialization.
//
// Background: build.js used to discard the fields (field offset table) returned by compileTS, so in the glue
// makeQzvm received empty fieldEntries -> toJS could not materialize POJO handles back into JS objects ->
// object values held by host containers such as Map/Set/arrays all degraded to undefined.
// The symptom was silent: compilation succeeded, nothing threw, m.size/m.has were correct, only the values were wrong.
// None of the 889 corpus cases covered the "host container holds an object literal" path, so it went undetected for a long time.
module.exports = [
  { name: "host-map-pojo-value", fn: "f", ts: `export function f(): any {
    const out: any = [];
    const obj = { name: "a", n: 7 };
    const m = new Map();
    m.set(1, obj);
    const g = m.get(1);
    out.push(g.name);              // "a" (was undefined)
    out.push(String(g.n));         // "7"
    out.push(String(g === obj));   // "true" (object identity must be preserved)
    out.push(String(m.size));      // "1"
    out.push(String(m.has(1)));    // "true"
    return out.join("|");
  }` },
  { name: "host-map-multi-pojo", fn: "f", ts: `export function f(): any {
    const out: any = [];
    const m = new Map();
    for (let i = 0; i < 3; i++) m.set(i, { v: i * 10 });
    for (let i = 0; i < 3; i++) out.push(String(m.get(i).v));   // 0|10|20
    out.push(String(m.get(9) === undefined));                   // true (missing key)
    return out.join("|");
  }` },
  { name: "host-set-pojo-value", fn: "f", ts: `export function f(): any {
    const out: any = [];
    const s = new Set();
    s.add({ k: "x" });
    s.add({ k: "y" });
    out.push(String(s.size));      // 2 (distinct objects -> two elements)
    return out.join("|");
  }` },
  { name: "host-map-nested-pojo", fn: "f", ts: `export function f(): any {
    const out: any = [];
    const m = new Map();
    m.set("a", { inner: { deep: 42 } });
    const g = m.get("a");
    out.push(String(g.inner.deep));   // 42 (nested POJOs must materialize too)
    return out.join("|");
  }` },
  { name: "host-array-pojo-identity", fn: "f", ts: `export function f(): any {
    const out: any = [];
    const o = { name: "z" };
    const a: any[] = [o];
    out.push(a[0].name);              // "z" (the array path was already correct; guard against regressions)
    out.push(String(a[0] === o));     // "true"
    return out.join("|");
  }` },
];
