// 快路径（纯 number）：fib 递归 + 循环
function fib(n: number): number {
  if (n < 2) return n;
  return fib(n - 1) + fib(n - 2);
}
function numWork(iters: number): number {
  let s = 0;
  for (let i = 0; i < iters; i++) s = s + fib(20 + (i % 5));
  return s;
}
// tagged（对象 I/O）：创建对象 + 属性访问 + 数值累加
function objWork(n: any): any {
  let total = 0;
  for (let i = 0; i < n; i++) {
    const r = { id: i, sq: i * i, tag: "r" };
    total = total + r.id + r.sq;
  }
  return total;
}
// tagged 数值精度：累加超 32 位（f64 rep 精确；旧 i32 31 位模型会溢出）
function bigAcc(n: unknown): unknown {
  let total = 0;
  for (let i = 0; i < n; i++) total = total + 1000000000;
  return total;
}

// tagged 数组方法：push/pop/length/索引
function arrWork(n: any): any {
  let a = [1, 2];
  for (let i = 0; i < n; i++) a.push(i);
  const last = a.pop();
  let s = 0;
  for (let i = 0; i < a.length; i++) s = s + a[i];
  return s + last;
}

// try/catch/finally + throw（同函数结构化跳转）
function tryWork(): any {
  let out = 0;
  try {
    for (let i = 0; i < 10; i++) {
      if (i === 3) throw "stop";
      out = out + i;
    }
  } catch (e) {
    out = out + e.length;
  } finally {
    out = out + 1000;
  }
  return out;
}

// 数组方法：宿主派发（arrRead/doArrMethod），含回调（map/filter/reduce 经 closure_call）
function arrMethods(): any {
  const a = [3, 1, 2];
  const joined = a.join("-");               // "3-1-2" len=5（不改 a）
  const idx = a.indexOf(1);                 // 1
  const sl = a.slice(1).length;             // 2（不改 a）
  const rev = a.reverse()[0];               // a→[2,1,3]，rev=2
  const mapped = a.map((x: any) => x * 2)[0];       // 2*2=4
  const acc = [1, 2, 3].reduce((s: any, x: any) => s + x, 0);  // 6
  const filtered = [1, 2, 3].filter((x: any) => x > 1).length; // 2
  const sp = "a,b,c".split(",").length;     // 3
  return joined.length + idx + sl + rev + mapped + acc + filtered + sp;  // 5+1+2+2+4+6+2+3 = 25
}

// push/pop/length 后接方法，验证句柄别名不失效
function arrAlias(): any {
  const a = [1, 2];
  const b = a;
  a.push(3);
  b.reverse();
  return a[0] * 100 + b.length;             // b=a 同句柄：[3,2,1] → 3*100+3 = 303
}

// split → 索引访问（此前 split 返回 JS 句柄，wasm 侧索引读垃圾）
function splitIndex(): any {
  const parts = "x|y|z".split("|");
  return parts[2] + parts.length;           // "z" + 3 → "z3"
}

// null/undefined/true/false 字面量（此前 tagged 路径直接抛「不支持的表达式」）
function literals(): any {
  let n = null;
  let u = undefined;
  return (n === null ? 1 : 0) + (u === undefined ? 1 : 0) + (!n ? 1 : 0)
       + (true ? 1 : 0) + (false ? 0 : 1);   // 1+1+1+1+1 = 5
}

// 数组 .length= 赋值：截断 / 扩容补 undefined / 读回
function arrLengthSet(): any {
  const a = [1, 2, 3];
  a.length = 1;                              // 截断 → [1]
  const t = a.length;                        // 1
  a.length = 3;                              // 扩容 → [1,undefined,undefined]
  const isUndef = a[2] === undefined ? 1 : 0;// 1
  const j = [1, 2].map((x: any) => x).length;// 2
  return t * 100 + isUndef * 10 + j;         // 100 + 10 + 2 = 112
}

// 回归：数字→十进制含负号。numstr 原用无符号 div/rem，负数产出垃圾（-42 → 18446744073709551574）。
function negNumStr(): any {
  let s = "";
  s = s + (-42);
  s = s + "|" + (-7);
  s = s + "|" + 5000000000;
  return s;                                  // "-42|-7|5000000000"
}

// 回归：wasm 串 → JS 串转换（qzvm._utf8）。非 ASCII 走 UTF-8 解码路径。
function utf8Str(): any {
  let s = "héllo ";
  s = s + "世界";
  s = s + "😀";                             // 4 字节序列（代理对）
  return s;                                 // "héllo 世界😀"
}
// 大 ASCII 串：>65535 字节 → 走 _utf8 ASCII 快路径的分块 String.fromCharCode.apply。
function bigAscii(): any {
  let s = "";
  for (let i = 0; i < 70000; i++) s = s + "a";
  return s.length * 10 + (s.charAt(0) === "a" ? 1 : 0);  // 700001
}

// 数组越界写：a[k]=v（k>=len）走 arr_set_index 原语——必须写回 wasm 内存，
// 否则后续快路径读回旧值（复审 C2：静默丢数据）。
function arrGrowWrite(): any {
  const a: any[] = [1, 2];
  a[5] = 42;
  return a[5] + a.length * 10;              // 42 + 60 = 102
}

// 字符串值相等：运行期拼接串与字面量内容相同但偏移不同（复审 C1）。
function strConcatEq(): any {
  const a = "" + "ab";
  const b = "ab";
  return (a === b ? 1 : 0) + (a.length === 2 ? 10 : 0);   // 11
}

// delete 语义探针：属性删除后 in/读值/键序都应更新；数组元素删除留洞但保长度。
function delPropIn(): any {
  const o: any = { x: 1, y: 2 };
  const before = ("x" in o);
  delete o.x;
  return (before ? 1 : 0) + (("x" in o) ? 10 : 0) + (o.x === undefined ? 100 : 0)
       + (Object.keys(o).join(",") === "y" ? 1000 : 0);      // V8: 1101
}

function delElemIn(): any {
  const a: any = [1, 2, 3];
  delete a[1];
  return ((1 in a) ? 1 : 0) + (a[1] === undefined ? 10 : 0) + (a.length === 3 ? 100 : 0)
       + (Object.keys(a).join(",") === "0,2" ? 1000 : 0);    // V8: 1110
}

class DelProbe {
  t: number = 3;
  m(): number { return 7; }
}

// 实例字段删除走同一槽写；原型上的方法删不掉且 delete 返回 true（JS 语义）。
function delInstField(): any {
  const p: any = new DelProbe();
  delete p.t;
  return (p.t === undefined ? 1 : 0) + (("t" in p) ? 10 : 0) + (p.m() === 7 ? 100 : 0)
       + ((delete p.m) ? 1000 : 0) + ((delete p.nope) ? 10000 : 0);   // V8: 11101
}

// 自有访问器条目必须随删除一起摘除，否则删完仍走 getter；摘除后同名赋值落普通字段。
function delAccessor(): any {
  const o: any = { get gv(): number { return 5; }, set gv(v: number) { } };
  const before: any = o.gv;
  delete o.gv;
  const after: any = o.gv;
  return (before === 5 ? 1 : 0) + (after === undefined ? 10 : 0)
       + (("gv" in o) ? 100 : 0);                                           // V8: 11
}

// unshift 展开实参：非标识符接收者 + spread 不走 arr_apply 快分支，落通用 method_call →
// doArrMethod，此前只插 a0，其余实参静默丢失（o.a.unshift(...[1,2,3]) → [1,9] 而非 [1,2,3,9]）。
function arrUnshiftSpread(): any {
  const o: any = { a: [9] };
  const xs: any[] = [1, 2, 3];
  const n = o.a.unshift(...xs);
  return n + ":" + o.a.join(",");
}

// splice 带插入项：method_spread 的溢出槽传整个实参数组（ovf[0] = 实参 0），而宿主约定
// ovf[0] 是已在 a3 的实参 3 的哑元，doArrMethod 的 splice 又完全不看溢出槽 →
// 第 3 个参数起（插入项）静默丢失：splice(...[1,2,8]) 得 [1,4] 而非 [1,8,4]。
function arrSpliceSpread(): any {
  const a: any = [1, 2, 3, 4];
  const d = a.splice(...[1, 2, 8] as any);
  return d.join(",") + "|" + a.join(",");
}

// toSpliced 带插入项：与 splice 同病，doArrMethod 的 toSpliced 只看 a2、a3，
// 第 4 个实参起落溢出槽 ex 被忽略 → a.toSpliced(1,2,8,9,10) 得 [1,8,9,4] 而非 [1,8,9,10,4]。
function arrToSplicedExtra(): string {
  const a = [1, 2, 3, 4];
  const r = (a as number[] & { toSpliced(...xs: number[]): number[] }).toSpliced(1, 2, 8, 9, 10);
  return r.join(",") + "|" + a.join(",");
}

// with 的越界索引：doArrMethod 对负索引用 slice 拼接（越界静默成 no-op）且从不校验范围
// （JS：索引 ≥ length 或 < -length → RangeError）；缺索引时 toJS(undefined) 直接落 0。
function copyRangeOob(): any {
  const a: any = [1, 2, 3];
  let w = "";
  try { a.with(5, 9); } catch (e: any) { w = w + (e instanceof RangeError ? 1 : 0); }
  try { a.with(-5, 9); } catch (e: any) { w = w + (e instanceof RangeError ? 1 : 0); }
  try { a.with(3, 9); } catch (e: any) { w = w + (e instanceof RangeError ? 1 : 0); }
  return w + "|" + a.with(2, 9).join(",");   // V8: 111|1,2,9
}

// toSpliced 的 start 不抛错而是夹取（与 splice 同）；deleteCount 负数/小数按 ToIntegerOrInfinity 夹取。
function toSplicedRange(): any {
  const a: any = [1, 2, 3];
  return a.toSpliced(5, 1, 9).join(",") + "|" + a.toSpliced(-5, 1, 9).join(",") + "|"
       + a.toSpliced(1, -2, 8).join(",") + "|" + a.toSpliced(1.7, 1.9, 8).join(",");   // V8: 1,2,3,9|9,2,3|1,8,2,3|1,8,3
}

// 缺索引：a.with() 的 index 是 undefined → ToIntegerOrInfinity = 0 → 等价 with(0, undefined)。
function withNoIndex(): any {
  const a: any = [1, 2, 3];
  return a.with().join(",") + "|" + a.join(",");   // V8: ,2,3|1,2,3
}

// 负索引 with 与 toSpliced 的合法负值（-1/-length）仍必须正确（守修复不过界）
function copyRangeNegOk(): any {
  const a: any = [1, 2, 3, 4];
  return a.with(-3, 9).join(",") + "|" + a.toSpliced(-4, 1, 8).join(",") + "|" + a.with(-1, 7).join(",");
}

// at index conversion follows ToIntegerOrInfinity: undefined and NaN both become 0.
// It used Math.trunc directly, so both stayed NaN and every lookup was undefined.
function atIndexConv(): any {
  const a: any = [1, 2, 3];
  const s: any = "abc";
  return String(a.at()) + "|" + String(a.at(NaN)) + "|" + String(a.at(-1)) + "|"
       + String(s.at()) + "|" + String(s.at(NaN)) + "|" + String(s.at(1.9));   // V8: 1|1|3|a|a|b
}

// null is a real argument, not an absent slot: the slot filter must drop only
// undefined placeholders. It dropped null too, so push(...[null]) and
// concat(null) silently lost the argument.
function nullArgPresence(): any {
  const o: any = { a: [1], s: "x" };
  const n = o.a.push(...[null]);
  return n + "|" + o.a.concat(null).join(",") + "|" + o.a.length + "|" + o.s.concat(null, 1);
}

// Argument presence: an absent slot and an explicit undefined argument are
// different. The host used to infer presence from the slot value being
// undefined, so toSpliced(1, undefined) deleted to the end, toSpliced() deleted
// everything, splice(...[1, undefined]) removed items and a reduce initial value
// of undefined was ignored.
function argPresenceArr(): any {
  const o: any = { a: [1, 2, 3] };
  const a1 = o.a.toSpliced(1, undefined).join(",");
  const a2 = o.a.toSpliced().join(",");
  const d = o.a.splice(...[1, undefined]);
  const r = [2].reduce(...[((x: any, y: any) => String(x) + ":" + String(y)) as any, undefined]);
  const li = o.a.lastIndexOf(1, undefined);
  return a1 + "|" + a2 + "|" + d.length + "|" + o.a.join(",") + "|" + r + "|" + li;   // V8: 1,2,3|1,2,3|0|1,2,3|undefined:2|0
}

// Same presence rule for values: push and concat must keep undefined and null.
function argPresenceVal(): any {
  const o: any = { a: [] as any[] };
  const n = o.a.push(...[undefined, null, 1]);
  const s: any = "x";
  return n + "|" + o.a.length + "|" + String(o.a[0]) + "|" + String(o.a[1]) + "|" + s.concat(undefined, null, 1);   // V8: 3|3|undefined|null|xundefinednull1
}

// matchAll returns an iterator (next/done/value), not an eagerly collected array.
// The string-method host used to wrap it in Array.from, so `.next()` did not exist.
function matchAllIter(): any {
  const s: any = "a1b2";
  const it: any = s.matchAll(/\d/g);
  const first = it.next();
  const second = it.next();
  return first.value[0] + "|" + second.value[0] + "|" + it.next().done;   // V8: 1|2|true
}

// arr_apply: multi-argument array method on a dynamic receiver (no spread).
// The in-module host exported it with a different signature than the qz.*
// contract (instantiation LinkError) and called a named function instead of
// applying the method to the receiver.
function arrApplyMulti(): any {
  const o: any = { a: [9] };
  const n = o.a.push(1, 2);
  o.a.unshift(3, 4);
  const d = o.a.splice(1, 2, 7);
  return n + "|" + o.a.join(",") + "|" + d.join(",");   // V8: 3|3,7,1,2|4,9
}

// Array callbacks on the in-module host: reduceRight was not implemented (fell
// through to the JS fallback, which cannot call a wasm callback -> 0), and the
// thisArg of map/filter/... was dropped.
function cbReduceRight(): any {
  const o: any = { a: [1, 2, 3] };
  return o.a.reduceRight((acc: any, x: any, i: any) => acc + ":" + x + ":" + i, "s")
       + "|" + [2].reduceRight(...[((x: any, y: any) => String(x) + ":" + String(y)) as any, undefined]);   // V8: s:3:2:2:1:1:0|undefined:2
}
function cbThisArg(): any {
  const o: any = { a: [1, 2] };
  const ctx: any = { k: 5 };
  const f = function (this: any, v: any, i: any, arr: any) { return v + this.k + i + arr.length; };
  return o.a.map(f, ctx).join(",") + "|" + o.a.filter(f, ctx).join(",");   // V8: 8,10|1,2
}

// A host method that throws must reach the wasm catch: the in-module fallback
// swallowed the QuickJS exception and returned 0, so try/catch never ran.
function errFromHostMethod(): any {
  const o: any = { s: "ab" };
  try { o.s.repeat(-1); return "no-throw"; } catch (e: any) { return String(e instanceof RangeError) + ":" + e.name; }   // V8: true:RangeError
}

// o["key"] must read the same POJO slot as o.key. The in-module host materialized
// a JS copy that cannot carry closure values, so a method stored in a field read
// undefined through the index form.
function elemKeyRead(): any {
  const o: any = { f: (x: any) => x === null ? "null" : String(x), n: 7 };
  const h = o["f"];
  return typeof h + "|" + String(o["f"](null)) + "|" + String(o["n"]) + "|" + String(o["missing"]);   // V8: function|null|7|undefined
}

// Symbol identity survives host round-trips: Symbol.for returns the same
// registered symbol, Symbol() a fresh one. Both hosts compared handle indices,
// so two calls gave different handles for the same symbol.
function symEq(): any {
  const a = Symbol.for("qz");
  return [a === Symbol.for("qz"), Symbol("x") === Symbol("x")].join("|");   // V8: true|false
}

// Promise construction: the executor runs synchronously and resolve is a
// callable host function. `new Promise` used to be a compile error in the
// tagged backend, and the in-module host did not materialize closures.
function promiseCtor(): any {
  let ran = 0;
  const p: any = new Promise<number>((resolve) => { ran = 7; resolve(1); });
  return ran + "|" + typeof p + "|" + typeof p.then;   // V8: 7|object|function
}

// The then callback is a microtask: a second export reads the settled value
// after the harness has ticked.
let promiseOut = 0;
function promiseAsyncStart(): any {
  new Promise<number>((resolve) => { resolve(41); }).then((v: any) => { promiseOut = v + 1; });
  return "started";
}
function promiseAsyncValue(): any { return promiseOut; }

// Timers: the host timer table fires from the tick loop (in-module) or the
// native event loop (JS host). clearTimeout must cancel before the tick.
let timerFired = 0;
function timerStart(): any {
  const id: any = setTimeout(() => { timerFired = timerFired + 1; }, 0);
  return typeof id;   // V8: number
}
function timerValue(): any { return timerFired; }
function timerCleared(): any {
  const id: any = setTimeout(() => { timerFired = timerFired + 100; }, 0);
  clearTimeout(id);
  return timerFired;
}

// queueMicrotask and setImmediate: both defer, read back after a tick.
let microRan = 0;
function microtaskStart(): any { queueMicrotask(() => { microRan = microRan + 1; }); return microRan; }   // 0
function microtaskValue(): any { return microRan; }
let immediateRan = 0;
function immediateStart(): any { setImmediate(() => { immediateRan = immediateRan + 1; }); return immediateRan; }   // 0
function immediateValue(): any { return immediateRan; }

// performance.now(): the guest provides a monotonic clock object; the JS host
// has Node's global. Both return a positive number.
function perfNow(): any {
  const t = performance.now();
  return typeof t + "|" + (t > 0);   // V8: number|true
}

// TextEncoder/TextDecoder: the guest provides UTF-8 codecs (the JS host has
// Node's). Lone surrogates encode as U+FFFD and invalid bytes decode to U+FFFD.
function textCodec(): any {
  const bytes: any = new TextEncoder().encode("héllo 世界");
  const back: any = new TextDecoder().decode(bytes);
  const lone: any = new TextEncoder().encode("\uD800");
  const bad: any = new TextDecoder().decode(new Uint8Array([0x61, 0xff, 0x62]));
  return bytes.length + "|" + back + "|" + lone.length + "|" + bad;   // V8: 13|héllo 世界|3|a�b
}

// Legacy encodings: the guest's native TextDecoder implements the full WHATWG encoding set
// (QZ_WITH_NONUTF_ENCODINGS=ON). The Node host supports the same labels.
function textCodecLegacy(): any {
  const gbk: any = new TextDecoder("gbk").decode(new Uint8Array([0xD6, 0xD0, 0xB9, 0xFA]));
  const sjis: any = new TextDecoder("shift_jis").decode(new Uint8Array([0x82, 0xA0]));
  return gbk + "|" + sjis;   // V8: 中国|あ
}

// Builtin globals inside a lambda resolve at call time. They used to be
// captured into an env cell that the initializer never wrote, so `Math`
// read back undefined inside the closure.
function builtinCapture(n: any): any {
  const f = () => Math.max(n, 3);
  return f();   // V8: max(n, 3)
}
