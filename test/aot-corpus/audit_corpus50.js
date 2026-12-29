// Differential audit corpus (batch 50): Error subclass own `stack` accessor semantics
// (own property name/descriptor/hasOwn, lazy formatting cache, assignment, delete,
// reassignment creates enumerable data property, TypeError subclass first line).
module.exports = [
  {
    name: "error-stack-own", fn: "f", ts: `export function f(): any {
  class MyErr extends Error { constructor(m: any) { super(m); } }
  const e: any = new MyErr("x");
  const out: any = [];
  out.push(Object.getOwnPropertyNames(e).join(","));
  out.push(Object.hasOwn(e, "stack") ? 1 : 0, e.hasOwnProperty("stack") ? 1 : 0);
  out.push(typeof e.stack);
  out.push(e.stack.split("\\n")[0]);
  const d: any = Object.getOwnPropertyDescriptor(e, "stack");
  out.push(d ? [typeof d.get, typeof d.set, d.enumerable, d.configurable, d.writable ? 1 : 0].join(",") : "none");
  out.push(Object.keys(e).join(","), JSON.stringify(e));
  e.stack = "custom";
  out.push(e.stack);
  delete e.stack;
  out.push(Object.hasOwn(e, "stack") ? 1 : 0, e.stack === undefined ? 1 : 0);
  e.stack = "re";
  out.push(e.stack, Object.keys(e).join(","), Object.hasOwn(e, "stack") ? 1 : 0);
  return out.join("|");
}`,
  },
  {
    name: "error-stack-cache-and-types", fn: "f", ts: `export function f(): any {
  class BErr extends TypeError { constructor(m: any) { super(m); } }
  const out: any = [];
  const t: any = new BErr("t");
  out.push(t.stack.split("\\n")[0]);
  t.name = "Renamed";
  out.push(t.stack.split("\\n")[0]);
  const u: any = new BErr("u");
  u.name = "Y";
  out.push(u.stack.split("\\n")[0]);
  u.stack = 42;
  out.push(typeof u.stack, u.stack);
  delete u.stack;
  out.push(u.stack === undefined ? 1 : 0, "stack" in u ? 1 : 0, Object.hasOwn(u, "stack") ? 1 : 0);
  const w: any = new BErr("w");
  delete w.stack;
  w.stack = 5;
  const dw: any = Object.getOwnPropertyDescriptor(w, "stack");
  out.push(w.stack, dw.value, dw.enumerable, dw.writable, dw.configurable, dw.get === undefined ? 1 : 0);
  out.push(Object.keys(w).join(","), JSON.stringify(w), Object.getOwnPropertyNames(w).join(","));
  return out.join("|");
}`,
  },
  {
    name: "error-stack-inheritance", fn: "f", ts: `export function f(): any {
  class BaseErr extends Error { constructor(m: any) { super(m); } }
  class SubErr extends BaseErr { constructor(m: any) { super(m); } }
  const out: any = [];
  const e: any = new SubErr("m");
  out.push(e.stack.split("\\n")[0], Object.hasOwn(e, "stack") ? 1 : 0, "stack" in e ? 1 : 0);
  e.stack = "z";
  const d: any = Object.getOwnPropertyDescriptor(e, "stack");
  out.push(typeof d.get, typeof d.set, d.enumerable, d.configurable, e.stack);
  delete e.stack;
  out.push("stack" in e ? 1 : 0, Object.hasOwn(e, "stack") ? 1 : 0);
  return out.join("|");
}`,
  },
];
