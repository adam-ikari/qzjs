#!/usr/bin/env node
/* qzvm.js — qz.* 运行时（f64 NaN-box 值模型，32/64 位宿主通用）。
 *
 * 值模型（i64）：
 *   - 数值：直接是 f64 的 IEEE-754 位型（i64.reinterpret_f64），对齐 TS number 53 位精度。
 *   - 句柄：高 16 位 = 0x7FF9/0x7FFA(串)/0x7FFB(数组) 等 NaN 位型；canonical NaN 高 16 位是
 *           0x7FF8 —— 该值**禁用**为标签（宿主 box(NaN) 恰产此位型，会与 NaN 相撞）。
 *           低 32 位存表索引/偏移。判定「是句柄」= 高 16 位 ∈ {0x7FF9, 0x7FFA, 0x7FFB}。
 * 该表示与宿主字长无关：wasm f64 恒为 IEEE-754 double，32 位宿主由 wamrc 降到软/硬浮点，
 * 数值语义（含 >2^31 的整数）不变 —— 故 32/64 位设备共用同一表示，无需按目标位宽切换。
 * 跨界（wasm import ↔ JS）用 BigInt 传 i64。
 *
 * 用法: const { makeQzvm } = require('./qzvm.js');
 *       const qz = makeQzvm(["k0","k1",...]);   // strings 由 emitter 输出
 *       new WebAssembly.Instance(module, { qz });
 */
"use strict";

const TAG = 0x7ff9_0000_0000_0000n;      // 句柄标记（高 16 位 0x7FF9）
const TAG_HI = 0x7ff9n;                   // 高 16 位比较值
const STR_HI = 0x7ffan;                   // 字符串句柄高 16 位
const BOOL_HI = 0x7ffcn;                  // 布尔句柄高 16 位（0x7FFC|低32=0/1）
const INST_HI = 0x7ffen;                  // 类实例句柄高 16 位（0x7FFE|低32=内存 offset；[off:i32]=clsId）
const HOST_TAG = 0x7ffd_0000_0000_0000n;  // 宿主对象句柄标记（0x7FFD|低32=handles 索引）
/* QZ 契约版本：必须与 emit/consts.js 的 QZ_CONTRACT_VERSION 和 guest_entry.c 一致
 * （check_qz_signatures.mjs 校验）。产物导出的 __qz_contract 与此不符即拒绝绑定。 */
const QZ_CONTRACT_VERSION = 1;
/* 引用计数块头（每个 bump 分配前置 16 字节）——必须与 emitter.js 的同名常量**逐字一致**，
 * 否则两侧对同一块内存的解释不同（链推进错位 = 静默 corruption）。
 *   [hdr+0]=rc  [hdr+4]=size(含头)  [hdr+8]=kind  [hdr+12]=nslots
 * 分配返回数据区偏移（hdr+16），故字段偏移 [0]/[4]/[8]… 语义不变。 */
const RC_HDR = 16;
const K_PLAIN = 0;    // 无子引用（字符串、num 数组、闭包环境）
const K_POJO  = 1;    // 槽 [8, size) 每 8 字节一个句柄
const K_ARR   = 2;    // 头 [0]=len [4]=cap [8]=dataOff；子引用在 dataOff 起每 8 字节
const CLO_HI = 0x7fffn;                   // 闭包值（函数）句柄高 16 位（0x7FFF|低32=cell offset）
const BIG_HI = 0x7ff8n;                    // BigInt 句柄高 16 位（0x7FF8|低32=handles 槽，handles[槽]=JS BigInt）
const HOLE = 0x7ff9000000000002n;         // 数组「洞」（稀疏）：读作 undefined，数组方法跳过，JSON → null
const HOST_HI = 0x7ffdn;                  // 类实例句柄高 16 位（0x7FFE|低32=内存 offset；[off:i32]=clsId）
// 内建全局分派：名 → JS 函数（参数个数由调用点传入的 n 决定，见 builtin）。
// AOT 产物经 qz.builtin(nameId, a0..a3) 调；未列出的报「未实现」。
const BUILTIN_FNS = {
  "Math.floor": Math.floor, "Math.ceil": Math.ceil, "Math.round": Math.round,
  "Math.trunc": Math.trunc, "Math.sign": Math.sign, "Math.abs": Math.abs,
  "Math.sqrt": Math.sqrt, "Math.cbrt": Math.cbrt, "Math.exp": Math.exp,
  "Math.log": Math.log, "Math.log2": [Math.log2, 1], "Math.log10": [Math.log10, 1],
  "Math.sin": Math.sin, "Math.cos": Math.cos, "Math.tan": Math.tan,
  "Math.asin": Math.asin, "Math.acos": Math.acos, "Math.atan": Math.atan,
  "Math.atan2": [Math.atan2, 2], "Math.pow": Math.pow, "Math.hypot": Math.hypot,
  "Math.max": Math.max, "Math.min": Math.min,
  "Date.now": [Date.now, 0], "Date.parse": [Date.parse, 1], "Date.UTC": Date.UTC,
  "Object.prototype": Object.prototype, "Array.prototype": Array.prototype, "String.prototype": String.prototype,
  "Number.prototype": Number.prototype, "Function.prototype": Function.prototype, "Object.getOwnPropertySymbols": Object.getOwnPropertySymbols,
  "String": String, "Number": Number, "Boolean": Boolean, "String.raw": String.raw,
  "parseInt": parseInt, "parseFloat": parseFloat,
  "isNaN": isNaN, "isFinite": isFinite,
  "atob": atob, "btoa": btoa,
  "JSON.stringify": JSON.stringify, "JSON.parse": JSON.parse,
  "Object.keys": Object.keys, "Object.values": Object.values, "Object.entries": Object.entries,
  "Object.keysIn": (o) => { const out = []; if (o != null) for (const k in o) out.push(k); return out; },   // for-in 键（含继承可枚举）
  "Object.freeze": Object.freeze, "Object.seal": Object.seal, "Object.isFrozen": Object.isFrozen, "Object.isSealed": Object.isSealed,
  "Object.preventExtensions": Object.preventExtensions, "Object.isExtensible": Object.isExtensible,
  "Object.getOwnPropertyNames": Object.getOwnPropertyNames, "Object.getPrototypeOf": Object.getPrototypeOf,
  "Object.create": Object.create, "Object.defineProperty": Object.defineProperty,
  // Object.assign 见 builtin 特殊分支（就地写 POJO/实例并返回目标）
  "Object.is": Object.is, "Object.fromEntries": Object.fromEntries,
  "Object.hasOwn": Object.hasOwn, "Object.groupBy": Object.groupBy, "Map.groupBy": Map.groupBy,
  "Object.getOwnPropertyDescriptor": Object.getOwnPropertyDescriptor, "Object.getOwnPropertyDescriptors": Object.getOwnPropertyDescriptors,
  "Array.isArray": Array.isArray, "Array.from": Array.from, "Array.of": Array.of,
  "Number.isInteger": Number.isInteger, "Number.isNaN": Number.isNaN, "Number.isFinite": Number.isFinite,
  "Number.isSafeInteger": Number.isSafeInteger,
  "Number.parseInt": Number.parseInt, "Number.parseFloat": Number.parseFloat,
  "Object.isFrozen": Object.isFrozen, "Object.isSealed": Object.isSealed, "Object.isExtensible": Object.isExtensible,
  "Object.getOwnPropertyNames": Object.getOwnPropertyNames, "Object.getPrototypeOf": Object.getPrototypeOf,
  "Object.seal": Object.seal, "Object.preventExtensions": Object.preventExtensions,
  "Object.create": Object.create, "Object.defineProperty": Object.defineProperty,
  "encodeURIComponent": encodeURIComponent, "decodeURIComponent": decodeURIComponent,
  "encodeURI": encodeURI, "decodeURI": decodeURI,
  "Math.expm1": Math.expm1, "Math.log1p": Math.log1p, "Math.clz32": Math.clz32, "Math.imul": Math.imul,
  "Math.fround": Math.fround, "Math.sinh": Math.sinh, "Math.cosh": Math.cosh, "Math.tanh": Math.tanh,
  "Math.asinh": Math.asinh, "Math.acosh": Math.acosh, "Math.atanh": Math.atanh,
  "String.raw": (t, ...v) => String.raw(t, ...v),
  "String.fromCharCode": String.fromCharCode, "String.fromCodePoint": String.fromCodePoint,
};
// 内建全局常量（属性读非调用）：Math.PI 等。
// 内建构造器（new X(...) / X(...)）：宿主直接调用（返回宿主对象句柄 0x7FFD）。
const BUILTIN_CTORS = new Set(["Error", "TypeError", "RangeError", "SyntaxError", "ReferenceError",
  "EvalError", "URIError", "Map", "Set", "WeakMap", "WeakSet", "WeakRef", "FinalizationRegistry", "Date", "Array", "Object", "RegExp", "Promise", "Proxy",
  "Uint8Array", "Int8Array", "Uint16Array", "Int16Array", "Uint32Array", "Int32Array", "Float32Array", "Float64Array", "BigInt64Array", "BigUint64Array", "ArrayBuffer", "DataView", "URL", "URLSearchParams", "File", "Blob", "TextEncoder", "TextDecoder"]);
// ES 规范「无 [[Call]]」的内建构造器：普通调用必须 TypeError（Map()/Set()/WeakMap()/Proxy），
// 与 V8/规范一致。其余（Date/RegExp/Array/TypedArray/Error 族…）无 new 也可调用。
const BUILTIN_REQUIRE_NEW = new Set(["Map", "Set", "WeakMap", "WeakSet", "WeakRef", "FinalizationRegistry", "Proxy"]);

const BUILTIN_CONSTS = {
  "Symbol.iterator": Symbol.iterator, "Symbol.asyncIterator": Symbol.asyncIterator, "Symbol.hasInstance": Symbol.hasInstance,
  "Symbol.isConcatSpreadable": Symbol.isConcatSpreadable, "Symbol.toPrimitive": Symbol.toPrimitive, "Symbol.toStringTag": Symbol.toStringTag,
  "Math.PI": Math.PI, "Math.E": Math.E, "Math.LN2": Math.LN2, "Math.LN10": Math.LN10,
  "Math.LOG2E": Math.LOG2E, "Math.LOG10E": Math.LOG10E, "Math.SQRT2": Math.SQRT2, "Math.SQRT1_2": Math.SQRT1_2,
  "Number.MAX_SAFE_INTEGER": Number.MAX_SAFE_INTEGER, "Number.MIN_SAFE_INTEGER": Number.MIN_SAFE_INTEGER,
  "Number.MAX_VALUE": Number.MAX_VALUE, "Number.MIN_VALUE": Number.MIN_VALUE,
  "Number.EPSILON": Number.EPSILON, "Number.POSITIVE_INFINITY": Number.POSITIVE_INFINITY,
  "Number.NEGATIVE_INFINITY": Number.NEGATIVE_INFINITY, "Number.NaN": Number.NaN,
};
const MASK32 = 0xffff_ffffn;
const _ab = new ArrayBuffer(8);
const _dvw = new DataView(_ab);
function _writeF64(n, le) { _dvw.setFloat64(0, n, le); return _dvw.getBigInt64(0, le); }
function _readF64(b, le) { _dvw.setBigInt64(0, b, le); return _dvw.getFloat64(0, le); }
// UTF-8 字节 → 字符串（wasm 字符串句柄低 32 位 = offset，字节在 offset+4 起；u8 = 线性内存视图）。
// 不依赖宿主是否提供 TextDecoder（standalone JS host 可能没有，guest 有 C 原生实现但批量解码更快），故两条路径：
//   ① ASCII 快路径（绝大多数场景）：Uint32Array 批量测高位（4 字节/次），命中则直接
//      String.fromCharCode.apply(null, u8.subarray(...))——免 JS 逐字节解码。1MB ≈ 27ms。
//   ② 非 ASCII：逐字节解 UTF-8 → UTF-16 code unit 到定长缓冲，每 65535（apply 参数上限）
//      一次 fromCharCode.apply。1MB ≈ 85ms。
//   旧实现逐字节 r += fromCharCode：每字符一次 JS_ConcatString，1MB ≈ 100ms+。
function _utf8(u8, s, e) {
    const CH = 65535;
    // ── ① ASCII 检测 + 快路径 ──
    if (u8.byteOffset === 0) {
        let ascii = true, i = s;
        const aStart = (s + 3) & ~3;
        for (; i < aStart && i < e; i++) if (u8[i] >= 0x80) { ascii = false; break; }
        if (ascii && e - aStart >= 4) {
            const u32 = new Uint32Array(u8.buffer, aStart, (e - aStart) >> 2);
            const n32 = u32.length;
            for (let k = 0; k < n32; k++) if (u32[k] & 0x80808080) { ascii = false; break; }
            i = aStart + (n32 << 2);
        }
        if (ascii) for (; i < e; i++) if (u8[i] >= 0x80) { ascii = false; break; }
        if (ascii) {
            if (e - s <= CH) return String.fromCharCode.apply(null, u8.subarray(s, e));
            const chunks = [];
            for (let k = s; k < e; k += CH) chunks.push(String.fromCharCode.apply(null, u8.subarray(k, k + CH < e ? k + CH : e)));
            return chunks.join("");
        }
    }
    // ── ② 非 ASCII：UTF-8 解码 ──
    const buf = new Array(CH);
    let r = "", i = s, pending = -1;
    while (i < e || pending >= 0) {
        let n = 0;
        while (n < CH && (i < e || pending >= 0)) {
            if (pending >= 0) { buf[n++] = pending; pending = -1; continue; }
            const c = u8[i++];
            if (c < 0x80) buf[n++] = c;
            else if (c < 0xe0) buf[n++] = ((c & 0x1f) << 6) | (u8[i++] & 0x3f);
            else if (c < 0xf0) buf[n++] = ((c & 0x0f) << 12) | ((u8[i++] & 0x3f) << 6) | (u8[i++] & 0x3f);
            else {
                const cp = ((c & 7) << 18) | ((u8[i++] & 0x3f) << 12) | ((u8[i++] & 0x3f) << 6) | (u8[i++] & 0x3f);
                const x = cp - 0x10000;
                buf[n++] = 0xd800 + (x >> 10);
                const lo = 0xdc00 + (x & 0x3ff);
                if (n < CH) buf[n++] = lo; else pending = lo;
            }
        }
        r += n === CH ? String.fromCharCode.apply(null, buf) : String.fromCharCode.apply(null, buf.slice(0, n));
    }
    return r;
}

function makeQzvm(strings, opts) {
  const handles = [undefined, null];      // index 0=undefined、1=null（固定槽，供 wasm 内 null 字面量用 0x7FF9|1）；其余从 2 起
  const timers = new Map();              // timer id → {h: 原生句柄, repeat}
  let nextTimerId = 1;

  const numToBits = (n) => _writeF64(n, true);
  const bitsToNum = (b) => _readF64(BigInt.asIntN(64, b), true);
  const isH = (b) => (BigInt(b) >> 48n) === TAG_HI;
  const isCloH = (b) => (BigInt(b) >> 48n) === CLO_HI;
  // 闭包值 → JS 函数包装（宿主侧调用回调，如 sort(cmp)/map(fn)）
  const cloProps = new Map();      // 闭包 cell offset → 稳定包装函数（属性读写共用）
  const cloWrap = (b) => {
    const f = function (...args) {   // JS this → receiver（对象属性上的闭包作方法调用：obj.m() 的 this = obj）
      const a0 = args[0] === undefined ? TAG : ret(args[0]);
      const a1 = args[1] === undefined ? TAG : ret(args[1]);
      const a2 = args[2] === undefined ? TAG : ret(args[2]);
      const a3 = args[3] === undefined ? TAG : ret(args[3]);
      const ovfA = args.length > 3 ? arrWriteback(args.slice(3)) : undefined;   // ovf[0] = 实参 3（已在 a3）
      const rv = (this === undefined || this === null) ? TAG : bitsOf(this);
      return toJS(closureCall(b, a0, a1, a2, a3, ovfA, rv));
    };
    cloOf.set(f, b);            // 往返：再交回 wasm 时还原闭包句柄
    try {                                        // Function.prototype.toString → 源码原文（JS 语义）
      const off0 = Number(BigInt.asUintN(64, b) & 0xffff_ffffn);
      const fi0 = mem ? new DataView(mem.buffer).getUint32(off0, true) : -1;
      const src0 = lamMeta && lamMeta[fi0] && lamMeta[fi0].src;
      if (src0) Object.defineProperty(f, "toString", { value: () => src0, configurable: true });
      // cell [off+16] = arrow flag: arrows have no `prototype`, so `x instanceof arrow` must throw
      // (V8) instead of returning false. A plain wrapper function always carries one.
      if (mem && off0 + 20 <= mem.buffer.byteLength && (new DataView(mem.buffer).getInt32(off0 + 16, true) & 1)) {
        // `prototype` on a function object is non-configurable, so plain assignment is the only way to
        // drop it; mirrors an arrow's "no prototype" for instanceof checks.
        f.prototype = undefined;
        Object.defineProperty(f, "__qzArrow", { value: true, configurable: true, enumerable: false });
      }
    } catch (_) {}
    return f;
  };
  const isStrH = (b) => (BigInt(b) >> 48n) === STR_HI;
  const idxOf = (b) => Number(BigInt(b) & MASK32);
  const strRead = (b) => {
    const off = Number(BigInt(b) & MASK32);
    const dv = new Uint8Array(mem.buffer);
    const len = dv[off] | (dv[off+1] << 8) | (dv[off+2] << 16) | (dv[off+3] << 24);
    return _utf8(dv, off + 4, off + 4 + len);
  };
  const isArrH = (b) => (BigInt(b) >> 48n) === 0x7ffbn;
  // wasm 原生数组（0x7FFB）：header[0]=len，header[2]=dataOff，data = i64×len（元素解引用递归）。
  const arrOf = new WeakMap();   // JS 数组 → 原 wasm 数组句柄（往返还原，保持别名）
  let fnCacheMap = null;         // 顶层函数名 → 宿主包装句柄（fn_value：同一函数名恒等同一句柄）
  let interpFns = null;          // interp 回退函数表 name → JS fn（bindInterp 注入；interp_fn_value 取句柄）
  const arrOfHost = new WeakMap();   // **宿主来源**的 JS 数组 → {h, bump}：同一 bump 世代内同一数组恒同一句柄
                                     // （否则 `h.c` 每次读都新建 box → `h.c[0]=v` 写入丢失；见 ASSESSMENT 已知静默项）
  const arrRead = (b) => {
    const off = Number(BigInt(b) & MASK32);
    const dv = new DataView(mem.buffer);
    const len = dv.getInt32(off, true);
    const dataOff = dv.getInt32(off + 8, true);
    const out = new Array(len);
    for (let i = 0; i < len; i++) {
      const raw = BigInt.asUintN(64, dv.getBigInt64(dataOff + i * 8, true));
      if (raw === HOLE) continue;                          // 洞 → JS 侧保持空洞（方法跳过、无键）
      out[i] = toJS(raw);
    }
    arrOf.set(out, b);
    return out;
  };
  // 单元素实时读（findLast 等回调可能变异数组/长度；arrRead 是快照）。
  const arrAtLive = (b, i) => {
    const off = Number(BigInt(b) & MASK32);
    const dv = new DataView(mem.buffer);
    const len = dv.getInt32(off, true);
    if (i < 0 || i >= len) return undefined;
    const dataOff = dv.getInt32(off + 8, true);
    const raw = BigInt.asUintN(64, dv.getBigInt64(dataOff + i * 8, true));
    return raw === HOLE ? undefined : toJS(raw);
  };
  const isBoolH = (b) => (BigInt(b) >> 48n) === BOOL_HI;
  const isObjHandle = (u) => { const h = u >> 48n; if (h === TAG_HI) return (u & MASK32) >= 8n; return h === INST_HI || h === HOST_HI || h === CLO_HI || h === 0x7ffbn; };   // 数组：引用同一性
  const statics = new Map();
  const staticReady = new Set();
  let fieldEntries = [];                  // [[name, byteOffset], ...]（bindFields 设；与 emitter _fieldIndex 一致）
  const bindFields = (fields) => { fieldEntries = (fields || []).map((n, i) => [n, (i + 1) * 8]); };
  // POJO/类实例（内存驻留）→ JS 对象物化：按 [0]=size 限定范围，逐字段读（undefined sentinel 跳过）。
  const pojoOf = new WeakMap();   // 物化对象 → { off, mem }（往返还原 POJO 句柄）
  const cloOf = new WeakMap();    // 闭包包装函数 → 闭包句柄
  const materializeUncached = (off, isInst, o, setNow) => {
    syncExtras(); syncPojoCache();
    if (!mem) return o;
    const dv = new DataView(mem.buffer);
    const size = dv.getInt32(off + 4, true);
    syncNonEnum(bumpRef ? Number(bumpRef.value) : -1);
    syncOrder();
    const ord = orderMap.get(off);
    const seen = new Set();
    if (isInst && errStackActive(off, true)) {         // Error 族隐式自有 stack 访问器（descriptor/in/hasOwn/JSON 经物化走原生）
      const st0 = errStackGetState(off);
      Object.defineProperty(o, "stack", {
        get() { return toJS(errStackGetTagged(off, true)); },
        set(v) { errStackSetTagged(off, ret(v), true); },
        enumerable: !!(st0 && st0.enumerable),
        configurable: st0 ? !!st0.configurable : true,
      });
      seen.add("stack"); setNow.add("stack");
    }
    if (ord) {                                   // 插入序优先（JS 语义：键序 = 插入序；含赋值为 undefined 的键）
      for (const name of ord) {
        if (seen.has(name)) continue;
        if (typeof name === "string" && name.charCodeAt(0) === 35) continue;     // 私有字段不进 Object.keys/JSON
        seen.add(name);
        const acc2 = dynAcc.get(off + "|" + name);
        if (acc2) {                                    // 运行时访问器 → 物化对象上定义 get/set（JSON.stringify 会调 getter）
          const opt = { configurable: true, enumerable: !nonEnum.has(off + "|" + name) };
          if (acc2.g !== undefined) { const gh = acc2.g, ugh = BigInt.asUintN(64, gh); opt.get = ugh >> 48n === CLO_HI ? (function () { return toJS(closureCall(gh, TAG, TAG, TAG, TAG, undefined, (this === undefined || this === null) ? (TAG | BigInt(off)) : bitsOf(this))); }) : (function () { return handles[idxOf(gh)].call(this); }); }
          if (acc2.s !== undefined) { const sh = acc2.s, ush = BigInt.asUintN(64, sh); opt.set = ush >> 48n === CLO_HI ? (function (nv) { closureCall(sh, ret(nv), TAG, TAG, TAG, undefined, (this === undefined || this === null) ? (TAG | BigInt(off)) : bitsOf(this)); }) : (function (nv) { handles[idxOf(sh)].call(this, nv); }); }
          Object.defineProperty(o, name, opt); setNow.add(name);
          continue;
        }
        const e2 = fieldEntries.find(([n]) => n === name);
        let v;
        if (e2) v = toJS(dv.getBigInt64(off + e2[1], true));
        else { syncExtras(); const x2 = extras.get(off + "|" + name); v = x2 === undefined ? undefined : toJS(x2); }   // 运行期新增键（extras）
        // 名单里的键是显式属性（含赋值为 undefined）：必须写入自有属性，否则 Object.hasOwn/in/keys 丢键。
        const pdOld = Object.getOwnPropertyDescriptor(o, name);
        if (nonEnum.has(off + "|" + name)) { Object.defineProperty(o, name, { value: v, writable: true, enumerable: false, configurable: true }); }   // 非枚举自有属性（defineProperty enumerable:false）
        else if (pdOld && (pdOld.get || pdOld.set)) Object.defineProperty(o, name, { value: v, writable: true, enumerable: true, configurable: true });
        else { o[name] = v; }
        setNow.add(name);
      }
    }
    for (const [name, idx] of fieldEntries) {
      if (idx >= size || seen.has(name)) continue;
      if (typeof name === "string" && name.charCodeAt(0) === 35) continue;        // 私有字段（#类名#名）：非自有可枚举属性（JS 私有槽）
      const v = toJS(dv.getBigInt64(off + idx, true));
      if (v === undefined) continue;
      const pdOld = Object.getOwnPropertyDescriptor(o, name);
      if (nonEnum.has(off + "|" + name)) { Object.defineProperty(o, name, { value: v, writable: true, enumerable: false, configurable: true }); }   // 非枚举自有属性
      else if (pdOld && (pdOld.get || pdOld.set)) Object.defineProperty(o, name, { value: v, writable: true, enumerable: true, configurable: true });
      else { o[name] = v; }
      setNow.add(name);
    }
    for (const [k, v] of extras) {                        // 运行期新增字段
      const bar = k.indexOf("|");
      if (Number(k.slice(0, bar)) !== off) continue;
      const nm = k.slice(bar + 1);
      const jv = toJS(v);
      const pdOld = Object.getOwnPropertyDescriptor(o, nm);
      if (nonEnum.has(off + "|" + nm)) { Object.defineProperty(o, nm, { value: jv, writable: true, enumerable: false, configurable: true }); }
      else if (pdOld && (pdOld.get || pdOld.set)) Object.defineProperty(o, nm, { value: jv, writable: true, enumerable: true, configurable: true });
      else { o[nm] = jv; }
      setNow.add(nm);
    }
    { syncSym(); syncProt(); const m = symProps.get(off);   // 符号键属性（描述符/访问器 + 冻结/密封有效态）
      if (m) for (const [sy, rec] of m) {
        const fr = frozen.has(off), se = sealed.has(off) || fr;
        const en = rec.e !== false, cf = !!rec.c && !se;
        if (rec.kind === "acc") {
          const opt = { enumerable: en, configurable: cf };
          const selfTag = (isInst ? (0x7ffen << 48n) : TAG) | BigInt(off);
          if (rec.g !== undefined) { const gh = rec.g, u = BigInt.asUintN(64, gh);
            opt.get = (u >> 48n) === CLO_HI ? function () { return toJS(closureCall(gh, TAG, TAG, TAG, TAG, undefined, (this === undefined || this === null) ? selfTag : bitsOf(this))); }
                                             : function () { return handles[idxOf(gh)].call(toJS(this)); }; }
          if (rec.s !== undefined) { const sh = rec.s, u = BigInt.asUintN(64, sh);
            opt.set = (u >> 48n) === CLO_HI ? function (nv) { closureCall(sh, ret(nv), TAG, TAG, TAG, undefined, (this === undefined || this === null) ? selfTag : bitsOf(this)); }
                                             : function (nv) { handles[idxOf(sh)].call(toJS(this), nv); }; }
          const pdOld = Object.getOwnPropertyDescriptor(o, sy);
          if (!(pdOld && pdOld.configurable === false && !pdOld.get && !pdOld.set)) Object.defineProperty(o, sy, opt);
        } else {
          try { Object.defineProperty(o, sy, { value: toJS(rec.v), writable: !!rec.w && !fr, enumerable: en, configurable: cf }); } catch (_) {}
        }
        setNow.add(sy);
      } }
    pojoOf.set(o, { off, mem, isInst });
    if (isInst && mem) {   // 类实例物化对象 → 原型指向类原型（JS 语义：Object.getPrototypeOf(inst) === C.prototype）
      try { const cidP = new DataView(mem.buffer).getInt32(off, true); const cP = classObjImpl(cidP); if (cP && cP.prototype) Object.setPrototypeOf(o, cP.prototype); } catch (_) {}
    }
    // 类方法驱动的强制转换钩子（JSON.stringify 用 toJSON；String()/+ 用 toString/valueOf）——非枚举，不进 Object.keys/JSON
    if (mem && isInst) {                             // 仅实例才有类方法钩子（POJO 的 clsId 恒为 0，会撞第一个类的 id）
      const clsId = new DataView(mem.buffer).getInt32(off, true);
      let c = classMeta && classMeta[clsId];
      const hook = (nm) => {
        let cc = c;
        while (cc) { const m = own(cc.methods, nm) || own(cc.getters, nm); if (m) return m; cc = chainNext(cc); }   // 访问器形式的 @@<Symbol>（get [Symbol.toStringTag]）亦物化
        return null;
      };
      const mk = (nm) => {
        const m = hook(nm);
        if (!m) return null;
        return function () { return toJS(exportsRef[m.name](TAG | BigInt(off), TAG, TAG, TAG, TAG)); };
      };
      const tj = mk("toJSON");
      if (tj) Object.defineProperty(o, "toJSON", { value: tj, enumerable: false, configurable: true });
      // @@<Symbol>：类方法（[Symbol.iterator]/[Symbol.toPrimitive]…）→ 物化对象上挂真 Symbol
      for (const sn of ["iterator", "toPrimitive", "toStringTag", "hasInstance", "isConcatSpreadable", "asyncIterator"]) {
        const mm = hook("@@" + sn);
        if (!mm) continue;
        const val = (sn === "toStringTag")
          ? toJS(exportsRef[mm.name](TAG | BigInt(off), TAG, TAG, TAG, TAG))
          : function (...as2) {                                // wasm 方法签名恒 (self, a0..a3)：实参数不足须补 TAG（否则 undefined → BigInt 转换抛错）
              const aa = [TAG | BigInt(off)].concat(as2.slice(0, 4).map(bitsOf));
              while (aa.length < 5) aa.push(TAG);
              return toJS(exportsRef[mm.name](...aa.slice(0, 5)));
            };
        Object.defineProperty(o, Symbol[sn], { value: val, enumerable: false, configurable: true, writable: true });
      }
      const vs = hook("valueOf") ? mk("valueOf") : null;
      const ts2 = hook("toString") ? mk("toString") : null;
      if (vs) Object.defineProperty(o, "valueOf", { value: vs, enumerable: false, configurable: true });
      if (ts2) Object.defineProperty(o, "toString", { value: ts2, enumerable: false, configurable: true });
    }
    return o;
  };
  // 循环结构：同一次物化树内同一 offset 复用同一 JS 对象（否则 o.self=o 会无限递归 → 栈溢出；
  // JS 侧 JSON.stringify 才能抛真实 TypeError("Converting circular structure to JSON")）
  const inProgress = new Set();                    // 正在物化的 offset（自引用 → 返回同一对象）
  const pojoCache = new Map();                     // offset → JS 对象（同一 bump 生命周期内恒等）
  const cacheKeys = new Map();                     // offset → 已写入的键集合（刷新时删陈旧键）
  let pojoCacheAt = -1;
  const syncPojoCache = () => { const v = bumpRef ? Number(bumpRef.value) : -1; if (v < pojoCacheAt) { pojoCache.clear(); cacheKeys.clear(); } pojoCacheAt = v; };
  const materialize = (off, isInst) => {
    let o = pojoCache.get(off);
    if (!o) { o = {}; pojoCache.set(off, o); cacheKeys.set(off, new Set()); }
    if (inProgress.has(off)) return o;                  // 自引用/循环：正在填充 → 直接给同一对象（否则无限递归）
    inProgress.add(off);
    const ks = cacheKeys.get(off);
    const setNow = new Set();
    let out;
    try { out = materializeUncached(off, isInst, o, setNow); } finally { inProgress.delete(off); }
    for (const k of ks) if (!setNow.has(k)) delete o[k];   // 刷新：本轮未写入的旧键 → 删除
    cacheKeys.set(off, setNow);
    return out;
  };
  const isInstH = (b) => (BigInt(b) >> 48n) === INST_HI;
  const isHostH = (b) => (BigInt(b) >> 48n) === HOST_HI;
  // 0x7FF8|0 = canonical NaN（box(NaN)）→ 须排除（BIG 槽位从 2 起，恒 payload≠0）；否则 NaN 元素 toJS 得 undefined（批 38 回归教训）
  const isBigH = (b) => { const u = BigInt.asUintN(64, b); return (u >> 48n) === BIG_HI && u !== (BIG_HI << 48n); };
  // 类实例 → 稳定占位对象（同 offset 同对象，保证 === 自身）；宿主无法访问其实例内存。
  const toJS = (b) => (typeof b === "bigint" && BigInt.asUintN(64, b) === HOLE) ? undefined : (isCloH(b) ? cloWrap(b) : isStrH(b) ? strRead(b) : isArrH(b) ? arrRead(b) : isBigH(b) ? handles[idxOf(b)] : isH(b) ? (idxOf(b) < 8 ? handles[idxOf(b)] : (mem && fieldEntries.length ? materialize(idxOf(b), false) : handles[idxOf(b)])) : isHostH(b) ? handles[idxOf(b)] : isBoolH(b) ? Number(BigInt(b) & 1n) === 1 : isInstH(b) ? (mem && fieldEntries.length ? materialize(idxOf(b), true) : {}) : bitsToNum(b));
  // undefined/null → 0x7FF9|0 / |1（wasm 字面量 sentinel）；其余 JS 值 → 宿主对象句柄 0x7FFD|idx
  const hostOf = new WeakMap();   // JS 对象/函数 → 已有句柄（同一 JS 值恒等同一句柄 → === 语义正确）
  const symOf = new Map();        // Symbol → 句柄（symbol 非对象，WeakMap 不收；well-known 符号为单例，泄漏可忽略）
  const tagHandle = (x) => x === undefined ? TAG : x === null ? (TAG | 1n)
      : (typeof x === "object" || typeof x === "function")
        ? (hostOf.has(x) ? hostOf.get(x) : (() => { const h = HOST_TAG | BigInt(handles.push(x) - 1); hostOf.set(x, h); return h; })())
      : (typeof x === "symbol"
        ? (symOf.has(x) ? symOf.get(x) : (() => { const h = HOST_TAG | BigInt(handles.push(x) - 1); symOf.set(x, h); return h; })())
        : (HOST_TAG | BigInt(handles.push(x) - 1)));
  const box = (n) => numToBits(n);
  const boxBool = (b) => (BOOL_HI << 48n) | BigInt(b ? 1 : 0);   // 0x7FFC | 低32=0/1：bool 独立 tag（与 f64 0/1 区分，宿主 toJS 还原真布尔）
  const bool = (b) => boxBool(b);
  let bump = 0, mem = null, memU8 = null, bumpRef = null, exportsRef = null, lamMeta = null, classMeta = null;
  let inWasm = false;                      // wasm 帧存活中：GC 不安全（局部句柄不落线性内存，不可扫描）
  // 运行期新增字段（POJO/实例上静态未预登记的名字，如 o[k] 中 k 由运行期决定）：
  // 存宿主侧旁表，键 = 内存偏移 + "|" + 字段名；bump 复位（偏移复用）时整体清空。
  const extras = new Map();
  const frozen = new Set(), sealed = new Set(), nonExt = new Set();   // 写保护（offset）
  let protAt = -1;
  const syncProt = () => { const v = bumpRef ? Number(bumpRef.value) : -1; if (v < protAt) { frozen.clear(); sealed.clear(); nonExt.clear(); } protAt = v; };
  const arrMeta = new Map();               // header 偏移 → 附加自有属性（非数字键；正则 exec/match 的 index/input/groups）
  let arrMetaAt = -1;
  const syncArrMeta = () => { const v = bumpRef ? Number(bumpRef.value) : -1; if (v < arrMetaAt) arrMeta.clear(); arrMetaAt = v; };
  const orderMap = new Map();              // POJO/实例偏移 → 插入序名字表（Object.keys/JSON/for-in 用）
  let orderAt = -1;
  const syncOrder = () => { const v = bumpRef ? Number(bumpRef.value) : -1; if (v < orderAt) orderMap.clear(); orderAt = v; };
  const propFlags = new Map();             // off|name → {w, c}（Object.defineProperty 的 writable/configurable）
  let propFlagsAt = -1;
  const syncPropFlags = () => { const v = bumpRef ? Number(bumpRef.value) : -1; if (v < propFlagsAt) propFlags.clear(); propFlagsAt = v; };
  const dynAcc = new Map();                // off|name → {g, s}（运行时 defineProperty 访问器的闭包/宿主函数句柄）
  let dynAccAt = -1;
  const syncDynAcc = () => { const v = bumpRef ? Number(bumpRef.value) : -1; if (v < dynAccAt) dynAcc.clear(); dynAccAt = v; };
  const errStackState = new Map();         // 实例偏移 → {value,hasValue,enumerable,configurable}（Error 隐式 stack 访问器）；null = 访问器已移除
  let errStackAt = -1;
  const syncErrStack = () => { const v = bumpRef ? Number(bumpRef.value) : -1; if (v < errStackAt) errStackState.clear(); errStackAt = v; };
  const symProps = new Map();                // off → Map<symbol, tagged>（POJO/实例的符号键属性）
  let symAt = -1;
  const syncSym = () => { const v = bumpRef ? Number(bumpRef.value) : -1; if (v < symAt) symProps.clear(); symAt = v; };
  const symBucket = (off) => { syncSym(); let m = symProps.get(off); if (!m) { m = new Map(); symProps.set(off, m); } return m; };
  const symPropState = (off0, key, inst) => {
    syncSym(); syncProt();
    const m = symProps.get(off0), rec = m && m.get(key);
    const fr = frozen.has(off0), se = sealed.has(off0) || fr;
    if (!rec) return { exists: false, isAcc: false, w: true, e: true, c: true, value: undefined, rec: null };
    const e = rec.e !== false;
    if (rec.kind === "acc") return { exists: true, isAcc: true, g: rec.g, s: rec.s, w: false, e, c: !!rec.c && !se, value: undefined, rec };
    return { exists: true, isAcc: false, w: !!rec.w && !fr, e, c: !!rec.c && !se, value: toJS(rec.v), rec };
  };
  const nonEnum = new Map();                 // 键 = 偏移 + "|" + 字段名（defineProperty enumerable:false）
  let nonEnumAt = -1;
  const syncNonEnum = (v) => { if (v < nonEnumAt) nonEnum.clear(); nonEnumAt = v; };
  let extrasAt = -1;
  // bump 复位（值变小）→ 偏移被复用 → 旁表整体失效；仅「变小」才清（同一次调用内 bump 单调增）
  const syncExtras = () => { const v = bumpRef ? Number(bumpRef.value) : -1; if (v < extrasAt) extras.clear(); extrasAt = v; };
  if (opts && opts.fields) bindFields(opts.fields);   // 便于宿主物化 POJO/实例（等价 bindFields）
  const bindMem = (m) => { mem = m; memU8 = new Uint8Array(m.buffer); };
  // 跨函数 throw 的宿主侧出口：调用导出后若 __err≠0 → 取出并抛出，模拟 JS 异常
  // 宿主侧抛出：设 __err（经导出的 __set_err），产物内调用点检查后转入其 catch（JS 可捕获）
  const throwValue = (v) => { if (exportsRef && exportsRef.__set_err) exportsRef.__set_err(bitsOf(v)); };
  let _modInitDone = false;
  const tryRunModuleInit = () => {                      // 模块初始化：宿主各 bind 完成后调用一次（幂等）
    if (_modInitDone) return;
    _modInitDone = true;
    /* 契约回声：产物编译期嵌入的契约版本必须与宿主实现版本一致。缺失 = 旧产物，跳过（兼容）；
     * 有但不符 = 版本漂移，直接 loud，而不是让后续原语调用以静默错值暴露。 */
    const cg = exportsRef && exportsRef.__qz_contract;
    if (cg !== undefined) {
      const v = (cg && typeof cg === "object") ? cg.value : cg;
      if (v !== QZ_CONTRACT_VERSION)
        throw new Error("AOT contract mismatch: product expects QZ contract v" + v
                        + ", host implements v" + QZ_CONTRACT_VERSION);
    }
    const f = exportsRef && exportsRef.__module_init;
    if (typeof f === "function") { try { f(); } catch (err) { throwValue(err); } }
    // 模块级对象已落定 → 记下 bump 高水位为永久基址；此后每次调用只回收该线以上。
    const seal = exportsRef && exportsRef.__bump_seal;
    if (typeof seal === "function") seal();
  };
  const takeErr = () => {
    if (!exportsRef) return;
    // 优先走 __take_err()：i64 **返回值**在 qzjs 的 WAMR 绑定里是 BigInt（精确）；
    // 读 __err 全局则是 Number（ext_wamr.c JS_NewInt64 走双精度），tagged 句柄超 2^53
    // 会被舍入成垃圾。旧产物没有该导出时退回全局读取（node WebAssembly 下 global 是 BigInt）。
    if (typeof exportsRef.__take_err === "function") {
      const v = exportsRef.__take_err();
      if (v !== 0n) throw toJS(v);
      return;
    }
    if (!exportsRef.__err) return;
    const v = exportsRef.__err.value;
    if (v !== 0n) { exportsRef.__err.value = 0n; throw toJS(v); }
  };
  const bindBump = (g) => { bumpRef = g; };
  // 宿主侧 bump 分配：与 wasm 侧 arena 同界。arena 不再是编译期硬上限——
  // 越界时 memory.grow 扩容（memU8/mem.view 随 buffer 替换重建），直到 wasm 内存上限。
  // opts.arenaEnd 仅作初始提示（缺省取当前内存大小）。
  // 块头与 wasm 侧 emitBumpAlloc 严格一致：[hdr+0]=rc [hdr+4]=size(含头) [hdr+8]=kind [hdr+12]=nslots。
  // 这是**跨分配器遍历的前提**：qzs_rc_dec / sweep 从固定起点按 size 推进块链，
  // 任何一处不写头就会让链在此断开，其后的块永久不可达（此前正是如此，回收器看不到宿主块）。
  const bumpAlloc = (nbytes, kind = 0, nslots = 0) => {
    const total = (RC_HDR + nbytes + 7) & ~7;          // 头 + 数据，8 字节对齐
    let off = bumpRef.value;
    const need = off + total;
    if (need > mem.buffer.byteLength) {
      const curPages = mem.buffer.byteLength >> 16, wantPages = Math.ceil(need / 65536);
      if (mem.grow(wantPages - curPages) < 0) throw new Error(`qzvm: bump arena 无法扩容（需 ${need} 字节，内存已到上限）`);
      memU8 = new Uint8Array(mem.buffer);      // grow 后旧视图失效 → 重建
    }
    const dv = new DataView(mem.buffer);
    dv.setInt32(off + 0, 1, true);                     // rc = 1（新建即被调用方持有）
    dv.setInt32(off + 4, total, true);                 // size 含头
    dv.setInt32(off + 8, kind, true);
    dv.setInt32(off + 12, nslots, true);
    bumpRef.value = need;
    return off + RC_HDR;
  };
  // JS 字符串 → wasm 堆（[len:i32 LE][utf8]），bump 分配，返回 0x7FFA 句柄。
  const strWriteback = (str) => {
    const bytes = [];
    for (let i = 0; i < str.length; i++) {
      let c = str.codePointAt(i);
      if (c > 0xffff) i++;                            // 代理对
      if (c < 0x80) bytes.push(c);
      else if (c < 0x800) bytes.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
      else if (c < 0x10000) bytes.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
      else bytes.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 0x3f), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
    }
    const off = bumpAlloc((4 + bytes.length + 7) & ~7);
    memU8[off] = bytes.length & 0xff; memU8[off+1] = (bytes.length >>> 8) & 0xff;
    memU8[off+2] = (bytes.length >>> 16) & 0xff; memU8[off+3] = (bytes.length >>> 24) & 0xff;
    for (let i = 0; i < bytes.length; i++) memU8[off + 4 + i] = bytes[i];
    return (0x7ffan << 48n) | BigInt(off);
  };
  // JS 值 → 句柄位型（i64）。string→0x7FFA；number→f64 位型；array→wasm 原生数组(0x7FFB)；
  // 其它→JS 句柄(0x7FF9)。wasm 侧可直接 .length/索引/push/pop 的只有 0x7FFA/0x7FFB。
  // null/undefined 不在此归一：null 走 tagHandle（独立 handles[idx]，toJS 还原 null），
  // undefined 走 tagHandle → handles[idx]（toJS 还原 undefined）。保留 null≠undefined 区分，
  // 使 + / Number / String 等运算按 JS 正确分支（Number(null)=0 ≠ Number(undefined)=NaN）。
  // ?? 判 nullish 走宿主 qz.is_nullish（见 emitNullish），不靠 TAG|0 比对。
  // 原型污染防护：classMeta 的 methods/getters/setters 是对象字面量 → 必须只认自有键
  // （否则 methods["valueOf"] 会命中原型上的 Object.prototype.valueOf → m.name=undefined/"valueOf" 崩溃）
  // Function.prototype.call 的 thisArg → JS 值（宿主对象原样；其它 undefined）
  const thisArgOf = (h) => (h === undefined ? undefined : toJS(h));   // call/apply 的 thisArg：任意句柄 → JS 值（POJO/实例需物化）
  // 闭包句柄 → 可重入宿主包装（带 length/name，便于宿主内省；调用即 closureCall）
  const wrapCb = (f) => (f.__qzCb ? f.__qzCb : Object.defineProperty(f, "__qzCb", { value: (...xs) => f(...xs), enumerable: false }), f.__qzCb);
  const own = (o, k) => (o && Object.prototype.hasOwnProperty.call(o, k)) ? o[k] : undefined;
  const bitsOf = (e) => typeof e === "bigint" ? e                       // 已是 tagged wasm 值（实例/POJO/数组句柄）→ 直通（此前被 tagHandle 再包一层 → 宿主句柄当 self）
                     : Array.isArray(e) && arrOf.has(e) ? arrOf.get(e)   // 来自 wasm 的数组 → 原句柄（别名）
                     : typeof e === "function" && cloOf.has(e) ? cloOf.get(e)
                     : (e !== null && typeof e === "object" && pojoOf.has(e) && pojoOf.get(e).mem === mem)
                       ? ((pojoOf.get(e).isInst ? (0x7ffen << 48n) : TAG) | BigInt(pojoOf.get(e).off))   // 实例 → 实例 tag（回调里方法调用需要）
                     : typeof e === "string" ? strWriteback(e)
                     : typeof e === "number" ? numToBits(e)
                     : typeof e === "boolean" ? boxBool(e)
                     : Array.isArray(e) ? arrWriteback(e)
                     : tagHandle(e);
  // JS 数组 → wasm 原生数组（0x7FFB 布局：header 16B [len,cap,dataOff,pad] + data i64×N），
  // 与 emitter 数组字面量一致。关键：使 split(…)/数组方法产出的数组在 wasm 侧可直接
  // .length/索引/push/pop（此前返回 JS 句柄 0x7FF9，wasm 侧 .length 落到 str_len 读垃圾 → 静默返回 0）。
  const arrWriteback = (js) => {
    const N = js.length;
    const start = bumpAlloc((16 + N * 8 + 7) & ~7, K_ARR, N);   // 子引用在 dataOff 起 N 个槽
    { const ks = Object.keys(js);                 // 数字索引之外的属性（exec 的 index/input…）→ 旁表
      if (ks.some(k => !/^\d+$/.test(k))) { syncArrMeta(); const o2 = {}; for (const k of ks) if (!/^\d+$/.test(k)) o2[k] = js[k]; arrMeta.set(start, o2); } }
    const dataOff = start + 16;
    const dv = new DataView(mem.buffer);
    dv.setInt32(start, N, true);
    dv.setInt32(start + 4, N, true);
    dv.setInt32(start + 8, dataOff, true);
    dv.setInt32(start + 12, 0, true);
    for (let i = 0; i < N; i++) dv.setBigInt64(dataOff + i * 8, (i in js) ? BigInt.asIntN(64, bitsOf(js[i])) : BigInt.asIntN(64, HOLE), true);
    return (0x7ffbn << 48n) | BigInt(start);
  };
  // 原地改写既有数组（保持句柄不变，支持别名/传参）：容量不足则换 data 块（同 push 语义）。
  const arrSetInPlace = (recv, js) => {
    const off = Number(BigInt(recv) & MASK32);
    const dv = new DataView(mem.buffer);
    let dataOff = dv.getInt32(off + 8, true);
    let cap = dv.getInt32(off + 4, true);
    const N = js.length;
    if (N > cap) {
      cap = N < 4 ? 4 : N * 2;
      dataOff = bumpAlloc(cap * 8, K_ARR, cap);   // data 块本身是句柄数组：kind=K_ARR 使其可被级联遍历
      dv.setInt32(off + 8, dataOff, true);
      dv.setInt32(off + 4, cap, true);
    }
    dv.setInt32(off, N, true);
    for (let i = 0; i < N; i++) dv.setBigInt64(dataOff + i * 8, (i in js) ? BigInt.asIntN(64, bitsOf(js[i])) : BigInt.asIntN(64, HOLE), true);
    return recv;
  };
  // 闭包调用：handle → 堆对象 [funcidx:i32][nCaps:i32][cell×N i64]。
  // blk = off+8（cell 起点），按 lamMeta[funcidx]={name,n} 调 wasm 导出 __lam_N。
  const closureCall = (handle, a0, a1, a2, a3, ovfArr, recv, argc) => {
    if ((BigInt.asUintN(64, handle) >> 48n) === HOST_HI) {         // 宿主函数句柄（顶层函数作值/回调）→ 直接调用
      const hf = handles[idxOf(handle)];
      if (typeof hf !== "function") throw new Error("closure_call: 非函数值");
      const selfArg = (recv === undefined || recv === TAG) ? undefined : toJS(recv);   // thisArg（map/filter 第 2 实参、.call 的 receiver）→ JS this
      const exA = (ovfArr === undefined || ovfArr === TAG) ? [] : (toJS(ovfArr) || []);   // 溢出实参（ovf[0] = 实参 3，已在 a3）
      // argc = 实参个数（0 = 旧约定）：显式 undefined/null 也要传；缺省槽必须省略（arguments.length）。
      const fixed = argc >= 0 ? [a0, a1, a2, a3].slice(0, Math.min(argc, 4)).map(toJS)
                             : [a0, a1, a2, a3].filter(givenSlot).map(toJS);
      const rest = argc >= 0 ? (argc > 4 ? exA.slice(1) : []) : exA.slice(1);
      try { return ret(hf.apply(selfArg, fixed.concat(rest))); }
      catch (e) { if (!(e instanceof Error)) throw e; throwValue(e); return TAG; }   // 被调抛错 → __err（wasm catch 可捕获）
    }
    const off = Number(BigInt.asUintN(64, handle) & 0xffff_ffffn);
    const funcidx = new DataView(mem.buffer).getUint32(off, true);   // 免 4 对齐（bump 偏移可非 4 倍数）
    const meta = lamMeta && lamMeta[funcidx];
    if (!meta) throw new Error("closure_call: 未知 funcidx " + funcidx);
    const fn = exportsRef[meta.name];
    const blk = new DataView(mem.buffer).getInt32(off + 4, true);   // env 索引（0 = 无捕获）
    let args;
    const hasEx = ovfArr !== undefined && ovfArr !== TAG;      // 调用点是否显式传了溢出实参数组
    let synth3;                                                 // synthThis 右移时被挤出的「实参 3」（无溢出数组时）
    if (meta.synthThis) {                                       // 合成方法箭头 / 带 `this` 形参的闭包：槽 0 = receiver
      const rv = recv === undefined ? TAG : recv;
      if (hasEx) { const ex0 = toJS(ovfArr) || []; const s0 = [a0, a1, a2, a3];
        ovfArr = arrWriteback([a0, a1, a2, a3].concat(ex0).slice(0));   // 原样透传（下面按 slots 重排）
        a0 = rv; a1 = s0[0]; a2 = s0[1]; a3 = s0[2];
        ovfArr = arrWriteback([s0[2], s0[3]].concat(ex0).map(x => x === undefined ? TAG : x).slice(2));
      } else { synth3 = a3; a3 = a2; a2 = a1; a1 = a0; a0 = rv; }
    }
    if (hasEx) {
      // 新约定：slots a0..a3 = 实参 0..3（未传补 TAG），ovfArr = 实参 3.. 的数组 → 两种被调均可还原
      const ex = toJS(ovfArr) || [];
      const slots = [a0, a1, a2, a3];
      const nFix = meta.rest ? meta.n - 1 : meta.n;
      args = [blk];
      for (let i = 0; i < Math.min(nFix, 4); i++) args.push(slots[i] === undefined ? TAG : slots[i]);
      /* body 签名封顶 4 形参 + ovf 槽（>4 形参）：ovf[i-3] = 形参 i。
       * 调用点分两种：已知形参表（emitter 已把 rest 数组放进 ovf[nFix-3]）→ 原样
       * 透传；形参表未知（变量/参数持闭包，ovf 只装实参 3..）→ 此处按 meta.n/rest
       * 重打包，否则 body 内的 rest 形参会拿到单个实参而非数组。判定依据：ovf[nFix-3]
       * 是否已是 wasm 数组（0x7FFB）。 */
      if (meta.n > 4) {
        const nFix4 = meta.rest ? meta.n - 1 : meta.n;
        /* ex 已过 toJS（JS 值，ex[0] = 实参 3）→ 先转回位型再拼，slots 本就是位型。 */
        const exB = ex.map(bitsOf);
        const already = meta.rest && Array.isArray(ex[nFix4 - 3]);
        if (meta.rest && !already && !meta.synthThis) {
          const full = slots.concat(exB.slice(1));           // 实参 0..
          const ovfOut = [];
          for (let i = 3; i < nFix4; i++) ovfOut.push(i < full.length ? full[i] : TAG);   // ovf[0] = 实参 3
          while (ovfOut.length < nFix4 - 3) ovfOut.push(TAG);
          ovfOut.push(arrWriteback(full.slice(nFix4).map(toJS)));                          // ovf[nFix-3] = rest 数组
          args.push(arrWriteback(ovfOut));
        } else {
          args.push(ovfArr);
        }
      } else if (meta.rest) {
        /* rest 形参全部落在 a0..a3（nFix ≤ 4）：args = 固定参 + rest 数组。
         * 已打包（a[nFix] 是 wasm 数组）→ 直取，否则把 a[nFix..3]+ex 打包。 */
        const nFixR = meta.n - 1;
        const noneM = (x) => x === undefined || x === TAG;
        const isArr = (x) => !noneM(x) && (BigInt.asUintN(64, x) >> 48n) === 0x7ffbn;
        const packedR = nFixR >= 0 && nFixR < 4 && isArr(slots[nFixR]);
        if (packedR) {
          args.push(slots[nFixR]);
        } else {
          const tailR = [];
          for (let i = nFixR; i < 4; i++) if (!noneM(slots[i])) tailR.push(toJS(slots[i]));
          for (let i = 1; i < ex.length; i++) tailR.push(ex[i]);   // ex[0] = slots[3]（已收）
          args.push(arrWriteback(tailR));
        }
      }
    } else if (meta.synthThis) {
      // 无溢出数组 + synthThis：slots = [this, 实参 0..2]，synth3 = 实参 3（此前被右移丢弃 → 静默 undefined）
      const vals = [a0, a1, a2, a3];
      if (synth3 !== undefined && synth3 !== TAG) {
        if ((BigInt.asUintN(64, synth3) >> 48n) === 0x7ffbn) for (const x of (toJS(synth3) || [])) vals.push(bitsOf(x));
        else vals.push(synth3);
      }
      const nV = meta.rest ? meta.n - 1 : meta.n;
      args = [blk];
      for (let i = 0; i < nV; i++) args.push(i < vals.length ? vals[i] : TAG);
      if (meta.rest) args.push(arrWriteback(vals.slice(nV).map(toJS)));   // 固定参（含 receiver）占 0..nV-1 → rest 从 nV 起（此前 nV-1 把 receiver 并入 rest 数组）
    } else if (meta.n > 4) {
      // a3 仅当为 wasm 数组(0x7FFB)时才是「溢出实参数组」；标量 a3 就是实参 3（此前一律当数组 → toJS(4).length undefined → 实参 3/4 静默变 undefined）
      const a3IsArr = a3 !== undefined && a3 !== TAG && (BigInt.asUintN(64, a3) >> 48n) === 0x7ffbn;
      const vals = a3IsArr ? (toJS(a3) || []).map(bitsOf) : (a3 === undefined || a3 === TAG ? [] : [a3]);
      args = [blk, a0, a1, a2];
      if (meta.rest) args.push(arrWriteback(vals.slice(meta.n - 4).map(toJS)));
      else for (let i = 0; i < meta.n - 3; i++) args.push(i < vals.length ? vals[i] : TAG);
    } else if (meta.rest) {
      // 惯例（实测）：调用方传 [固定参…, rest 数组, 余参…]。判定「已打包」= a[nFix] 是 wasm 数组(0x7FFB)。
      // 未打包（如箭头 const 被直接调用）→ 固定参 + 剩余打包成数组。
      const nFix0 = meta.n - 1;
      const slots0 = [a0, a1, a2, a3];
      const noneMore0 = (x) => x === undefined || x === TAG;
      const isArrH = (x) => !noneMore0(x) && (BigInt.asUintN(64, x) >> 48n) === 0x7ffbn;
      const packed = nFix0 >= 0 && nFix0 < 4 && isArrH(slots0[nFix0]);
      if (packed) {
        args = [blk];
        for (let i = 0; i < Math.min(nFix0, 4); i++) args.push(slots0[i] === undefined ? TAG : slots0[i]);
        args.push(slots0[nFix0]);
      } else {
        args = [blk];
        for (let i = 0; i < Math.min(nFix0, 4); i++) args.push(slots0[i] === undefined ? TAG : slots0[i]);
        const tail0 = [];
        for (let i = nFix0; i < 4; i++) if (!noneMore0(slots0[i])) tail0.push(toJS(slots0[i]));
        args.push(arrWriteback(tail0));
      }
    } else {
      args = [blk, a0, a1, a2, a3].slice(0, 1 + meta.n);
    }
    return fn(...args);
  };
  // JS 值 → tagged 位型（宿主回退返回用）：number→box、bool→boxBool、string→0x7FFA、
  // array→0x7FFB、null/undefined→固定槽、其它→0x7FF9 句柄。
  const ret = (r) => typeof r === "number" ? box(r) : typeof r === "boolean" ? boxBool(r)
                   : typeof r === "bigint" ? ((BigInt.asUintN(64, r) >> 48n) === BIG_HI ? r   // 已是 tagged BIG 句柄 → 直通
                     : (BIG_HI << 48n) | BigInt(handles.push(r) - 1))                        // 裸 BigInt → BIG 句柄（宿主运算回程保 typeof "bigint"）
                   : typeof r === "string" ? strWriteback(r) : r === undefined || r === null ? tagHandle(r)
                   : r === Array.prototype ? tagHandle(r)   // Array.isArray(Array.prototype) === true → 不能当普通数组写回（否则原型变成 wasm 数组句柄，Object.getPrototypeOf([]) !== Array.prototype）
                   : Array.isArray(r) ? (arrOf.has(r) ? arrOf.get(r)                        // wasm 数组回程 → 原句柄（别名语义）
                     : (() => { const curB = bumpRef ? Number(bumpRef.value) : -1;
                                const e0 = arrOfHost.get(r);
                                if (e0 && e0.bump <= curB) return e0.h;                     // 同一世代：同一 JS 数组 → 同一句柄
                                const h0 = arrWriteback(r);
                                arrOfHost.set(r, { h: h0, bump: curB });
                                return h0; })())
                   : (r !== null && typeof r === "object" && pojoOf.has(r) && pojoOf.get(r).mem === mem)
                     ? ((pojoOf.get(r).isInst ? (0x7ffen << 48n) : TAG) | BigInt(pojoOf.get(r).off))   // 物化过的 POJO/实例 → 还原原句柄（find/pop/at 等返回元素时保持身份）
                   : tagHandle(r);
  // 数组方法（recv=0x7FFB 原生数组）。回调（map/filter/reduce/…）为闭包句柄，
  // 经 closure_call(handle, v, i, arr) 调用 wasm 侧箭头函数。
  // 4 参槽中未传的实参由 emitter 填 undefined 句柄（0x7FF9|0）；变参方法（concat）据此过滤。
  // An absent slot is filled with the undefined handle (0x7FF9|0) by the emitter.
  // null (0x7FF9|1) is a real argument and must never be filtered out.
  const givenSlot = (x) => {
    if (x === undefined) return false;
    const u = BigInt.asUintN(64, x);
    return !(u >> 48n === TAG_HI && (u & 0xffff_ffffn) === 0n);
  };
  // ToIntegerOrInfinity for index conversion: undefined/NaN become 0, everything
  // else is truncated. A bare Math.trunc leaves NaN in place, making every
  // at/with/toSpliced lookup miss.
  const toIntOrInf = (x) => { const n = Number(x); return n !== n ? 0 : Math.trunc(n); };
  // 数组迭代器（values/keys/entries）：惰性读 wasm 内存 → 迭代期间的 push/length 变化可见（JS 迭代的是活数组）
  // —— 类名作值：clsId → 缓存 JS 构造器（prototype 链 + 静态方法（含 @@hasInstance））——
  const classObjs = new Map();             // clsId → JS 构造器对象
  const protoCls = new WeakMap();          // 用户类 prototype → clsId（super_method 沿链跳过用户类原型）
  const instanceById = (obj, clsId) => {     // 原型链判定（@@hasInstance 优先，含运行时父链）→ tagged bool
    let cc = classMeta && classMeta[clsId];
    while (cc) {
      const sm = cc.staticMethods && cc.staticMethods["@@hasInstance"];
      if (sm && exportsRef) { const fn0 = exportsRef[sm.name];
        if (typeof fn0 === "function") return boxBool(!!toJS(fn0(TAG, obj, TAG, TAG, TAG))); }
      cc = chainNext(cc);
    }
    const u = BigInt.asUintN(64, obj);
    if ((u >> 48n) !== INST_HI) return boxBool(false);
    const off = Number(u & MASK32);
    if (!mem || off + 4 > mem.buffer.byteLength) return boxBool(false);
    let c = new DataView(mem.buffer).getInt32(off, true);
    while (c !== null && c !== undefined) {
      if (c === clsId) return boxBool(true);
      const m = classMeta && classMeta[c];
      const pf = classRuntimeParentFn.get(c);
      if (pf !== undefined) { try { return boxBool(toJS(obj) instanceof pf); } catch (_) { return boxBool(false); } }
      c = classRuntimeParent.has(c) ? classRuntimeParent.get(c) : (m ? m.parent : null);
    }
    return boxBool(false);
  };
  const classHandles = new Map();          // clsId → 宿主句柄（缓存 → === 同一）
  const builtinValCache = new Map();       // 内建名 → 句柄缓存（=== 稳定）
  const qzBuiltinValue = (n0) => {         // 取内建全局的宿主句柄（缓存）
    let h0 = builtinValCache.get(n0);
    if (h0 !== undefined) return h0;
    const v0 = globalThis[n0];
    if (v0 === undefined) return TAG;
    h0 = tagHandle(v0); builtinValCache.set(n0, h0);
    return h0;
  };
  const classRuntimeParent = new Map();    // clsId → 运行时父 clsId（动态 extends / mixin）
  const classRuntimeParentFn = new Map();  // clsId → 运行时父宿主函数（$constructor 类值）
  const originalProtoMethods = new WeakSet();  // 编译期挂到 C.prototype 的方法 wrapper（未覆写时走 wasm 快路径）
  const protoKeyOfName = (name) => name.indexOf("@@") === 0 ? (globalThis.Symbol && globalThis.Symbol[name.slice(2)] || name) : name;
  const findProtoDesc = (proto, key) => {
    let cur = proto;
    while (cur && cur !== Object.prototype) {
      const d = Object.getOwnPropertyDescriptor(cur, key);
      if (d) return d;
      cur = Object.getPrototypeOf(cur);
    }
    return null;
  };
  const tagProtoValue = (v) => Array.isArray(v) ? tagHandle(v) : typeof v === "bigint" ? v : ret(v);
  const readProtoDesc = (d, recv) => {
    if (!d) return TAG;
    if (Object.prototype.hasOwnProperty.call(d, "value")) return tagProtoValue(d.value);
    if (typeof d.get === "function") return ret(d.get.call(toJS(recv)));
    return TAG;
  };
  const chainNext = (cc) => {              // 类链下一跳：优先运行时父（mixin），否则静态 parent
    if (!cc) return null;
    const rp = classRuntimeParent.get(cc.id);
    if (rp !== undefined) return classMeta[rp] || null;
    return cc.parent != null ? (classMeta[cc.parent] || null) : null;
  };
  const classObjImpl = (clsId, baseOv) => {
    let o = classObjs.get(clsId);
    if (o) return o;
    const meta = classMeta && classMeta[clsId];
    if (!meta) return null;
    const bp = (meta.builtinParent && typeof globalThis[meta.builtinParent] === "function") ? globalThis[meta.builtinParent] : null;   // 内建父类（Error 族/Array/Map…）：原型链须接真内建原型（err.toString → "Name: msg"）
    const pc = baseOv !== undefined ? baseOv : (meta.parent != null ? classObjImpl(meta.parent) : null);
    const ctor = function (...as3) {   // 宿主承载类：返回真实 JS 对象（引擎 species 如 Array.prototype.map 的 new A(len) 需要对象；返回 tagged BigInt 会被 new 当原始值丢弃 → 造出 plain object 而非真数组）
      const h = buildInstance(clsId, as3);
      const u = BigInt.asUintN(64, h);
      return (u >> 48n) === HOST_HI ? handles[Number(u & MASK32)] : h;
    };
    Object.defineProperty(ctor, "__qzClsId", { value: clsId, configurable: true });
    Object.setPrototypeOf(ctor, pc || bp || Function.prototype);
    // 静态表按**编译期类名**（meta.name）为键；JS 可见 `.name` 可能让位给名推断的显示名
    // （合成类表达式改名，见 clsJsNames）→ 两者分开存，否则静态字段读写会查错桶。
    // 类表达式克隆（isClone）：每次求值须有独立静态桶 → 键加 clsId 后缀，避免同名克隆串味。
    Object.defineProperty(ctor, "__qzStaticsName", { value: meta.isClone ? (meta.name + "\u0000" + clsId) : meta.name, configurable: true });
    Object.defineProperty(ctor, "name", { value: meta.jsName === undefined ? (meta.name || "C") : meta.jsName, configurable: true });
    const proto = Object.create(pc ? pc.prototype : (bp && bp.prototype ? bp.prototype : Object.prototype));
    Object.defineProperty(proto, "constructor", { value: ctor, enumerable: false, writable: true, configurable: true });
    protoCls.set(proto, clsId);   // 记录：该 proto 是用户类原型（super_method 沿链跳过 → 落内建/基原型方法；用 WeakMap 不污染 getOwnPropertyNames）
    ctor.prototype = proto;
    if (classHandles.size >= 0) for (const nm of Object.keys(meta.staticMethods || {})) {
      const sm = meta.staticMethods[nm];
      if (!sm || !exportsRef || typeof exportsRef[sm.name] !== "function") continue;
      try {
        Object.defineProperty(ctor, nm === "@@hasInstance" ? Symbol.hasInstance : nm, {
          value: (...as) => { const aa = [0, 1, 2, 3].map(i => (i < as.length && as[i] !== undefined) ? bitsOf(as[i]) : TAG);   // 实参不足须补 TAG（wasm 调用参数个数固定 5/6）
                             return toJS(exportsRef[sm.name](classValueImpl(clsId), aa[0], aa[1], aa[2], aa[3], TAG)); },   // self = 类值（this.tag 等运行时代）
          writable: true, configurable: true, enumerable: false });
      } catch (_) {}
    }
    // 静态访问器：类值作动态属性读（`const C = mk(); C.g`）时 JS 引擎触发本 getter/setter，
    // self = 类值（与静态字段/方法同一接收者语义）
    if (classHandles.size >= 0) {
      const keyOf = (nm) => nm.indexOf("@@") === 0 ? (Symbol[nm.slice(2)] || nm) : nm;   // @@toStringTag → Symbol.toStringTag
      for (const nm of Object.keys(meta.staticGetters || {})) {
        const gg = meta.staticGetters[nm], ss = (meta.staticSetters || {})[nm];
        try {
          Object.defineProperty(ctor, keyOf(nm), {
            get: gg && exportsRef && exportsRef[gg.name] ? function () { return toJS(exportsRef[gg.name](classValueImpl(clsId), TAG, TAG, TAG, TAG)); } : undefined,
            set: ss && exportsRef && exportsRef[ss.name] ? function (v) { return toJS(exportsRef[ss.name](classValueImpl(clsId), bitsOf(v), TAG, TAG, TAG)); } : undefined,
            configurable: true, enumerable: false });
        } catch (_) {}
      }
    }
    if (classHandles.size >= 0) {   // 实例方法/访问器挂到 prototype（JS 语义：C.prototype.get / Object.getOwnPropertyNames(C.prototype)）
      const symKey = (nm0) => nm0.indexOf("@@") === 0 ? (Symbol[nm0.slice(2)] || nm0) : nm0;   // @@toStringTag → Symbol.toStringTag
      for (const nm of Object.keys(meta.methods || {})) {
        const mm = meta.methods[nm];
        if (!mm || !exportsRef || typeof exportsRef[mm.name] !== "function") continue;
        const mf = mkInstMethod(mm);
        originalProtoMethods.add(mf);
        try { Object.defineProperty(proto, symKey(nm), { value: mf, writable: true, configurable: true, enumerable: false }); } catch (_) {}
      }
      for (const nm of Object.keys(meta.getters || {})) {
        const gg = meta.getters[nm], ss = (meta.setters || {})[nm];
        try {
          Object.defineProperty(proto, symKey(nm), {
            get: gg && exportsRef && exportsRef[gg.name] ? mkInstMethod(gg) : undefined,
            set: ss && exportsRef && exportsRef[ss.name] ? mkInstMethod(ss) : undefined,
            configurable: true, enumerable: false });
        } catch (_) {}
      }
    }
    classObjs.set(clsId, ctor);
    return ctor;
  };
  const buildInstance = (clsId, args) => {                    // Reflect.construct / 宿主侧构造 → wasm 实例句柄
    const meta = classMeta && classMeta[clsId];
    if (!meta || !mem) return TAG;
    const size = Math.max(meta.size || 16, 16);
    const off = bumpAlloc(size, K_POJO, (size - 8) >> 3);   // 实例布局同 POJO：槽 [8,size) 每组 8 字节
    const dv = new DataView(mem.buffer);
    dv.setInt32(off, clsId, true);
    dv.setInt32(off + 4, size, true);   // [4]=size（与 wasm 侧 _emitNewCall 一致；字段越界检查 + 内联读写都依赖此槽）
    for (let k = 8; k < size; k += 8) dv.setBigInt64(off + k, TAG, true);   // 字段槽 = undefined
    const self = (0x7ffen << 48n) | BigInt(off);
    if (meta.hostBacked) {                       // 用户类 extends 内建（合成 ctor）：宿主内建实例 + 类 prototype
      const bp = (meta.builtinParent && typeof globalThis[meta.builtinParent] === "function") ? globalThis[meta.builtinParent] : null;
      const nt = classObjImpl(clsId);
      if (bp && nt) {
        const as4 = (args || []).slice(0, 4);
        try {
          const r = Reflect.construct(bp, as4, nt);
          const h = typeof r === "bigint" ? r : Array.isArray(r) ? tagHandle(r) : ret(r);
          const fnC = exportsRef && meta.ctor && exportsRef[meta.ctor];
          if (typeof fnC === "function" && h !== TAG) {   // 跑本类字段默认值（写宿主属性；基类已由 Reflect.construct 构造）
            const a = as4.map(x => bitsOf(x));
            while (a.length < 4) a.push(TAG);
            fnC(h, a[0], a[1], a[2], a[3]);
          }
          return h;
        } catch (e) { if (!(e instanceof Error)) throw e; throwValue(e); return TAG; }
      }
    }
    const fnC = exportsRef && meta.ctor && exportsRef[meta.ctor];
    if (typeof fnC === "function") {
      const as4 = (args || []).slice(0, 4).map(x => bitsOf(x));
      while (as4.length < 4) as4.push(TAG);
      fnC(self, as4[0], as4[1], as4[2], as4[3]);
    }
    return self;
  };
  const classValueImpl = (clsId) => {
    let h = classHandles.get(clsId);
    if (h !== undefined) return h;
    const c = classObjImpl(clsId);
    if (!c) return TAG;
    h = ret(c);
    classHandles.set(clsId, h);
    return h;
  };
  // ── 类值反射助手（静态字段/方法/访问器 + 固有属性）──
  const clsOf = (v) => {
    const u = BigInt.asUintN(64, v);
    if ((u >> 48n) !== HOST_HI) return -1;
    const o = handles[Number(u & MASK32)];
    return (typeof o === "function" && typeof o.__qzClsId === "number") ? o.__qzClsId : -1;
  };
  const clsStateMap = new Map();
  const clsStateOf = (cid) => {
    let s = clsStateMap.get(cid);
    if (!s) { s = { props: new Map(), frozen: false, sealed: false, nonext: false, seeded: false }; clsStateMap.set(cid, s); }
    return s;
  };
  const clsMetaOf = (cid) => (classMeta && classMeta[cid]) || null;
  const clsParentOf = (cid) => { if (classRuntimeParent.has(cid)) return classRuntimeParent.get(cid); const m = clsMetaOf(cid); return m && m.parent != null ? m.parent : null; };
  const clsCtor = (cid) => classObjImpl(cid);
  const clsKeyOfName = (name) => (typeof name === "string" && name.indexOf("@@") === 0) ? (Symbol[name.slice(2)] || name) : name;
  const clsNameOfKey = (key) => {
    if (typeof key === "symbol") {
      for (const kn of ["hasInstance", "toStringTag", "toPrimitive", "iterator", "asyncIterator", "species", "match", "replace", "search", "split", "isConcatSpreadable", "unscopables"])
        if (Symbol[kn] === key) return "@@" + kn;
      return null;
    }
    return String(key);
  };
  const clsInternalName = (name) => typeof name !== "string" || (name.length > 0 && name.charCodeAt(0) === 35)
    || name === "__qzClsId" || name === "__qzStaticsName" || name === "__qz_sei" || name.startsWith("@@qz");
  const clsCidOfKeyId = (id) => {
    const nm = strings[id];
    if (typeof nm !== "string" || !classMeta) return -1;
    let found = -1;
    for (const k of Object.keys(classMeta)) {
      const m = classMeta[k];
      if (m && m.name === nm) { found = Number(k); if (!m.isClone) break; }
    }
    return found;
  };
  const clsStatics = (cid, create) => {
    const c = clsCtor(cid);
    const k = c && typeof c.__qzStaticsName === "string" ? c.__qzStaticsName : null;
    if (!k) return null;
    let o = statics.get(k);
    if (!o && create) { o = {}; statics.set(k, o); }
    return o || null;
  };
  const clsFieldNames = (meta) => {
    const out = [], seen = new Set();
    for (const id of (meta.staticFieldOrder || [])) { const n = strings[id]; if (typeof n === "string" && !seen.has(n)) { seen.add(n); out.push(n); } }
    if (!out.length) for (const n of Object.keys(meta.staticFields || {})) out.push(n);
    return out;
  };
  const clsOrderNames = (meta) => {
    const out = [], seen = new Set();
    for (const id of (meta.staticOrder || [])) { const n = strings[id]; if (typeof n === "string" && !seen.has(n)) { seen.add(n); out.push(n); } }
    if (!out.length) {
      for (const k of Object.keys(meta.staticMethods || {})) if (!seen.has(k)) { seen.add(k); out.push(k); }
      for (const k of [...Object.keys(meta.staticGetters || {}), ...Object.keys(meta.staticSetters || {})]) if (!seen.has(k)) { seen.add(k); out.push(k); }
    }
    return out;
  };
  const clsNormFnRaw = (fn) => {
    if (fn === undefined || typeof fn !== "function") return undefined;
    const raw = fn.__qzClo !== undefined ? fn.__qzClo : bitsOf(fn);
    if ((BigInt.asUintN(64, raw) >> 48n) === CLO_HI) {
      const off = Number(BigInt.asUintN(64, raw) & MASK32);
      if (!cloProps.has(off)) cloProps.set(off, fn);
    }
    return raw;
  };
  const clsRawFnJs = (raw) => {
    if (raw === undefined) return undefined;
    const u = BigInt.asUintN(64, raw);
    if ((u >> 48n) === CLO_HI) {
      const off = Number(u & MASK32);
      let f = cloProps.get(off);
      if (!f) { f = cloWrap(raw); cloProps.set(off, f); }
      return f;
    }
    return handles[idxOf(raw)];
  };
  const clsInvokeRawGet = (raw, recvCid) => {
    if (raw === undefined) return TAG;
    const u = BigInt.asUintN(64, raw);
    if ((u >> 48n) === CLO_HI) return closureCall(raw, TAG, TAG, TAG, TAG, undefined, classValueImpl(recvCid));
    const fn = handles[idxOf(raw)];
    if (typeof fn !== "function") return TAG;
    const rv = fn.call(toJS(classValueImpl(recvCid)));
    return rv === undefined ? TAG : ret(rv);
  };
  const clsInvokeRawSet = (raw, recvCid, val) => {
    if (raw === undefined) return false;
    const u = BigInt.asUintN(64, raw);
    if ((u >> 48n) === CLO_HI) { closureCall(raw, val, TAG, TAG, TAG, undefined, classValueImpl(recvCid)); return true; }
    const fn = handles[idxOf(raw)];
    if (typeof fn !== "function") return false;
    fn.call(toJS(classValueImpl(recvCid)), toJS(val));
    return true;
  };
  const clsMetaGet = (owner, name, recvCid) => {
    const m = clsMetaOf(owner), gg = m && m.staticGetters && own(m.staticGetters, name), ex = gg && exportsRef ? exportsRef[gg.name] : null;
    if (typeof ex !== "function") return TAG;
    const rr = ex(classValueImpl(recvCid), TAG, TAG, TAG, TAG);
    return rr === undefined ? TAG : rr;
  };
  const clsMetaSet = (owner, name, recvCid, val) => {
    const m = clsMetaOf(owner), ss = m && m.staticSetters && own(m.staticSetters, name), ex = ss && exportsRef ? exportsRef[ss.name] : null;
    if (typeof ex !== "function") return false;
    ex(classValueImpl(recvCid), val, TAG, TAG, TAG);
    return true;
  };
  const clsFnCache = new Map();
  const clsFn = (owner, name, kind) => {
    const key = owner + "\0" + name + "\0" + kind;
    if (clsFnCache.has(key)) return clsFnCache.get(key);
    const m = clsMetaOf(owner);
    let fn;
    if (kind === 0 && m && own(m.staticMethods, name) !== undefined) {
      const sm = m.staticMethods[name], ex = exportsRef && sm ? exportsRef[sm.name] : null;
      if (typeof ex === "function") fn = function (...as) { const aa = [0, 1, 2, 3].map(i => (i < as.length && as[i] !== undefined) ? bitsOf(as[i]) : TAG); return toJS(ex(classValueImpl(owner), aa[0], aa[1], aa[2], aa[3], TAG)); };
    } else if (kind === 1 && m && own(m.staticGetters, name) !== undefined) {
      const gg = m.staticGetters[name], ex = exportsRef && gg ? exportsRef[gg.name] : null;
      if (typeof ex === "function") fn = function () { return toJS(ex(classValueImpl(owner), TAG, TAG, TAG, TAG)); };
    } else if (kind === 2 && m && own(m.staticSetters, name) !== undefined) {
      const ss = m.staticSetters[name], ex = exportsRef && ss ? exportsRef[ss.name] : null;
      if (typeof ex === "function") fn = function (v) { return toJS(ex(classValueImpl(owner), bitsOf(v), TAG, TAG, TAG)); };
    }
    if (fn) clsFnCache.set(key, fn);
    return fn;
  };
  const clsIsInherent = (name) => name === "length" || name === "name" || name === "prototype";
  const clsInherentValue = (cid, name) => {
    const m = clsMetaOf(cid);
    if (name === "length") return m && typeof m.ctorLen === "number" ? m.ctorLen : 0;
    if (name === "name") {
      if (m && m.nameStrId != null && strings[m.nameStrId] !== undefined) return strings[m.nameStrId];
      return m && m.jsName !== undefined ? m.jsName : ((m && m.name) || "C");
    }
    const c = clsCtor(cid); return c ? c.prototype : undefined;
  };
  const clsSeed = (cid) => {
    const st = clsStateOf(cid);
    if (st.seeded) return st;
    st.seeded = true;
    const meta = clsMetaOf(cid);
    if (!meta) return st;
    st.props.set("length", { kind: 1, raw: ret(clsInherentValue(cid, "length")), w: false, e: false, c: true });
    st.props.set("name", { kind: 1, raw: ret(clsInherentValue(cid, "name")), w: false, e: false, c: true });
    st.props.set("prototype", { kind: 1, raw: ret(clsInherentValue(cid, "prototype")), w: false, e: false, c: false });
    const names = [], seen = new Set();
    const addName = (n) => { if (typeof n === "string" && !clsInternalName(n) && !seen.has(n)) { seen.add(n); names.push(n); } };
    for (const n of clsOrderNames(meta)) addName(n);
    for (const n of clsFieldNames(meta)) addName(n);
    for (const n of Object.keys(meta.staticFields || {})) addName(n);
    for (const n of Object.keys(meta.staticMethods || {})) addName(n);
    for (const n of [...Object.keys(meta.staticGetters || {}), ...Object.keys(meta.staticSetters || {})]) addName(n);
    const old = clsStatics(cid, false);
    for (const n of Object.keys(old || {})) addName(n);
    for (const name of names) {
      if (st.props.has(name)) continue;
      if (own(meta.staticFields, name) !== undefined) {
        const raw = old && own(old, name) !== undefined ? old[name] : TAG;
        st.props.set(name, { kind: 1, raw, w: true, e: true, c: true });
      } else if (own(meta.staticGetters, name) !== undefined || own(meta.staticSetters, name) !== undefined) {
        st.props.set(name, { kind: 2, gm: own(meta.staticGetters, name) !== undefined, sm: own(meta.staticSetters, name) !== undefined, w: false, e: false, c: true });
      } else if (own(meta.staticMethods, name) !== undefined) {
        const fn = clsFn(cid, name, 0);
        const raw = old && own(old, name) !== undefined ? old[name] : (fn ? ret(fn) : TAG);
        st.props.set(name, { kind: 1, raw, w: true, e: false, c: true });
      } else if (old && own(old, name) !== undefined) {
        st.props.set(name, { kind: 1, raw: old[name], w: true, e: true, c: true });
      }
    }
    return st;
  };
  const clsOwnInfo = (cid, name) => {
    if (typeof name !== "string" || clsInternalName(name)) return null;
    if (!clsMetaOf(cid)) return null;
    return clsSeed(cid).props.get(name) || null;
  };
  const clsOwnKind = (cid, name) => { const p = clsOwnInfo(cid, name); return p ? p.kind : 0; };
  const clsOwnIsEnum = (cid, name) => { const p = clsOwnInfo(cid, name); return !!(p && p.e); };
  const clsDescOfInfo = (cid, name, info) => {
    if (info.kind === 1) return { value: info.raw === undefined ? undefined : toJS(info.raw), writable: !!info.w, enumerable: !!info.e, configurable: !!info.c };
    const get = info.gm ? clsFn(cid, name, 1) : clsRawFnJs(info.getRaw);
    const set = info.sm ? clsFn(cid, name, 2) : clsRawFnJs(info.setRaw);
    return { get, set, enumerable: !!info.e, configurable: !!info.c };
  };
  const clsChain = (cid) => { const out = [], seen = new Set(); let c = cid; while (c != null && !seen.has(c) && clsMetaOf(c)) { seen.add(c); out.push(c); c = clsParentOf(c); } return out; };
  const clsLookup = (cid, name) => {
    if (typeof name !== "string" || clsInternalName(name)) return null;
    for (const c of clsChain(cid)) {
      if (!clsMetaOf(c)) continue;
      const p = clsOwnInfo(c, name);
      if (p) return { owner: c, prop: p };
    }
    return null;
  };
  const clsDescSyntaxError = (desc) => {
    if (desc === null || (typeof desc !== "object" && typeof desc !== "function")) return "Property description must be an object";
    const hasG = "get" in desc, hasS = "set" in desc, hasV = "value" in desc, hasW = "writable" in desc;
    if ((hasG || hasS) && (hasV || hasW)) return "Invalid property descriptor. Cannot both specify accessors and a value or writable attribute";
    if (hasG && desc.get !== undefined && typeof desc.get !== "function") return "Getter must be a function";
    if (hasS && desc.set !== undefined && typeof desc.set !== "function") return "Setter must be a function";
    return null;
  };
  // 返回 0 成功，1 Apply 失败，2 描述符/键语法失败。
  const clsDefineRaw = (cid, key, desc) => {
    if (clsDescSyntaxError(desc)) return 2;
    const name = clsNameOfKey(key);
    if (name === null) return 2;
    if (clsInternalName(name)) return 2;
    const st = clsSeed(cid);
    const cur = st.props.get(name) || null;
    const hasV = "value" in desc, hasW = "writable" in desc, hasG = "get" in desc, hasS = "set" in desc;
    const hasE = "enumerable" in desc, hasC = "configurable" in desc;
    const accReq = hasG || hasS, dataReq = hasV || hasW;
    if (!cur) {
      if (st.nonext || st.sealed || st.frozen) return 1;
    } else if (!cur.c) {
      if (hasC && !!desc.configurable) return 1;
      if (hasE && !!desc.enumerable !== cur.e) return 1;
      if (accReq && cur.kind !== 2) return 1;
      if (dataReq && cur.kind !== 1) return 1;
      if (cur.kind === 2) {
        if (hasG) {
          if (cur.gm ? desc.get !== clsFn(cid, name, 1) : clsNormFnRaw(desc.get) !== cur.getRaw) return 1;
        }
        if (hasS) {
          if (cur.sm ? desc.set !== clsFn(cid, name, 2) : clsNormFnRaw(desc.set) !== cur.setRaw) return 1;
        }
      } else if (!cur.w) {
        if (hasW && !!desc.writable) return 1;
        if (hasV && !sameDescValue(desc.value, cur.raw === undefined ? undefined : toJS(cur.raw))) return 1;
      }
    }
    const kind = accReq ? 2 : dataReq ? 1 : (cur ? cur.kind : 1);
    const e = hasE ? !!desc.enumerable : (cur ? cur.e : false);
    const c = hasC ? !!desc.configurable : (cur ? cur.c : false);
    if (kind === 2) {
      let gm = false, sm = false, getRaw, setRaw;
      if (hasG) { if (desc.get !== undefined) getRaw = clsNormFnRaw(desc.get); }
      else if (cur && cur.kind === 2) { gm = !!cur.gm; getRaw = cur.getRaw; }
      if (hasS) { if (desc.set !== undefined) setRaw = clsNormFnRaw(desc.set); }
      else if (cur && cur.kind === 2) { sm = !!cur.sm; setRaw = cur.setRaw; }
      st.props.set(name, { kind: 2, w: false, e, c, gm, sm, getRaw, setRaw });
    } else {
      const w = hasW ? !!desc.writable : (cur && cur.kind === 1 ? cur.w : false);
      let raw = TAG;
      if (hasV) {
        const same = cur && cur.kind === 1 && sameDescValue(desc.value, cur.raw === undefined ? undefined : toJS(cur.raw));
        raw = same ? (cur.raw === undefined ? TAG : cur.raw) : ret(desc.value);
      } else if (cur && cur.kind === 1) raw = cur.raw === undefined ? TAG : cur.raw;
      st.props.set(name, { kind: 1, w, e, c, raw });
    }
    return 0;
  };
  const clsGet = (cid, name, recvCid) => {
    const lk = clsLookup(cid, name);
    if (!lk) {
      const k = clsKeyOfName(name), kk = typeof k === "symbol" ? k : String(k);
      const fp = Object.prototype.hasOwnProperty.call(Function.prototype, kk) ? Function.prototype[kk] : undefined;
      return fp === undefined ? null : ret(fp);
    }
    const p = lk.prop, rc = recvCid != null ? recvCid : cid;
    if (p.kind === 2) {
      if (p.gm) return clsMetaGet(lk.owner, name, rc);
      return p.getRaw !== undefined ? clsInvokeRawGet(p.getRaw, rc) : TAG;
    }
    return p.raw === undefined ? TAG : p.raw;
  };
  const clsDesc = (cid, name) => {
    const p = clsOwnInfo(cid, name);
    return p ? clsDescOfInfo(cid, name, p) : undefined;
  };
  const clsIsIndexStr = (s) => /^(0|[1-9]\d*)$/.test(s) && Number(s) < 4294967295;
  const clsKeysRaw = (cid) => {
    if (!clsMetaOf(cid)) return [];
    const st = clsSeed(cid), list = [], seen = new Set();
    const add = (n) => { if (typeof n !== "string" || clsInternalName(n) || seen.has(n)) return; seen.add(n); list.push(n); };
    for (const n of st.props.keys()) add(n);
    const strs = [], syms = [];
    for (const n of list) { if (n.startsWith("@@") && Symbol[n.slice(2)]) syms.push(n); else strs.push(n); }
    const nums = strs.filter(clsIsIndexStr).sort((a, b) => Number(a) - Number(b));
    const rest = strs.filter(s => !clsIsIndexStr(s));
    return nums.concat(rest, syms);
  };
  const clsKeys = (cid, opts) => {
    const o = opts || {}, out = [];
    for (const n of clsKeysRaw(cid)) {
      const isSym = n.startsWith("@@") && !!Symbol[n.slice(2)];
      if (o.stringsOnly && isSym) continue;
      if (o.symbolsOnly && !isSym) continue;
      if (o.enumOnly && !clsOwnIsEnum(cid, n)) continue;
      out.push(isSym ? Symbol[n.slice(2)] : n);
    }
    return out;
  };
  const clsSet = (cid, name, val, throwOnFail) => {
    const fail = (msg) => { if (throwOnFail) throwValue(new TypeError(msg || "Cannot assign to read only property")); return false; };
    if (typeof name !== "string") return fail("Cannot set symbol property on class value");
    if (clsInternalName(name)) return fail("Cannot set internal class property");
    const lk = clsLookup(cid, name);
    if (lk) {
      const p = lk.prop;
      if (p.kind === 2) {
        if (p.sm) { if (clsMetaSet(lk.owner, name, cid, val)) return true; }
        else if (p.setRaw !== undefined) { if (clsInvokeRawSet(p.setRaw, cid, val)) return true; }
        return fail("Cannot set property which has only a getter");
      }
      if (!p.w) return fail("Cannot assign to read only property");
      if (lk.owner === cid) { p.raw = val === undefined ? TAG : val; return true; }
      const st = clsStateOf(cid);
      if (st.nonext || st.sealed || st.frozen) return fail("Cannot add property, object is not extensible");
      clsSeed(cid).props.set(name, { kind: 1, raw: val === undefined ? TAG : val, w: true, e: true, c: true });
      return true;
    }
    const st = clsStateOf(cid);
    if (st.nonext || st.sealed || st.frozen) return fail("Cannot add property, object is not extensible");
    clsSeed(cid).props.set(name, { kind: 1, raw: val === undefined ? TAG : val, w: true, e: true, c: true });
    return true;
  };
  const clsDelete = (cid, name, throwOnFail) => {
    const fail = () => { if (throwOnFail) throwValue(new TypeError("Cannot delete property '" + String(name) + "' of object")); return false; };
    const p = clsOwnInfo(cid, name);
    if (!p) return true;
    if (!p.c) return fail();
    const st = clsSeed(cid);
    st.props.delete(name);
    return true;
  };
  const clsFreezeSeal = (cid, freeze) => {
    const st = clsSeed(cid);
    st.nonext = true; st.sealed = true;
    if (freeze) st.frozen = true;
    for (const p of st.props.values()) {
      p.c = false;
      if (freeze && p.kind === 1) p.w = false;
    }
  };
  const clsPreventExtensions = (cid) => { clsStateOf(cid).nonext = true; };
  const clsIsExtensible = (cid) => { const st = clsStateOf(cid); return !(st.frozen || st.sealed || st.nonext); };
  const clsIsSealedDerived = (cid) => {
    const st = clsSeed(cid);
    if (!(st.frozen || st.sealed || st.nonext)) return false;
    for (const p of st.props.values()) if (p.c) return false;
    return true;
  };
  const clsIsFrozenDerived = (cid) => {
    const st = clsSeed(cid);
    if (!(st.frozen || st.sealed || st.nonext)) return false;
    for (const p of st.props.values()) {
      if (p.c) return false;
      if (p.kind === 1 && p.w) return false;
    }
    return true;
  };
  const clsHas = (cid, name) => {
    if (clsLookup(cid, name)) return true;
    const k = clsKeyOfName(name);
    return (typeof k === "symbol" ? k : String(k)) in Function.prototype;
  };
  const clsGetKey = (cid, key, recvCid) => {
    const name = clsNameOfKey(key);
    if (name === null) return null;
    return clsGet(cid, name, recvCid);
  };
  const clsValuesArr = (cid, entries) => clsKeys(cid, { enumOnly: true, stringsOnly: true }).map(k => {
    const raw = clsGet(cid, k);
    const v = raw === null || raw === TAG ? undefined : toJS(raw);
    return entries ? [k, v] : v;
  });
  const clsNoteOrder = (dst, name) => {
    syncOrder();
    const dof = Number(BigInt.asUintN(64, dst) & MASK32);
    let l = orderMap.get(dof); if (!l) { l = []; orderMap.set(dof, l); }
    if (l.indexOf(name) < 0) l.push(name);
  };
  const clsAssignKey = (dst, key, raw) => {
    const name = clsNameOfKey(key);
    const dc = clsOf(dst);
    if (dc >= 0) { if (name !== null) clsSet(dc, name, raw === undefined ? TAG : raw, true); return; }
    const u = BigInt.asUintN(64, dst), h = u >> 48n, off = Number(u & MASK32);
    const val = raw === undefined ? TAG : raw;
    if (h === HOST_HI) {
      const o = handles[off];
      if (o && (typeof o === "object" || typeof o === "function")) o[typeof key === "symbol" ? key : name] = toJS(val);
      return;
    }
    if (h === TAG_HI && off < 8) { handles[off] = toJS(val); return; }
    setIndexImpl(dst, ret(key), val);
    if (typeof key !== "symbol" && name !== null && ((h === TAG_HI && off >= 8) || h === INST_HI)) clsNoteOrder(dst, name);
  };
  const clsAssignInto = (dst, srcCid) => {
    for (const key of clsKeys(srcCid, { enumOnly: true })) {
      const name = clsNameOfKey(key); if (name === null) continue;
      const raw = clsGet(srcCid, name);
      clsAssignKey(dst, key, raw === null ? TAG : raw);
    }
  };
  const clsAssignFromJS = (dstCid, o) => {
    if (o == null) return;
    for (const k of Object.keys(o)) clsSet(dstCid, k, ret(o[k]), true);
    for (const sy of Object.getOwnPropertySymbols(o)) {
      if (!Object.prototype.propertyIsEnumerable.call(o, sy)) continue;
      const nm = clsNameOfKey(sy); if (nm !== null) clsSet(dstCid, nm, ret(o[sy]), true);
    }
  };
  const liveIter = (recv, kind) => {
    let i = 0;
    const it = {
      next() {
        const off = Number(BigInt.asUintN(64, recv) & MASK32);
        const dv = new DataView(mem.buffer);
        const len = dv.getInt32(off, true);
        if (i >= len) return { value: undefined, done: true };
        const dataOff = dv.getInt32(off + 8, true);
        const raw = BigInt.asUintN(64, dv.getBigInt64(dataOff + i * 8, true));
        const idx = i++;
        if (kind === "keys") return { value: idx, done: false };
        if (raw === HOLE) return { value: undefined, done: false };
        const v = toJS(raw);
        return { value: kind === "values" ? v : [idx, v], done: false };
      },
      [Symbol.iterator]() { return this; },
    };
    return tagHandle(it);
  };
  // void 方法（wasm 签名无 result）在 V8 解释执行时 `fn(...)` 返回 undefined，
  // 而 method_call 的导入签名是 (result i64) → 「Cannot convert undefined to a BigInt」。
  // WAMR AOT 容忍该错配，故只有 pure-wasm 路径崩。此处统一归一为 TAG（= undefined 的句柄表示）。
  const callM = (fn, args) => { const r = fn(...args); return r === undefined ? TAG : r; };
  // 类方法派发（method_call 的实例/宿主承载共用）：fn = wasm 方法导出，m = classMeta 方法元，recv/args 为 tagged。
  const dispatchMethCls = (fn, m, recv, a0, a1, a2, a3, ovf, argc) => {
    const R = callM;   // void 方法（i64 签名缺失）在 pure-wasm 下返回 undefined → 归一为 TAG
    const ex = (ovf === undefined || ovf === TAG) ? [] : (toJS(ovf) || []);
    const flat = [a0, a1, a2, a3].concat(ex.slice(1).map(bitsOf));   // 统一为 tagged（ex 元素是 JS 值）
    if (m.rest) {
      const nFix = m.synthThis ? Math.max(0, (m.n || 2) - 2) : ((m.n || 1) - 1);
      // 前 4 槽按 argc 判存在（0 = 旧约定），溢出段恒存在。
      const tail = flat.slice(nFix).filter((x, i) => nFix + i >= 4 || (argc >= 0 ? nFix + i < argc : givenSlot(x)));
      const head = flat.slice(0, nFix);
      const out2 = [recv].concat(head, [arrWriteback(tail.map(toJS))]);
      while (out2.length < 5) out2.push(TAG);
      return R(fn, out2);
    }
    if ((m.n || 0) > 4) {
      const n2 = m.n;
      const ovfA2 = flat.slice(3, n2).map(x => x === undefined ? TAG : x);
      return R(fn, [recv, flat[0], flat[1], flat[2], flat[3], arrWriteback(ovfA2.map(toJS))]);
    }
    return R(fn, [recv, a0, a1, a2, a3]);
  };
  // sort/toSorted 自实现确定性稳定归并，**不委托宿主 Array.prototype.sort**：引擎排序
  // 实现相关（矛盾 comparator 下 V8 与 quickjs-ng 分序），而「同一段 TS 两档同序」是硬
  // 要求。归并的趟数、区间划分、平手取左固定 → 比较调用序列由长度唯一确定，与 C 档
  // guest_entry.c 的 qz_arr_sort_op 同算法（改一边必须同步另一边）。
  // 语义对齐 ES：undefined（含洞）不参与排序、落到尾部；无 comparator → ToString 后按
  // UTF-16 码元序；comparator 结果 ToNumber，NaN 视作 +0；比较器以 this=undefined 调用。
  const sortRunsInto = (items, cmp) => {          // 与 C 档同形的自底向上稳定归并
    const m = items.length;
    const tmp = new Array(m);
    for (let width = 1; width < m; width *= 2) {
      for (let left = 0; left + width < m; left += 2 * width) {
        const mid = left + width, right = Math.min(left + 2 * width, m);
        let i = left, j = mid, k = left;
        while (i < mid && j < right) tmp[k++] = cmp(items[i], items[j]) <= 0 ? items[i++] : items[j++];
        while (i < mid) tmp[k++] = items[i++];
        while (j < right) tmp[k++] = items[j++];
        for (let t = left; t < right; t++) items[t] = tmp[t];
      }
    }
    return items;
  };
  const sortCmp = (cb, hasCb) => hasCb
    ? (x, y) => { const n = Number(toJS(closureCall(cb, x, y, TAG, TAG, undefined, TAG)));
                  return Number.isNaN(n) ? 0 : (n > 0 ? 1 : (n < 0 ? -1 : 0)); }
    : (x, y) => { const sx = String(toJS(x)), sy = String(toJS(y));   // Symbol 元素 → TypeError（规范）
                  return sx < sy ? -1 : (sx > sy ? 1 : 0); };
  // 比较器错误文案里的值形态：原始值按 V8 形态（V8 渲染时不调用户 toString），
  // symbol 取 description，其余（对象/函数）一律 "[object Object]"。
  const cmpDisplay = (v) => {
    if (typeof v === "string") return v;
    if (v === null) return "null";
    if (typeof v === "symbol") return v.description === undefined ? "Symbol()" : "Symbol(" + v.description + ")";
    if (typeof v === "object") return "[object Object]";
    return String(v);                                       // number / boolean / bigint
  };
  // 数组排序（recv=0x7FFB 内存块）：全程搬 tagged 位 → 元素身份（POJO/实例句柄）不变。
  // copy=true 返回新数组（toSorted），否则原地写回。两种形态长度都是 n，尾部写 **present
  // undefined（TAG）而不是洞（HOLE）**：规范 SortIndexedProperties 把 undefined/洞计到
  // 尾部后用 CreateDataProperty 逐个赋 undefined → 排完 `k in a` 为 true（V8 同形）。
  // 写 HOLE 会让尾部索引消失（`in`/for-in/Object.keys 全变），故 C 档 qz_arr_sort_op
  // 与本档都必须用 TAG。
  const sortArrBits = (recv, cb, copy) => {
    const off = Number(BigInt.asUintN(64, recv) & MASK32);
    const dv = new DataView(mem.buffer);
    const len = Math.max(0, dv.getInt32(off, true));
    const dataOff = dv.getInt32(off + 8, true);
    const items = [];
    for (let i = 0; i < len; i++) {
      const u = BigInt.asUintN(64, dv.getBigInt64(dataOff + i * 8, true));
      if (u === TAG || u === HOLE) continue;                     // undefined/洞不参与
      items.push(BigInt.asIntN(64, u));
    }
    const cv = toJS(cb);
    if (cv !== undefined && typeof cv !== "function") {
      // 规范：comparefn 非 undefined 且不可调 → TypeError（检查先于任何重排）。
      // 对象文本 V8 用引擎内部形（#<Object>），不复刻；C 档同规则（qz_sort_cb_display）。
      throwValue(new TypeError("The comparison function must be either a function or undefined: " + cmpDisplay(cv)));
      return recv;
    }
    sortRunsInto(items, sortCmp(cb, cv !== undefined));
    const m = items.length;
    if (copy) {
      if (m < len) { items.length = len; items.fill(TAG, m); }   // 尾部补 present-undefined（长度不变）
      return arrWriteback(items);
    }
    for (let i = 0; i < len; i++)
      dv.setBigInt64(dataOff + i * 8, i < m ? items[i] : TAG, true);
    return recv;
  };
  const doArrMethod = (recv, mid, a0, a1, a2, a3, ex, argc) => {   // ex = 溢出实参（ovf[1..]，ovf[0] 已在 a3）；argc = 实参个数（0 = 旧约定）
    const slots = [a0, a1, a2, a3];
    const given = (i) => argc >= 0 ? i < argc : givenSlot(slots[i]);   // 显式 undefined/null 算已传
    const extra = (first) => slots.slice(first).filter((x, i) => given(first + i)).map(toJS);
    const name = strings[mid];
    const arr = () => arrRead(recv);
    const cbv = (h, v, i, acc) => toJS(closureCall(h, bitsOf(v), box(i), acc === undefined ? recv : acc, TAG, undefined, given(1) ? a1 : undefined, argc));   // thisArg（map/filter…第 2 实参）→ 闭包 receiver（合成方法 lambda 的 this）
    let r;
    switch (name) {
      case "indexOf":     r = given(1) ? arr().indexOf(toJS(a0), toJS(a1)) : arr().indexOf(toJS(a0)); break;   // 未传 fromIndex 必须**省略实参**（传 undefined 语义不同）
      case "lastIndexOf": r = given(1) ? arr().lastIndexOf(toJS(a0), toJS(a1)) : arr().lastIndexOf(toJS(a0)); break;
      case "includes":    r = given(1) ? arr().includes(toJS(a0), toJS(a1)) : arr().includes(toJS(a0)); break;   // SameValueZero；不跳洞；支持 fromIndex
      case "findLast":    { const len = arr().length; const cb3 = (v, i) => toJS(closureCall(a0, bitsOf(v), box(i), recv, TAG, undefined, given(1) ? a1 : undefined, 3)); r = undefined;
                            for (let i = len - 1; i >= 0; i--) { const v = arrAtLive(recv, i); if (!!cb3(v, i)) { r = v; break; } } break; }
      case "findLastIndex": { const len = arr().length; const cb3 = (v, i) => toJS(closureCall(a0, bitsOf(v), box(i), recv, TAG, undefined, given(1) ? a1 : undefined, 3)); r = -1;
                            for (let i = len - 1; i >= 0; i--) { const v = arrAtLive(recv, i); if (!!cb3(v, i)) { r = i; break; } } break; }
      case "slice":       r = arr().slice(toJS(a0), given(1) ? toJS(a1) : undefined); break;
      case "concat":      r = arr().concat(...extra(0)); break;
      case "join":        r = arr().map(x => x === undefined || x === null ? "" : String(x)).join(toJS(a0) === undefined ? "," : String(toJS(a0))); break;
      case "reverse":     r = arrSetInPlace(recv, arr().reverse()); return recv;
      case "shift":       { const a = arr(); r = a.length ? a.shift() : undefined; arrSetInPlace(recv, a); return ret(r); }
      case "pop":         { const a = arr(); r = a.length ? a.pop() : undefined; arrSetInPlace(recv, a); return ret(r); }
      // unshift 同 push：a1..a3/溢出槽都必须插入（JS 语义插入全部实参），只插 a0 会静默丢参
      case "unshift":     { const a = arr(); a.unshift(...slots.filter((x, i) => given(i)).map(toJS).concat(ex || [])); arrSetInPlace(recv, a); return box(a.length); }
      case "push":        { const a = arr(); a.push(...slots.filter((x, i) => given(i)).map(toJS).concat(ex || [])); arrSetInPlace(recv, a); return box(a.length); }   // 展开/动态路径的 push（快路径见发射器）
      case "map":         r = arr().map((v, i) => cbv(a0, v, i)); break;
      case "filter":      r = arr().filter((v, i) => !!cbv(a0, v, i)); break;
      case "reduce$i":    { const a = arr();   // 调用点确认「提供了初值」（即便值为 undefined）：空数组 → undefined 而非抛
                            const rc = (acc, v, i) => toJS(closureCall(a0, bitsOf(acc), bitsOf(v), box(i)));
                            r = a.reduce((acc, v, i) => rc(acc, v, i), toJS(a1)); break; }
      case "reduce":      { const a = arr();
                            const rc = (acc, v, i) => toJS(closureCall(a0, bitsOf(acc), bitsOf(v), box(i)));
                            if (a.length === 0 && !given(1)) { throwValue(new TypeError("Reduce of empty array with no initial value")); return TAG; }
                            r = given(1) ? a.reduce((acc, v, i) => rc(acc, v, i), toJS(a1))
                                                 : a.reduce((acc, v, i) => rc(acc, v, i)); break; }
      case "forEach":     arr().forEach((v, i) => cbv(a0, v, i)); r = undefined; break;
      case "find":        r = arr().find((v, i) => !!cbv(a0, v, i)); break;
      case "findIndex":   r = arr().findIndex((v, i) => !!cbv(a0, v, i)); break;
      case "some":        r = arr().some((v, i) => !!cbv(a0, v, i)); break;
      case "every":       r = arr().every((v, i) => !!cbv(a0, v, i)); break;
      case "sort":        return sortArrBits(recv, a0, false);   // 稳定归并自实现（勿交宿主 sort，见 sortArrBits）
      case "splice":      { const a = arr(); const del = a.splice(toJS(a0), given(1) ? toJS(a1) : a.length, ...[a2, a3].filter((x, i) => given(i + 2)).map(toJS).concat(ex || [])); arrSetInPlace(recv, a); r = del; break; }
      case "flat":         r = arr().flat(toJS(a0) === undefined ? 1 : toJS(a0)); break;
      case "flatMap":      r = arr().flatMap((v, i) => cbv(a0, v, i)); break;   // cbv 已返回 JS 值，勿再 toJS
      case "reduceRight$i": { const a = arr().slice();   // 同上（显式 undefined 初值）
                            const rc = (acc, v, i) => toJS(closureCall(a0, bitsOf(acc), bitsOf(v), box(i)));
                            r = a.reduceRight((acc, v, i) => rc(acc, v, i), toJS(a1)); break; }
      case "reduceRight":  { const a2 = arr();
                             const rc2 = (acc, v, i) => toJS(closureCall(a0, bitsOf(acc), bitsOf(v), box(i)));
                             r = given(1) ? a2.reduceRight((acc, v, i) => rc2(acc, v, i), toJS(a1))
                                                         : a2.reduceRight((acc, v, i) => rc2(acc, v, i)); break; }
      case "at":           { const a2 = arr(); const i = toIntOrInf(toJS(a0)); r = a2[i < 0 ? a2.length + i : i]; break; }
      case "toReversed":   { const src = arr(); const out = new Array(src.length); for (let i = 0; i < src.length; i++) out[i] = src[src.length - 1 - i]; r = out; break; }
      // toSpliced/with：start/index 先 ToIntegerOrInfinity 再按负索引加 length，且结果索引必须落在
      // [0,length]（with 为 [0,length)），否则 RangeError。此前不校验：越界静默成 no-op 或夹到端点；
      // 缺索引 toJS(undefined)=undefined 落 NaN → slice 得空数组。
      case "toSpliced":   { const src = arr(); const stRaw = toIntOrInf(toJS(a0));   // 原数组不变（返回新数组）
                            const st2 = stRaw < 0 ? Math.max(src.length + stRaw, 0) : Math.min(stRaw, src.length);
                            const items = [a2, a3].filter((x, i) => given(i + 2)).map(toJS).concat(ex || []);
                            // 规范：start 未传 → skipCount 视为 0；start 已传而 skipCount 未传 → 删到末尾。
                            const del = !given(0) ? 0 : given(1) ? Math.max(toIntOrInf(toJS(a1)), 0) : src.length - st2;
                            const dsrc = new Array(src.length); for (let i = 0; i < src.length; i++) dsrc[i] = src[i];
                            r = dsrc.slice(); r.splice(st2, del, ...items); break; }
      case "with":         { const wSrc = arr(); const iRaw = toIntOrInf(toJS(a0));
                            const wi = iRaw < 0 ? wSrc.length + iRaw : iRaw;
                            if (!(wi >= 0 && wi < wSrc.length)) throw new RangeError("Invalid index : " + iRaw);
                            const out = new Array(wSrc.length); for (let i = 0; i < wSrc.length; i++) out[i] = wSrc[i];
                            out[wi] = toJS(a1); r = out; break; }
      case "entries":      return liveIter(recv, "entries");   // 惰性读内存：迭代期间的 push/length 变化可见（JS 迭代活数组）
      case "keys":         return liveIter(recv, "keys");
      case "values":       return liveIter(recv, "values");
      case "copyWithin":   { const a3 = arr(); a3.copyWithin(toJS(a0), a1 === undefined ? 0 : toJS(a1), a2 === undefined ? a3.length : toJS(a2)); arrSetInPlace(recv, a3); return recv; }
      case "toString":     r = arr().map(x => x === undefined || x === null ? "" : String(x)).join(","); break;
      case "toSorted":     return sortArrBits(recv, a0, true);   // 同上；原数组不动
      case "fill":        { const a = arr(); const st = given(1) ? toJS(a1) : 0, en = given(2) ? toJS(a2) : a.length; a.fill(toJS(a0), st, en); arrSetInPlace(recv, a); return recv; }
      default: throw new Error("method_call: 数组无方法 " + name);
    }
    return ret(r);
  };
  const doStrMethod = (recv, mid, a0, a1, a2, a3, argc) => {
    const slots = [a0, a1, a2, a3];
    const given = (i) => argc >= 0 ? i < argc : givenSlot(slots[i]);   // 显式 undefined/null 算已传
    const extra = () => slots.filter((x, i) => given(i)).map(toJS);
    const s = toJS(recv);
    const arg = (x) => toJS(x);
    const name = strings[mid];
    let r;
    switch (name) {
      case "charAt":       r = s.charAt(arg(a0)); break;
      case "toString":     r = s; break;
      case "valueOf":      r = s; break;
      case "trimLeft":     r = s.trimStart(); break;
      case "trimRight":    r = s.trimEnd(); break;
      case "charCodeAt":   r = s.charCodeAt(arg(a0)); break;
      case "indexOf":      r = s.indexOf(String(arg(a0)), a1 === undefined ? undefined : arg(a1)); break;
      case "lastIndexOf":  r = s.lastIndexOf(String(arg(a0)), a1 === undefined ? undefined : arg(a1)); break;
      case "slice":        r = s.slice(arg(a0), a1 === undefined ? undefined : arg(a1)); break;
      case "substring":    r = s.substring(arg(a0), a1 === undefined ? undefined : arg(a1)); break;
      case "substr":       r = s.substr(arg(a0), a1 === undefined ? undefined : arg(a1)); break;
      case "toUpperCase":  r = s.toUpperCase(); break;
      case "toLowerCase":  r = s.toLowerCase(); break;
      case "toLocaleUpperCase": r = s.toLocaleUpperCase(); break;
      case "toLocaleLowerCase": r = s.toLocaleLowerCase(); break;
      case "localeCompare": r = s.localeCompare(String(arg(a0))); break;
      case "normalize":    r = s.normalize(arg(a0) === undefined ? "NFC" : String(arg(a0))); break;
      case "replaceAll":   { const pat = toJS(a0); const rep2 = toJS(a1);
                             r = s.replaceAll(pat instanceof RegExp ? pat : String(pat), typeof rep2 === "function" ? wrapCb(rep2) : String(rep2)); break; }
      case "search":       r = s.search(toJS(a0)); break;
      case "match":        { const x = s.match(toJS(a0)); r = x === null ? null : x; break; }
      case "trim":         r = s.trim(); break;
      case "trimStart":    r = s.trimStart(); break;
      case "trimEnd":      r = s.trimEnd(); break;
      case "repeat":       r = s.repeat(arg(a0)); break;
      case "startsWith":   r = given(1) ? s.startsWith(String(arg(a0)), Number(arg(a1))) : s.startsWith(String(arg(a0))); break;   // 第 2 实参 = fromIndex
      case "endsWith":     r = given(1) ? s.endsWith(String(arg(a0)), Number(arg(a1))) : s.endsWith(String(arg(a0))); break;   // 第 2 实参 = endPosition
      case "includes":     r = given(1) ? s.includes(String(arg(a0)), Number(arg(a1))) : s.includes(String(arg(a0))); break;   // 第 2 实参 = fromIndex（与数组 includes 一致）
      case "padStart":     r = s.padStart(arg(a0), arg(a1)); break;
      case "padEnd":       r = s.padEnd(arg(a0), arg(a1)); break;
      case "replace":      { const pat = toJS(a0);   // 正则模式原样传（String() 会毁掉 RegExp / 回调函数）
                             const rep2 = toJS(a1);
                             r = s.replace(pat instanceof RegExp ? pat : String(pat), typeof rep2 === "function" ? wrapCb(rep2) : String(rep2)); break; }
      case "split":        { const sep = toJS(a0);
                             const lim = given(1) ? toJS(a1) : undefined;
                             r = s.split(sep instanceof RegExp ? sep : String(sep), lim); break; }
      case "concat":       r = s.concat(...extra().map(String)); break;
      case "at":           { const i = toIntOrInf(arg(a0)); r = s[i < 0 ? s.length + i : i]; break; }
      case "codePointAt":  r = s.codePointAt(arg(a0)); break;
      case "matchAll":     r = s.matchAll(toJS(a0)); break;   // 规范返回迭代器（不是数组）：保留 next()/done/value 协议
      default: throw new Error("未知字符串方法: " + name);
    }
    // 字符串 → 写回 wasm 堆（[len][utf8]），返回 0x7FFA 句柄（与热路径内存布局一致）；
    // 数字（charCodeAt/indexOf/lastIndexOf）→ box；数组（split）→ wasm 原生数组（0x7FFB，
    // 使 .length/索引/push/pop 在 wasm 侧可用）；其它 → JS 句柄。
    if (typeof r === "string") return strWriteback(r);
    if (typeof r === "number") return box(r);
    if (typeof r === "boolean") return boxBool(r);   // startsWith/endsWith/includes 等 → 真布尔 tag
    if (Array.isArray(r)) return arrWriteback(r);
    return tagHandle(r);
  };
  // 写保护（Object.freeze/seal/preventExtensions）：strict 语义抛 TypeError（经 __err 转入 wasm catch）
  const protGuard = (off, name) => {
    syncProt();
    const st = hostPropState(off, name, false);
    if (st && st.exists) {
      if (st.isAcc) return false;
      if (!st.w) { throwValue(new TypeError("Cannot assign to read only property '" + name + "' of object")); return true; }
      return false;
    }
    if (frozen.has(off) || sealed.has(off) || nonExt.has(off)) {
      throwValue(new TypeError("Cannot add property " + name + ", object is not extensible"));
      return true;
    }
    return false;
  };
  // seal/freeze：把对象**既有**属性的 configurable/writable 写入标志表（描述符报告与写保护一致）
  const markAllProps = (off, w, c, inst) => {
    syncPropFlags();
    const size = mem ? new DataView(mem.buffer).getInt32(off + 4, true) : 0;
    for (const [name, idx] of fieldEntries) {
      if (idx + 8 > size) continue;
      const cur = propFlags.get(off + "|" + name) || {};
      propFlags.set(off + "|" + name, { w: w === undefined ? cur.w : w, c: c === undefined ? cur.c : c });
    }
    syncExtras();
    for (const [k] of extras) {
      const bar = k.indexOf("|");
      if (Number(k.slice(0, bar)) !== off) continue;
      const cur = propFlags.get(k) || {};
      propFlags.set(k, { w: w === undefined ? cur.w : w, c: c === undefined ? cur.c : c });
    }
    syncDynAcc();
    for (const k of dynAcc.keys()) {
      const bar = k.indexOf("|");
      if (Number(k.slice(0, bar)) !== off) continue;
      const cur = propFlags.get(k) || {};
      propFlags.set(k, { w: w === undefined ? cur.w : w, c: c === undefined ? cur.c : c });
    }
    if (inst && errStackIsInst(off, true)) {
      const st0 = errStackGetState(off);
      if (st0) {
        if (w === false) st0.configurable = false;
        if (c !== undefined) st0.configurable = !!c;
      }
    }
  };
  const setIndexImpl = (o, k, v) => {
      const u = BigInt.asUintN(64, o), hi = u >> 48n, off = Number(u & MASK32);
      if (hi === 0x7ffbn) {                            // wasm 数组 + 数字形态字符串键 → 按索引写（JS：a["0"] ≡ a[0]）
        const kk = toJS(k);
        if (typeof kk === "string" && /^\d+$/.test(kk)) {
          const a2 = arrRead(o), i2 = Number(kk);
          while (a2.length <= i2) a2.push(undefined);
          a2[i2] = toJS(v);
          arrSetInPlace(o, a2);
          return;
        }
        if (typeof kk === "string") {                  // 自定义字符串键（非索引）→ arrMeta 旁表（与既有读取路径一致）+ 插入序表（Object.keys/for-in）
          if (protGuard(off, kk)) return;
          syncArrMeta(); { let am = arrMeta.get(off); if (!am) { am = {}; arrMeta.set(off, am); } am[kk] = toJS(v); }
          syncOrder(); { let l = orderMap.get(off); if (!l) { l = []; orderMap.set(off, l); } if (l.indexOf(kk) < 0) l.push(kk); }
          return;
        }
      }
      if (hi === TAG_HI || hi === INST_HI) {
        if (off < 8) { handles[off] = toJS(v); return; }
        { const kk = toJS(k); if (typeof kk === "symbol") {
          const st = symPropState(off, kk, hi === INST_HI);
          if (st.exists) {
            if (st.isAcc) {
              if (st.s === undefined) { throwValue(new TypeError("Cannot set property " + String(kk) + " of object which has only a getter")); return; }
              const us = BigInt.asUintN(64, st.s);
              if (us >> 48n === CLO_HI) closureCall(st.s, v, TAG, TAG, TAG, undefined, o); else handles[idxOf(st.s)].call(toJS(o), toJS(v));
              return;
            }
            if (!st.w) { throwValue(new TypeError("Cannot assign to read only property " + String(kk) + " of object")); return; }
            symBucket(off).set(kk, { kind: "data", v, w: st.rec.w, e: st.rec.e, c: st.rec.c });
            return;
          }
          if (frozen.has(off) || sealed.has(off) || nonExt.has(off)) { throwValue(new TypeError("Cannot add property " + String(kk) + ", object is not extensible")); return; }
          symBucket(off).set(kk, { kind: "data", v, w: true, e: true, c: true });
          return;
        } }
        const name = String(toJS(k));
        { syncDynAcc(); const acc = dynAcc.get(off + "|" + name);            // 运行时 setter（o[k] = v）
          if (acc) { if (acc.s === undefined) { throwValue(new TypeError("Cannot set property " + name + " of object which has only a getter")); return; }
            const us = BigInt.asUintN(64, acc.s);
            if (us >> 48n === CLO_HI) closureCall(acc.s, v, TAG, TAG, TAG, undefined, o); else handles[idxOf(acc.s)].call(toJS(o), toJS(v));
            return; } }
        if (name === "stack" && errStackActive(off, hi === INST_HI)) { errStackSetTagged(off, v, hi === INST_HI); return; }
        if (protGuard(off, name)) return;
        const e = fieldEntries.find(([n]) => n === name);
        if (!e || !mem) { syncExtras(); extras.set(off + "|" + name, v); return; }   // 运行期新增字段
        new DataView(mem.buffer).setBigInt64(off + e[1], v, true);
        return;
      }
      if (hi === HOST_HI) {
        const cid0 = clsOf(o);
        if (cid0 >= 0) {
          const kv = toJS(k), nm = clsNameOfKey(kv);
          if (nm === null) { throwValue(new TypeError("Cannot set symbol property on class value")); return; }
          clsSet(cid0, nm, v, true); return;
        }
        handles[off][toJS(k)] = toJS(v); return;
      }
      toJS(o)[toJS(k)] = toJS(v);
  };
  // 内建错误族父类名（沿 classMeta.parent 找最近的 builtinParent）；用于 e.name/e.message 原型继承回落
  const errBuiltinName = (clsId) => {
    let c = classMeta && classMeta[clsId];
    while (c) {
      if (c.builtinParent && /^(Error|TypeError|RangeError|SyntaxError|ReferenceError|EvalError|URIError)$/.test(c.builtinParent)) return c.builtinParent;
      c = c.parent != null ? classMeta[c.parent] : null;
    }
    return null;
  };
  // Error 族实例自有 stack 访问器：隐式存在（首次读取按当前 name/message 合成并缓存），赋值仅改访问器值，
  // delete 后置 null 墓碑；再赋值走普通可枚举数据属性路径。
  const errStackIsInst = (off, inst) => {
    if (!inst || !mem || !classMeta) return false;
    const dv = new DataView(mem.buffer);
    if (off < 8 || off + 4 > mem.buffer.byteLength) return false;
    return !!errBuiltinName(dv.getInt32(off, true));
  };
  const errStackRaw = (off, nm) => {
    const dv = mem ? new DataView(mem.buffer) : null;
    if (!dv) return undefined;
    const e2 = fieldEntries.find(([n]) => n === nm);
    if (e2 && dv.getInt32(off + 4, true) >= e2[1] + 8) {
      const raw = dv.getBigInt64(off + e2[1], true);
      if (BigInt.asUintN(64, raw) !== TAG) return toJS(raw);
    }
    syncExtras();
    if (extras.has(off + "|" + nm)) return toJS(extras.get(off + "|" + nm));
    return undefined;
  };
  const errStackComputed = (off) => {
    const dv = mem ? new DataView(mem.buffer) : null;
    let nm = errStackRaw(off, "name");
    if (nm === undefined) nm = errBuiltinName(dv ? dv.getInt32(off, true) : -1) || "Error";
    const msg = errStackRaw(off, "message");
    return (msg === undefined || msg === "") ? String(nm) : String(nm) + ": " + String(msg);
  };
  const errStackActive = (off, inst) => {
    if (!errStackIsInst(off, inst)) return false;
    syncErrStack();
    if (errStackState.get(off) === null) return false;
    syncDynAcc();
    return !dynAcc.has(off + "|stack");
  };
  const errStackGetState = (off) => {
    syncErrStack();
    let st = errStackState.get(off);
    if (st === null) return null;
    if (st === undefined) { st = { hasValue: false, value: TAG, enumerable: false, configurable: true }; errStackState.set(off, st); }
    return st;
  };
  const errStackGetTagged = (off, inst) => {
    if (!errStackActive(off, inst)) return TAG;
    const st = errStackGetState(off);
    if (!st.hasValue) { st.value = ret(errStackComputed(off)); st.hasValue = true; }
    return st.value;
  };
  const errStackSetTagged = (off, val, inst) => {
    if (!errStackActive(off, inst)) return false;
    const st = errStackGetState(off);
    st.value = val; st.hasValue = true;
    return true;
  };
  const errStackSetAttrs = (off, desc) => {
    const st = errStackGetState(off);
    if (!st) return;
    if ("enumerable" in desc) st.enumerable = !!desc.enumerable;
    if ("configurable" in desc) st.configurable = !!desc.configurable;
  };
  const errStackRemove = (off, inst) => {
    if (!errStackIsInst(off, inst)) return false;
    syncErrStack(); errStackState.set(off, null);
    syncOrder();
    let l = orderMap.get(off); if (!l) { l = []; orderMap.set(off, l); }
    const ix = l.indexOf("stack"); if (ix >= 0) l.splice(ix, 1);
    const dv = mem ? new DataView(mem.buffer) : null;
    if (dv) for (const [n, idx] of fieldEntries) {
      if (typeof n !== "string" || n === "stack" || n.charCodeAt(0) === 35) continue;
      if (idx >= dv.getInt32(off + 4, true) || l.indexOf(n) >= 0) continue;
      if (BigInt.asUintN(64, dv.getBigInt64(off + idx, true)) !== TAG) l.push(n);
    }
    return true;
  };
  const hostPropState = (off0, key, inst) => {
    syncOrder(); syncExtras(); syncNonEnum(bumpRef ? Number(bumpRef.value) : -1); syncPropFlags(); syncDynAcc(); syncProt(); syncErrStack();
    if (typeof key !== "string") return null;
    const k = key, tagKey = off0 + "|" + k;
    if (k === "stack" && errStackActive(off0, inst)) {
      const st = errStackGetState(off0);
      return { exists: true, isAcc: true, stack: true, g: undefined, s: undefined, w: false, e: !!st.enumerable, c: !!st.configurable, value: undefined, tagKey, key: k };
    }
    const acc = dynAcc.get(tagKey);
    if (acc) {
      const fl = propFlags.get(tagKey) || {};
      const c = !(frozen.has(off0) || sealed.has(off0)) && fl.c !== false;
      return { exists: true, isAcc: true, g: acc.g, s: acc.s, w: false, e: !nonEnum.has(tagKey), c, value: undefined, tagKey, key: k };
    }
    const e2 = fieldEntries.find(([n]) => n === k);
    let exists = false, value = undefined;
    if (e2 && mem && new DataView(mem.buffer).getInt32(off0 + 4, true) >= e2[1] + 8) {
      const raw = BigInt.asUintN(64, new DataView(mem.buffer).getBigInt64(off0 + e2[1], true));
      if (raw !== TAG) { exists = true; value = toJS(raw); }
    }
    if (!exists && extras.has(tagKey)) { exists = true; value = toJS(extras.get(tagKey)); }
    if (!exists) {
      const ord = orderMap.get(off0);
      if ((ord && ord.indexOf(k) >= 0) || nonEnum.has(tagKey)) { exists = true; value = undefined; }
    }
    if (!exists) return { exists: false, isAcc: false, w: true, e: true, c: true, value: undefined, tagKey, key: k };
    const fl = propFlags.get(tagKey) || {};
    return { exists: true, isAcc: false, w: !frozen.has(off0) && fl.w !== false, e: !nonEnum.has(tagKey), c: !(frozen.has(off0) || sealed.has(off0)) && fl.c !== false, value, tagKey, key: k };
  };
  const pojoOwnStringKeys = (off0, inst) => {
    syncExtras(); syncNonEnum(bumpRef ? Number(bumpRef.value) : -1); syncOrder();
    const ord0 = orderMap.get(off0) || [];
    const dv2 = mem ? new DataView(mem.buffer) : null;
    const size2 = dv2 ? dv2.getInt32(off0 + 4, true) : 0;
    const out2 = [];
    if (errStackActive(off0, inst)) out2.push("stack");
    for (const [n, idx] of fieldEntries) {
      if (idx >= size2) continue;
      if (typeof n === "string" && n.charCodeAt(0) === 35) continue;
      if (BigInt.asUintN(64, dv2.getBigInt64(off0 + idx, true)) !== TAG || ord0.indexOf(n) >= 0 || nonEnum.has(off0 + "|" + n)) out2.push(n);
    }
    for (const [k] of extras) { const bar = k.indexOf("|"); if (Number(k.slice(0, bar)) === off0) out2.push(k.slice(bar + 1)); }
    { syncDynAcc(); for (const k of dynAcc.keys()) { const bar = k.indexOf("|"); if (Number(k.slice(0, bar)) === off0 && out2.indexOf(k.slice(bar + 1)) < 0) out2.push(k.slice(bar + 1)); } }
    if (errStackIsInst(off0, inst) && !errStackActive(off0, inst)) { syncOrder(); const oo = orderMap.get(off0); const si = out2.indexOf("stack"); if (si >= 0 && oo && oo.indexOf("stack") > 0) { out2.splice(si, 1); out2.push("stack"); } }
    const isIx = (k2) => /^(0|[1-9]\d*)$/.test(k2) && Number(k2) < 4294967295;
    const nums2 = out2.filter(isIx).sort((x2, y2) => Number(x2) - Number(y2));
    return nums2.concat(out2.filter(k2 => !isIx(k2)));
  };
  const pojoIsSealedOrFrozen = (off0, inst, frozenCheck) => {
    if (!(frozen.has(off0) || sealed.has(off0) || nonExt.has(off0))) return false;
    for (const nm of pojoOwnStringKeys(off0, inst)) {
      const st = hostPropState(off0, nm, inst);
      if (!st || !st.exists) continue;
      if (st.c) return false;
      if (frozenCheck && !st.isAcc && st.w) return false;
    }
    syncSym();
    const mSym = symProps.get(off0);
    if (mSym) for (const sy of mSym.keys()) {
      const st = symPropState(off0, sy, inst);
      if (!st.exists) continue;
      if (st.c) return false;
      if (frozenCheck && !st.isAcc && st.w) return false;
    }
    return true;
  };
  const descThrows = (msg) => { throwValue(new TypeError(msg)); };
  let validatePropDesc;
  const applyValueDesc = (off0, key, desc, inst) => {
    const hasV = "value" in desc, hasW = "writable" in desc, hasE = "enumerable" in desc, hasC = "configurable" in desc;
    if (typeof key === "symbol") {
      const cur = symPropState(off0, key, inst);
      const w = hasW ? !!desc.writable : (cur.exists && !cur.isAcc ? cur.w : false);
      const c = hasC ? !!desc.configurable : (cur.exists ? cur.c : false);
      const e = hasE ? !!desc.enumerable : (cur.exists ? cur.e : false);
      const v = hasV ? bitsOf(desc.value) : (cur.exists && !cur.isAcc ? cur.rec.v : TAG);
      symBucket(off0).set(key, { kind: "data", v, w, e, c });
      return;
    }
    const k = String(key);
    const cur0 = typeof k === "string" ? hostPropState(off0, k, inst) : null;
    if (cur0 && cur0.stack && !hasV && !hasW) { errStackSetAttrs(off0, desc); return; }
    if (cur0 && cur0.stack) { syncErrStack(); errStackState.set(off0, null); }
    syncOrder(); syncExtras(); syncNonEnum(bumpRef ? Number(bumpRef.value) : -1); syncPropFlags(); syncDynAcc();
    const tagKey = off0 + "|" + k;
    const e2 = typeof k === "string" ? fieldEntries.find(([n]) => n === k) : null;
    const inSlot = !!(e2 && mem && new DataView(mem.buffer).getInt32(off0 + 4, true) >= e2[1] + 8);
    const exists = cur0 ? cur0.exists : false;
    const wasAcc = cur0 ? cur0.isAcc : false;
    const w = hasW ? !!desc.writable : (exists && !wasAcc ? cur0.w : false);
    const c = hasC ? !!desc.configurable : (exists ? cur0.c : false);
    const e = hasE ? !!desc.enumerable : (exists ? cur0.e : false);
    if (typeof k === "string") {
      let l = orderMap.get(off0); if (!l) { l = []; orderMap.set(off0, l); }
      if (!(cur0 && cur0.stack && l.indexOf(k) >= 0)) {
        if (cur0 && cur0.stack) { if (l.indexOf(k) < 0) l.unshift(k); }
        else if (l.indexOf(k) < 0) l.push(k);
      }
    }
    dynAcc.delete(tagKey);
    if (hasV) {
      const val = bitsOf(desc.value);
      if (inSlot) new DataView(mem.buffer).setBigInt64(off0 + e2[1], val, true);
      else extras.set(tagKey, val);
    } else if (!exists || wasAcc) {
      if (inSlot) new DataView(mem.buffer).setBigInt64(off0 + e2[1], TAG, true);
      else extras.set(tagKey, TAG);
    }
    if (e) nonEnum.delete(tagKey); else nonEnum.set(tagKey, true);
    propFlags.set(tagKey, { w, c });
  };
  // 访问器描述符：缺省属性按规范保留既有值；定义访问器时清掉同名数据槽/extra（访问器独占该属性）
  const normAccFn = (fn) => {
    if (fn === undefined) return undefined;
    if (typeof fn === "function") return fn.__qzClo !== undefined ? fn.__qzClo : bitsOf(fn);
    return bitsOf(fn);
  };
  const sameDescValue = (a, b) => {
    if (typeof a === "number" && typeof b === "number") return Object.is(a, b);
    if (a === b) return true;
    if (a === null || b === null || a === undefined || b === undefined) return a === b;
    return false;
  };
  validatePropDesc = (off0, key, desc, inst) => {
    if (desc === null || typeof desc !== "object") { descThrows("Property description must be an object"); return false; }
    const hasG = "get" in desc, hasS = "set" in desc, hasV = "value" in desc, hasW = "writable" in desc, hasE = "enumerable" in desc, hasC = "configurable" in desc;
    if ((hasG || hasS) && (hasV || hasW)) { descThrows("Invalid property descriptor. Cannot both specify accessors and a value or writable attribute"); return false; }
    if (hasG && desc.get !== undefined && typeof desc.get !== "function") { descThrows("Getter must be a function"); return false; }
    if (hasS && desc.set !== undefined && typeof desc.set !== "function") { descThrows("Setter must be a function"); return false; }
    if (typeof key !== "string" && typeof key !== "symbol") return true;
    const cur = typeof key === "symbol" ? symPropState(off0, key, inst) : hostPropState(off0, key, inst);
    if (!cur.exists) return !(frozen.has(off0) || sealed.has(off0) || nonExt.has(off0));
    if (cur.c) return true;
    if (hasC && !!desc.configurable) return false;
    if (hasE && !!desc.enumerable !== cur.e) return false;
    const descAcc = hasG || hasS, descData = hasV || hasW;
    if (descAcc && !cur.isAcc) return false;
    if (descData && cur.isAcc) return false;
    if (cur.isAcc) {
      if (hasG) {
        const ng = normAccFn(desc.get);
        if (cur.stack ? desc.get !== undefined : ng !== cur.g) return false;
      }
      if (hasS) {
        const ns = normAccFn(desc.set);
        if (cur.stack ? desc.set !== undefined : ns !== cur.s) return false;
      }
    } else if (!cur.w) {
      if (hasW && !!desc.writable) return false;
      if (hasV && !sameDescValue(desc.value, cur.value)) return false;
    }
    return true;
  };
  const accHandleFn = (h) => {
    if (h === undefined) return undefined;
    const u = BigInt.asUintN(64, h);
    if ((u >> 48n) === CLO_HI) return cloWrap(h);
    if ((u >> 48n) === TAG_HI || (u >> 48n) === HOST_HI) return handles[idxOf(h)];
    return undefined;
  };
  const applyAccessorDesc = (off0, key, desc, inst) => {
    if (typeof key === "symbol") {
      const cur = symPropState(off0, key, inst);
      const en = "enumerable" in desc ? !!desc.enumerable : (cur.exists ? cur.e : false);
      const cf = "configurable" in desc ? !!desc.configurable : (cur.exists ? cur.c : false);
      const g = "get" in desc ? normAccFn(desc.get) : (cur.exists && cur.isAcc ? cur.g : undefined);
      const st = "set" in desc ? normAccFn(desc.set) : (cur.exists && cur.isAcc ? cur.s : undefined);
      symBucket(off0).set(key, { kind: "acc", g, s: st, e: en, c: cf });
      return;
    }
    if (typeof key === "string" && key === "stack" && errStackIsInst(off0, inst)) {
      const stPrev = errStackGetState(off0);
      if (stPrev) {
        if (!stPrev.enumerable) nonEnum.set(off0 + "|stack", true);
        propFlags.set(off0 + "|stack", { w: true, c: !!stPrev.configurable });
      }
      syncErrStack(); errStackState.set(off0, null);
    }
    syncOrder(); syncExtras(); syncNonEnum(bumpRef ? Number(bumpRef.value) : -1); syncPropFlags(); syncDynAcc();
    const k = typeof key === "symbol" ? key : String(key);
    const tagKey = off0 + "|" + k;
    const e2 = typeof k === "string" ? fieldEntries.find(([n]) => n === k) : null;
    const inSlot = !!(e2 && mem && new DataView(mem.buffer).getInt32(off0 + 4, true) >= e2[1] + 8);
    const rawSlot = inSlot ? BigInt.asUintN(64, new DataView(mem.buffer).getBigInt64(off0 + e2[1], true)) : TAG;
    const ord = orderMap.get(off0);
    const prevAcc = dynAcc.get(tagKey);
    const explicit = !!(ord && ord.indexOf(k) >= 0) || nonEnum.has(tagKey);
    const exists = !!prevAcc || (inSlot && rawSlot !== TAG) || explicit || extras.has(tagKey);
    const prev = propFlags.get(tagKey);
    const en = "enumerable" in desc ? !!desc.enumerable : (exists ? !nonEnum.has(tagKey) : false);
    const cf = "configurable" in desc ? !!desc.configurable : (exists ? (prev ? prev.c !== false : true) : false);
    const g = "get" in desc ? normAccFn(desc.get) : (prevAcc ? prevAcc.g : undefined);
    const st = "set" in desc ? normAccFn(desc.set) : (prevAcc ? prevAcc.s : undefined);
    if (typeof k === "string") { let l = orderMap.get(off0); if (!l) { l = []; orderMap.set(off0, l); } if (l.indexOf(k) < 0) l.push(k); }
    if (inSlot) new DataView(mem.buffer).setBigInt64(off0 + e2[1], TAG, true);
    extras.delete(tagKey);
    if (en) nonEnum.delete(tagKey); else nonEnum.set(tagKey, true);
    propFlags.set(tagKey, { w: true, c: cf });
    dynAcc.set(tagKey, { g, s: st });
  };
  const deleteMemProp = (off0, name, inst, soft) => {
    const cur = hostPropState(off0, name, inst);
    if (cur && cur.exists && !cur.c) {
      if (!soft) throwValue(new TypeError("Cannot delete property '" + name + "' of object"));
      return false;
    }
    if (!cur || !cur.exists) return true;
    if (name === "stack") errStackRemove(off0, inst);
    syncExtras(); syncDynAcc(); syncNonEnum(bumpRef ? Number(bumpRef.value) : -1); syncPropFlags();
    const tagKey = off0 + "|" + name;
    dynAcc.delete(tagKey); nonEnum.delete(tagKey); propFlags.delete(tagKey);
    const e2 = fieldEntries.find(([n]) => n === name);
    if (e2 && mem && new DataView(mem.buffer).getInt32(off0 + 4, true) >= e2[1] + 8) new DataView(mem.buffer).setBigInt64(off0 + e2[1], TAG, true);
    else extras.delete(tagKey);
    return true;
  };
  const applyGenericDesc = (off0, key, desc, inst) => {
    if (typeof key === "symbol") {
      const cur = symPropState(off0, key, inst);
      if (cur.exists && cur.isAcc) applyAccessorDesc(off0, key, desc, inst);
      else applyValueDesc(off0, key, desc, inst);
      return;
    }
    syncDynAcc();
    if (dynAcc.has(off0 + "|" + key)) applyAccessorDesc(off0, key, desc, inst);
    else applyValueDesc(off0, key, desc, inst);
  };
  // ── Reflect 属性语义（POJO/实例/宿主/类原型） ──────────────────────────
  const SYM_META_NAMES = ["iterator", "asyncIterator", "toPrimitive", "toStringTag", "hasInstance",
    "isConcatSpreadable", "species", "match", "replace", "search", "split", "matchAll", "unscopables"];
  const symMetaName = (key) => {
    if (typeof key !== "symbol" || !globalThis.Symbol) return null;
    for (const nm of SYM_META_NAMES) if (globalThis.Symbol[nm] === key) return "@@" + nm;
    return null;
  };
  function mkInstMethod(m2) { return function (...args) {   // 提取的类方法：类体恒 strict——this 即调用点 thisArg，undefined/null **不**回填原实例（否则 c.m.call(null) 静默读旧接收者，V8 会抛 TypeError）
    const selfH = this === undefined ? TAG : this === null ? (TAG | 1n) : bitsOf(this);
    const a2 = args.filter(x => x !== undefined && x !== null).map(bitsOf);
    while (a2.length < 4) a2.push(TAG);
    const ovf1 = a2.length > 4 ? arrWriteback(a2.slice(3).map(toJS)) : TAG;   // >4 实参：溢出数组（ovf[0] = 实参 3，与 callee 的 ovf[i-3] 约定一致；此前恒传 TAG → 第 4+ 实参静默丢失）
    if (m2.rest && m2.n - 1 < 4) a2[m2.n - 1] = arrWriteback(args.slice(m2.n - 1));   // rest 尾形参：槽须收到「从该位起的实参数组」（此前收单个标量 → xs.length=undefined）
    if (m2.usesArgs && exportsRef.qzs_setargs) exportsRef.qzs_setargs(arrWriteback(args));   // 被调方法体用 arguments：写 __args 全量实参（含 undefined→TAG）
    return toJS(exportsRef[m2.name](selfH, ...a2.slice(0, 4), ovf1));
  }; }
  const callAccGetter = (g, recv) => {
    if (g === undefined) return TAG;
    const ug = BigInt.asUintN(64, g);
    if (ug >> 48n === CLO_HI) return closureCall(g, TAG, TAG, TAG, TAG, undefined, recv);
    return ret(handles[idxOf(g)].call(toJS(recv)));
  };
  const callAccSetter = (s, recv, val) => {
    if (s === undefined) return false;
    const us = BigInt.asUintN(64, s);
    if (us >> 48n === CLO_HI) closureCall(s, val, TAG, TAG, TAG, undefined, recv);
    else handles[idxOf(s)].call(toJS(recv), toJS(val));
    return true;
  };
  const defineDataOnReceiver = (recvH, key, val) => {
    const ur = BigInt.asUintN(64, recvH), hi = ur >> 48n, offR = Number(ur & MASK32);
    if ((hi === TAG_HI && offR >= 8) || hi === INST_HI) {
      const instR = hi === INST_HI;
      if (typeof key === "symbol") {
        const st = symPropState(offR, key, instR);
        if (st.exists) {
          if (st.isAcc || !st.w) return false;
          st.rec.v = val;
          return true;
        }
        syncProt();
        if (frozen.has(offR) || sealed.has(offR) || nonExt.has(offR)) return false;
        symBucket(offR).set(key, { kind: "data", v: val, w: true, e: true, c: true });
        return true;
      }
      const cur = hostPropState(offR, key, instR);
      if (cur && cur.exists) {
        if (cur.isAcc || !cur.w) return false;
        if (cur.stack) { errStackSetTagged(offR, val, instR); return true; }
        applyValueDesc(offR, key, { value: toJS(val) }, instR);
        return true;
      }
      syncProt();
      if (frozen.has(offR) || sealed.has(offR) || nonExt.has(offR)) return false;
      applyValueDesc(offR, key, { value: toJS(val), writable: true, enumerable: true, configurable: true }, instR);
      return true;
    }
    if (hi === HOST_HI) {
      const o = handles[offR];
      if (o === null || (typeof o !== "object" && typeof o !== "function")) return false;
      const d = Object.getOwnPropertyDescriptor(o, key);
      if (d) {
        if (("get" in d || "set" in d) || !d.writable) return false;
        return Reflect.defineProperty(o, key, { value: toJS(val) });
      }
      return Reflect.defineProperty(o, key, { value: toJS(val), writable: true, enumerable: true, configurable: true });
    }
    return false;
  };
  const reflectSetMem = (target, keyRaw, val, hasRecv, recvH) => {
    const ut = BigInt.asUintN(64, target), hi = ut >> 48n, off = Number(ut & MASK32);
    if (!((hi === TAG_HI && off >= 8) || hi === INST_HI)) return false;
    const inst = hi === INST_HI;
    const key = toJS(keyRaw);
    const rh = hasRecv ? recvH : target;
    if (typeof key === "symbol") {
      const st = symPropState(off, key, inst);
      if (st.exists) {
        if (st.isAcc) { if (st.s === undefined) return false; return callAccSetter(st.s, rh, val); }
        if (!st.w) return false;
        return defineDataOnReceiver(rh, key, val);
      }
      if (inst && classMeta && mem) {
        const sn = symMetaName(key);
        if (sn) {
          const clsId = new DataView(mem.buffer).getInt32(off, true);
          let c = classMeta[clsId];
          while (c) {
            const s = own(c.setters, sn), g = own(c.getters, sn), m = own(c.methods, sn);
            if (s || g) {
              if (s) {
                const fn = exportsRef && exportsRef[s.name];
                if (typeof fn !== "function") throw new Error("Reflect.set: 类 setter 导出缺失 " + s.name);
                if (s.usesArgs && exportsRef.qzs_setargs) exportsRef.qzs_setargs(arrWriteback([toJS(val)]));
                fn(rh, val, val, val, val);
                return true;
              }
              return false;
            }
            if (m) return defineDataOnReceiver(rh, key, val);
            c = chainNext(c);
          }
        }
      }
      return defineDataOnReceiver(rh, key, val);
    }
    const name = String(key);
    if (name === "__proto__") {
      const pd = Object.getOwnPropertyDescriptor(Object.prototype, "__proto__");
      if (pd && pd.set && !hostPropState(off, name, inst).exists) {
        pd.set.call(toJS(rh), toJS(val));
        return true;
      }
    }
    syncDynAcc();
    const acc = dynAcc.get(off + "|" + name);
    if (acc) {
      if (acc.s === undefined) return false;
      return callAccSetter(acc.s, rh, val);
    }
    const cur = hostPropState(off, name, inst);
    if (cur && cur.exists) {
      if (cur.isAcc) {
        if (cur.stack) {
          if (hasRecv && BigInt.asUintN(64, recvH) !== BigInt.asUintN(64, target)) return false;
          errStackSetTagged(off, val, inst);
          return true;
        }
        if (cur.g === undefined && cur.s === undefined) return false;
        if (cur.s === undefined) return false;
        return callAccSetter(cur.s, rh, val);
      }
      if (!cur.w) return false;
      return defineDataOnReceiver(rh, name, val);
    }
    if (inst && classMeta && mem) {
      const clsId = new DataView(mem.buffer).getInt32(off, true);
      let c = classMeta[clsId];
      while (c) {
        const s = own(c.setters, name), g = own(c.getters, name), m = own(c.methods, name);
        if (s || g) {
          if (s) {
            const fn = exportsRef && exportsRef[s.name];
            if (typeof fn !== "function") throw new Error("Reflect.set: 类 setter 导出缺失 " + s.name);
            if (s.usesArgs && exportsRef.qzs_setargs) exportsRef.qzs_setargs(arrWriteback([toJS(val)]));
            fn(rh, val, val, val, val);
            return true;
          }
          return false;
        }
        if (m) return defineDataOnReceiver(rh, name, val);
        c = chainNext(c);
      }
    }
    const pd = Object.getOwnPropertyDescriptor(Object.prototype, name);
    if (pd && ("get" in pd || "set" in pd)) {
      if (!pd.set) return false;
      pd.set.call(toJS(rh), toJS(val));
      return true;
    }
    if (pd && pd.writable === false) return false;
    return defineDataOnReceiver(rh, name, val);
  };
  const reflectDeleteMem = (target, keyRaw) => {
    const ut = BigInt.asUintN(64, target), hi = ut >> 48n, off = Number(ut & MASK32);
    if (!((hi === TAG_HI && off >= 8) || hi === INST_HI)) return true;
    const inst = hi === INST_HI;
    const key = toJS(keyRaw);
    if (typeof key === "symbol") {
      const st = symPropState(off, key, inst);
      if (!st.exists) return true;
      if (!st.c) return false;
      symBucket(off).delete(key);
      return true;
    }
    const name = String(key);
    const cur = hostPropState(off, name, inst);
    if (!cur || !cur.exists) return true;
    if (!cur.c) return false;
    if (!deleteMemProp(off, name, inst, true)) return false;
    if (name === "stack" && errStackIsInst(off, inst)) { syncErrStack(); errStackState.set(off, null); }
    syncOrder(); { const l = orderMap.get(off); if (l) { const ix = l.indexOf(name); if (ix >= 0) l.splice(ix, 1); } }
    return true;
  };
  const iterArray = (v, limit) => {             // 非数组可迭代 → wasm 数组；limit >= 0 时取够即关闭
    const x = toJS(v);
    if (x == null) throw new Error("for-of: 该值不可迭代");
    const itf = x[Symbol.iterator];
    if (typeof itf !== "function") throw new Error("for-of: 该值不可迭代");
    // 手写迭代协议：自定义迭代器（类 [Symbol.iterator] 返回 { next }）只保证 next 存在，Array.from 会因缺 Symbol.iterator 退化
    const out = [];
    const it = itf.call(x);
    let done = false;
    for (let guard = 0; guard < 1e7; guard++) {
      if (limit >= 0 && out.length >= limit) break;
      const r = it.next();
      if (!r || r.done) { done = true; break; }
      out.push(r.value);
    }
    if (!done && limit >= 0 && typeof it.return === "function") {
      try { it.return(); } catch (_) {}
    }
    return arrWriteback(out);
  };
  const api = {
    // POJO 分配：返回 wasm 内存偏移（裸 i32），字段由 wasm i64.store 写入（零跨界）
    alloc: (nbytes) => { const off = bump; bump += nbytes; return off; },
    bindMem,
    object_new: () => tagHandle({}),
    object_set: (o, k, v) => {
      const cid0 = clsOf(o);
      if (cid0 >= 0) { clsSet(cid0, strings[k], v, true); return; }
      handles[idxOf(o)][strings[k]] = toJS(v);
    },
    // 值经 ret（string→0x7FFA、array→0x7FFB、其它→0x7FFD）；**数组保持宿主句柄** → 元素读/写就地作用于真实
    // JS 数组（否则 wasm box 与宿主数组分离：h.c[0]=v 写入 box，JSON.stringify(h) 仍见旧值）。
    object_get: (o, k) => { const v = handles[idxOf(o)][strings[k]]; return Array.isArray(v) ? tagHandle(v) : ret(v); },
    string_new: (id) => tagHandle(strings[id]),
    string_concat: (a, b) => strWriteback(toJS(a) + toJS(b)),
    to_string: (v) => strWriteback(String(toJS(v))),           // ToString：对象走 string hint（toString 优先）
    is_nan_host: (v) => toJS(v) !== toJS(v) ? 1 : 0,   // JS "+" 语义（含 ToPrimitive(default)：对象优先 valueOf）
    iter_new: (o) => {
      const js = toJS(o);
      if (js == null) throw new Error("for-of: 不可迭代（null/undefined）");
      const it = typeof js[Symbol.iterator] === "function" ? js[Symbol.iterator]() : null;
      if (!it || typeof it.next !== "function") throw new Error("for-of: 目标不可迭代");
      return tagHandle({ it, val: undefined, done: false });
    },
    iter_pull: (h) => {
      const st = handles[idxOf(h)];
      const r = st.it.next();
      st.val = r.value; st.done = !!r.done;
      return st.done ? 1n : 0n;   // i64 flag（宿主返回 i64 必须 BigInt）
    },
    iter_val: (h) => ret(handles[idxOf(h)].val),
    iter_close: (h) => {
      if ((BigInt.asUintN(64, h) >> 48n) !== HOST_HI) return;
      const st = handles[idxOf(h)];
      if (!st || !st.it || st.done) return;   // 非 HOST（wasm 数组/字符串等）或迭代器已自然结束 → no-op（与 guest iter_close 一致）
      if (typeof st.it.return === "function") try { st.it.return(); } catch (_) {}
      st.done = true;
    },
    bigint_lit: (sid) => { handles.push(BigInt(strings[sid])); return (BIG_HI << 48n) | BigInt(handles.length - 1); },
    bigint_binop: (op, a, b) => {
      const x = handles[idxOf(a)], y = handles[idxOf(b)];
      const mk = (v) => { handles.push(v); return (BIG_HI << 48n) | BigInt(handles.length - 1); };
      switch (op) {
        case 0: return mk(x + y); case 1: return mk(x - y); case 2: return mk(x * y);
        case 3: return mk(x / y); case 4: return mk(x % y);
        case 5: return boxBool(x === y); case 6: return boxBool(x !== y);
        case 7: return boxBool(x < y); case 8: return boxBool(x <= y);
        case 9: return boxBool(x > y); case 10: return boxBool(x >= y);
        case 11: return mk(~x);                                   // ~a（b = dummy）
        case 12: return mk(x & y); case 13: return mk(x | y); case 14: return mk(x ^ y);
        case 15: return mk(x << y); case 16: return mk(x >> y);
        case 17: return mk(x ** y);                               // BigInt 幂（无 ± 溢出截断）
      }
      throw new Error("bigint_binop: 未知 op " + op);
    },
    iter_array: (v) => iterArray(v, -1),          // 非数组可迭代（Map/Set/迭代器等）→ wasm 数组（元素经 toJS/bitsOf）
    iter_array_n: (v, limit) => iterArray(v, limit), // 最多取 limit 个元素并按协议关闭未结束的迭代器
    // 值调用：闭包句柄 → closure_call；宿主函数句柄 → 直接调用
    call_value: (v, a0, a1, a2, a3, ovf, recv) => {
      const h = BigInt.asUintN(64, v) >> 48n;
      if (h === CLO_HI) return closureCall(v, a0, a1, a2, a3, ovf, recv);
      if (h === HOST_HI) {
        const f = handles[idxOf(v)];
        if (typeof f === "function") {
          const exA = (ovf === undefined || ovf === TAG) ? [] : (toJS(ovf) || []);   // 溢出实参（ovf[0] = 实参 3，已在 a3）
          const as3 = [a0, a1, a2, a3].map(toJS);
          while (as3.length && as3[as3.length - 1] === undefined) as3.pop();   // 未传实参必须省略
          try { return ret(f(...as3.concat(exA.slice(1)))); }
          catch (e) { if (!(e instanceof Error)) throw e; throwValue(e); return TAG; }   // 被调抛错 → __err（wasm catch 可捕获）
        }
      }
      throw new Error("call_value: 被调值不是函数");
    },
    // 定时器：wasm 侧只持 id；回调是闭包/宿主函数句柄，经 closureCall 分派。
    timer_set: (cb, delay, repeat) => {
      const id = nextTimerId++;
      const ms = Math.max(0, Number(toJS(delay)));
      const fire = () => {
        try { closureCall(cb, TAG, TAG, TAG, TAG, undefined, TAG); }
        catch (e) { throwValue(e); }
      };
      const h = repeat ? setInterval(fire, ms) : setTimeout(fire, ms);
      timers.set(id, { h, repeat: !!repeat });
      return box(id);
    },
    timer_clear: (id) => {
      const key = Number(toJS(id)), t = timers.get(key);
      if (t) { if (t.repeat) clearInterval(t.h); else clearTimeout(t.h); timers.delete(key); }
      return TAG;
    },
    // 未声明标识符读：查运行期全局（console/URL/process…）；不在 → ReferenceError（可 catch，同 JS）。
    // 此前静默 undefined（zod 断栈顾虑）——违背「静默错值 > loud」裁决；发射本身不再中断。
    ref_get: (id) => {
      const nm = strings[id];
      if (nm in globalThis) return tagHandle(globalThis[nm]);
      throwValue(new ReferenceError(nm + " is not defined"));
      return TAG;
    },
    // 展开实参 + rest 收尾被调函数：实参数组即其唯一形参
    call_named_rest: (id, arr) => {
      const name = strings[id], fn = exportsRef && exportsRef[name];
      if (typeof fn !== "function") throw new Error("call_named_rest: 未导出函数 " + name);
      return fn(arr);
    },
    str_dup: (a) => strWriteback(strRead(a)),     // 字符串私有副本（在 bump 顶，随后原地追加安全）
    str_len: (a) => box(strRead(a).length),
    add:  (a, b) => ret(toJS(a) + toJS(b)),   // JS + 可能产字符串 → ret（非固定数值）
    sub:  (a, b) => box(toJS(a) - toJS(b)),
    mul:  (a, b) => box(toJS(a) * toJS(b)),
    div:  (a, b) => box(toJS(a) / toJS(b)),
    rem:  (a, b) => box(toJS(a) % toJS(b)),
    // **：Math.pow 语义（含 NaN^0=1、0^0=1 等特例）；tagged 操作数经 toJS 解引用
    pow:  (a, b) => (isBigH(a) || isBigH(b)) ? ret(toJS(a) ** toJS(b)) : box(Math.pow(toJS(a), toJS(b))),   // 2n**10n = bigint（精确）；数字走 Math.pow
    math_pow: (a, b) => Math.pow(a, b),
    math_rem: (a, b) => a % b,
    to_i32: (x) => x | 0,   // JS ToInt32: wrap modulo 2^32, NaN/Infinity -> 0
    // nullish = 0x7FF9|0（undefined）或 0x7FF9|1（null）——按 tag 判定，不经 toJS（无需字段表/物化）。
    is_nullish: (a) => { const u = BigInt.asUintN(64, a); if ((u >> 48n) !== TAG_HI) return 0; const idx = Number(u & MASK32); return (idx === 0 || idx === 1) ? 1 : 0; },
    is_object: (v) => { const j = toJS(v); return (j !== null && (typeof j === "object" || typeof j === "function")) ? 1 : 0; },
    // instanceof：obj 须为类实例句柄（专用 tag 0x7FFE|off，[off]=clsId）；沿「实例类 → 父链」查目标 clsId。
    // 非实例（数字/字符串/bool/null/数组/POJO/宿主对象）→ false。需 bindClasses 提供 classMeta。
    new_dynamic: (obj, a0, a1, a2, a3) => {          // 运行时类值构造（类表达式工厂）：类对象 → 实例句柄
      // 目标可能是：宿主句柄(0x7FF9)、类值/实例(0x7FFE)、闭包值(0x7FFF)。
      // 闭包值不能走 handles[idxOf]——低 32 位是 cell 偏移而非表索引。
      const uN = BigInt.asUintN(64, obj), hN = uN >> 48n;
      let f;
      if (hN === CLO_HI) {   // 闭包值：用 prop_set 写过属性的**同一个**稳定包装（含 prototype.m）
        const offN = Number(uN & MASK32);
        f = cloProps.get(offN);
        if (!f) { f = cloWrap(obj); cloProps.set(offN, f); }
      }
      else if (hN === INST_HI) f = classObjImpl(Number(uN & MASK32));
      else f = handles[idxOf(obj)];
      if (typeof f !== "function") throw new Error("new: 目标不是类（期望类对象）");
      if (typeof f.__qzClsId === "number") return f(...[a0, a1, a2, a3].map(x => toJS(x)));
      /* 宿主构造器（0x7FFD：内建类经 builtin_fn 取得）：未提供的实参槽是 undefined 句柄，
       * 必须丢弃而非传 4 个 undefined —— new Date() / new Array() 与
       * new Date(undefined) / new Array(undefined) 语义不同（C 档 qz_collect_args 同规则）。
       * 构造失败按 C 档路由为可捕获异常（__err），不是宿主侧抛出。*/
      const as4 = [a0, a1, a2, a3].filter(x => BigInt.asUintN(64, x) !== TAG).map(x => toJS(x));
      if (hN === HOST_HI) {
        try { const r0 = Reflect.construct(f, as4); return typeof r0 === "bigint" ? r0 : ret(r0); }
        catch (e) { throwValue(e); return TAG; }
      }
      const r0 = Reflect.construct(f, as4);
      return typeof r0 === "bigint" ? r0 : ret(r0);
    },
    new_builtin: (id, n, a0, a1, a2, a3, ovf) => {   // new 内建类：construct 语义 + 实参数 n
      const name = strings[id];
      let fn = BUILTIN_FNS[name] || (BUILTIN_CTORS.has(name) ? globalThis[name] : undefined);
      if (fn === undefined && name.indexOf(".") > 0) {                 // 点号成员（如 Array.from 作类值）
        let cur = globalThis;
        for (const seg of name.split(".")) { cur = cur == null ? undefined : cur[seg]; if (cur === undefined) break; }
        fn = cur;
      }
      if (typeof fn !== "function") { throwValue(new TypeError("Constructor " + name + " requires 'new'")); return TAG; }
      let flat = [a0, a1, a2, a3];
      if (ovf !== undefined && ovf !== TAG) flat = flat.concat((toJS(ovf) || []).slice(1).map(bitsOf));   // ovf[0]=实参 3（已在 a3）
      /* n≥0：实参数已知，未用的槽位（undefined 句柄）仍算「已提供」当且仅当 < n
       * → new Array(undefined) 得 length 1。n<0：展开实参，槽位越界即未提供 → 丢弃。 */
      const list = (n >= 0 ? flat.slice(0, n) : flat.filter(x => BigInt.asUintN(64, x) !== TAG)).map(x => toJS(x));
      try { const r = Reflect.construct(fn, list); return typeof r === "bigint" ? r : ret(r); }
      catch (e) { if (!(e instanceof Error)) throw e; throwValue(e); return TAG; }   // 与 C 档同：可捕获，不静默
    },
    new_builtin_sub: (clsId, parentNameId, n, a0, a1, a2, a3, ovf) => {   // 用户类 extends 内建：宿主内建实例 + 类 prototype（Reflect.construct 第三参 newTarget）
      const name = strings[parentNameId];
      const fn = BUILTIN_CTORS.has(name) ? globalThis[name] : undefined;
      const nt = classObjImpl(clsId);
      if (typeof fn !== "function" || !nt || typeof nt !== "function") { throwValue(new TypeError("Constructor " + name + " requires 'new'")); return TAG; }
      let flat = [a0, a1, a2, a3];
      if (ovf !== undefined && ovf !== TAG) flat = flat.concat((toJS(ovf) || []).slice(1).map(bitsOf));
      const list = (n >= 0 ? flat.slice(0, n) : flat.filter(x => BigInt.asUintN(64, x) !== TAG)).map(x => toJS(x));
      try { const r = Reflect.construct(fn, list, nt); return typeof r === "bigint" ? r : Array.isArray(r) ? tagHandle(r) : ret(r); }   // 数组子类：保留真 Array + 类 prototype（tagHandle 0x7FFD），不 ret（会扁平为 0x7FFB 丢 proto 链）
      catch (e) { if (!(e instanceof Error)) throw e; throwValue(e); return TAG; }
    },
    class_value_dyn: (clsId, baseObj) => {          // 动态父类值：clsId + 父类对象 → 类对象（记录运行时父链）
      const baseCtor = handles[idxOf(baseObj)];
      if (typeof baseCtor !== "function") throw new Error("extends: 父类值不是类对象");
      const bid = baseCtor.__qzClsId;
      if (bid === undefined) classRuntimeParentFn.set(clsId, baseCtor);
      else classRuntimeParent.set(clsId, bid);
      let h = classHandles.get(clsId);
      if (h !== undefined) return h;
      const c = classObjImpl(clsId, baseCtor);
      if (!c) return TAG;
      h = ret(c); classHandles.set(clsId, h);
      return h;
    },
    super_ctor: (clsId, self, a0, a1, a2, a3) => {   // 动态父构造转发（mixin 的合成 ctor）
      // 父链来源二选一：动态 extends（classRuntimeParent）或 classMeta.parent（克隆派生类）。
      const hostParent = classRuntimeParentFn.get(clsId);
      if (hostParent !== undefined) {
        hostParent(self, ...[a0, a1, a2, a3].map(x => toJS(x)));
        return;
      }
      const bid = classRuntimeParent.has(clsId) ? classRuntimeParent.get(clsId)
                : (classMeta && classMeta[clsId] && classMeta[clsId].parent != null ? classMeta[clsId].parent : undefined);
      if (bid === undefined) throw new Error("super_ctor: 无运行时父类（动态 extends 未链接）");
      const m = classMeta && classMeta[bid];
      const fn = m && exportsRef && exportsRef[m.ctor];
      if (typeof fn === "function") fn(self, a0, a1, a2, a3);
      return;
    },
    builtin_value: (id) => {                        // 内建全局作值：句柄缓存（保证 === 同一）
      const n = strings[id];
      let h2 = builtinValCache.get(n);
      if (h2 !== undefined) return h2;
      const v = globalThis[n];
      if (v === undefined) return TAG;
      h2 = tagHandle(v); builtinValCache.set(n, h2);
      return h2;
    },
    class_value: (clsId) => classValueImpl(clsId),
    // 类表达式作值：每次求值一个新类（JS 语义）。克隆 classMeta 项到新 clsId
    // （parent = 原类，方法/访问器表共享）→ 工厂产出的多个类 id 互异，
    // `new A() instanceof B` 才不会误判 true。C 侧同语义（qz_clsmeta_clone）。
    class_expr_value: (clsId, env, envKey) => {
      const meta = classMeta && classMeta[clsId];
      const src = classMeta;
      const newId = src.length;
      const clone = Object.assign(Object.create(Object.getPrototypeOf(meta)), meta, {
        id: newId, parent: clsId, name: meta.name, isClone: true,
      });
      src.push(clone);
      if (classHandles.size >= 0) classHandles.delete(newId);   // 确保不复用旧句柄
      // 捕获 env 挂到克隆 clsId 键下（与 C 侧 class_env_get 语义一致）
      if (env && env !== 0n && envKey !== undefined) statics.set(newId + "|" + strings[envKey], env);
      return classValueImpl(newId);
    },
    // 计算属性名方法：创建点把 clone 的 methods 深拷贝后注册「运行期名 → 合成方法」
    class_add_method_dyn: (classVal, nameVal, synthId) => {
      const u = BigInt.asUintN(64, classVal), hr = u >> 48n;
      const obj = hr === CLO_HI ? cloWrap(classVal) : handles[idxOf(classVal)];
      const cid = obj && obj.__qzClsId;
      const meta = classMeta && classMeta[cid];
      if (!meta) return;
      if (!meta._ownDyn) { meta.methods = Object.assign({}, meta.methods); meta.staticMethods = Object.assign({}, meta.staticMethods); meta._ownDyn = true; }   // per-clone 自有 methods（避免与源类/其它 clone 串味）
      const synth = strings[synthId], key = String(toJS(nameVal));
      const map = (meta.methods && meta.methods[synth]) ? meta.methods : meta.staticMethods;
      const entry = map && map[synth];
      if (entry) map[key] = entry;
    },
    instanceof_dyn: (x, rhs) => {                // 动态右值 instanceof：用户类值 → 运行时父链；内建函数值 → 按名回退；否则 loud
      // rhs 可能是闭包值（0x7FFF，`inst instanceof ctor`）——低 32 位是 cell 偏移，不是表索引。
      const ur = BigInt.asUintN(64, rhs), hr = ur >> 48n;
      const c = hr === CLO_HI
        ? (() => { const o2 = Number(ur & MASK32); let f2 = cloProps.get(o2); if (!f2) { f2 = cloWrap(rhs); cloProps.set(o2, f2); } return f2; })()
        : hr === HOST_HI ? handles[idxOf(rhs)] : toJS(rhs);
      const cid = (c && typeof c === "function") ? c.__qzClsId : undefined;
      if (cid !== undefined) return instanceById(x, cid);
      if (typeof c === "function" && !(c.name && /^(Array|Object|String|Number|Boolean|Function|Error|TypeError|RangeError|SyntaxError|ReferenceError|EvalError|URIError|RegExp|Date|Map|Set|Promise|WeakMap|WeakSet)$/.test(c.name))) {
        // Ordinary function used as a class (function-as-class: Dog.prototype = Object.create(…)). A non-object
        // `prototype` (arrow-like value, F.prototype = 3) makes JS throw a TypeError; surface it to the call
        // site's error check instead of returning a silent false.
        let hit;
        try { hit = toJS(x) instanceof c; }
        catch (e) {
          // The host engine words this check differently (QuickJS: "operand 'prototype' property is not an
          // object"); reword to the V8/TC39 phrasing so both tiers and the oracle agree.
          const pv = c.prototype;
          if (e instanceof TypeError && (pv === null || (typeof pv !== "object" && typeof pv !== "function"))) {
            throwValue(new TypeError("Function has non-object prototype '" + String(pv) + "' in instanceof check"));
            return TAG;
          }
          throwValue(e); return TAG;
        }
        return boxBool(hit);
      }
      const nm = (c && typeof c === "function" && c.name) ? c.name : null;
      if (nm) {                                   // 内建函数值 → 按名判定（与 instanceof_builtin 同语义，内联以避免自引用）
        const j = toJS(x);
        const hi2 = BigInt.asUintN(64, x) >> 48n;
        switch (nm) {
          case "Array":    return boxBool(hi2 === 0x7ffbn || Array.isArray(j));
          case "Object":   return boxBool(j !== null && (typeof j === "object" || typeof j === "function"));
          case "Function": return boxBool(typeof j === "function");
          case "String":   return boxBool(typeof j === "object" && j !== null && j instanceof String);
          case "Boolean":  return boxBool(typeof j === "object" && j !== null && j instanceof Boolean);
          case "Map":      return boxBool(j instanceof Map);
          case "Set":      return boxBool(j instanceof Set);
          case "WeakMap":  return boxBool(j instanceof WeakMap);
          case "WeakSet":  return boxBool(j instanceof WeakSet);
          case "Promise":  return boxBool(j instanceof Promise);
          case "RegExp":   return boxBool(j instanceof RegExp);
          case "Date":     return boxBool(j instanceof Date);
          default:
            if (/^(Error|TypeError|RangeError|SyntaxError|ReferenceError|EvalError|URIError)$/.test(nm)) {
              return boxBool(typeof globalThis[nm] === "function" && j instanceof globalThis[nm]);
            }
        }
      }
      // V8: non-callable object RHS -> "not callable"; primitive RHS -> "not an object".
      throwValue(new TypeError(typeof c === "object" && c !== null
        ? "Right-hand side of 'instanceof' is not callable"
        : "Right-hand side of 'instanceof' is not an object"));
      return TAG;
    },
    brand_check: (obj, clsId) => {   // 私有名 in o：非对象 → TypeError（与 JS 同文案）；对象 → 是否该类实例
      const u = BigInt.asUintN(64, obj), hi = u >> 48n;
      const isObj = (hi === TAG_HI && (u & MASK32) >= 8n) || hi === INST_HI || hi === HOST_HI || hi === 0x7ffbn || hi === CLO_HI;
      if (!isObj) { throwValue(new TypeError("Cannot use 'in' operator on non-object")); return TAG; }
      return instanceById(obj, clsId);
    },
    instanceof_op: (obj, clsId) => {
      // Symbol.hasInstance 优先（JS [[HasInstance]] 语义）：沿类继承链查 static @@hasInstance → 调 wasm 静态方法
      {
        let cc = classMeta && classMeta[clsId];
        while (cc) {
          const sm = cc.staticMethods && cc.staticMethods["@@hasInstance"];
          if (sm && exportsRef) {
            const fn = exportsRef[sm.name];
            if (typeof fn === "function") return boxBool(!!toJS(fn(TAG, obj, TAG, TAG, TAG)));   // self=TAG(占位)；a0=x=obj(tagged i64)
          }
          cc = chainNext(cc);
        }
      }
      const u = BigInt.asUintN(64, obj);
      if ((u >> 48n) === HOST_HI) {   // 宿主对象（如 B.prototype）：按 JS instanceof 判定（原型链含 A.prototype）
        const o0 = handles[Number(u & MASK32)];
        const cP = classObjImpl(clsId);
        if (o0 != null && cP && typeof cP === "function") { try { return boxBool(o0 instanceof cP); } catch (_) {} }
        return boxBool(false);
      }
      if ((u >> 48n) !== INST_HI) return boxBool(false);
      const off = Number(u & MASK32);
      if (!mem || off + 4 > mem.buffer.byteLength) return boxBool(false);
      let c = new DataView(mem.buffer).getInt32(off, true);   // 实例的 clsId（含运行时父链：动态 extends/mixin）
      while (c !== null && c !== undefined) {
        if (c === clsId) return boxBool(true);
        const m = classMeta && classMeta[c];
        const pf = classRuntimeParentFn.get(c);
        if (pf !== undefined) { try { return boxBool(toJS(obj) instanceof pf); } catch (_) { return boxBool(false); } }
        c = classRuntimeParent.has(c) ? classRuntimeParent.get(c) : (m ? m.parent : null);
      }
      return boxBool(false);
    },
    // 对象展开（{...o, a:1}）：Object.assign({}, ...pieces) → 宿主对象句柄。n = pieces 数。
    obj_assign: (n, a0, a1, a2, a3) => {
      const args = [a0, a1, a2, a3].slice(0, n);
      if (args.some(x => clsOf(x) >= 0)) {
        const tgt = ret({}), o = handles[idxOf(tgt)];
        for (const a of args) {
          const c = clsOf(a);
          if (c >= 0) clsAssignInto(tgt, c);
          else { const js = toJS(a); if (js != null) Object.assign(o, js); }
        }
        return tgt;
      }
      return ret(Object.assign({}, ...args.map(toJS)));
    },
    // 闭包共享环境（链式）：env = 宿主对象 {__parent, <var>: tagged}；idx = handles 索引。
    // 外层本体与其闭包共享同一 env → 写回互相可见（不再是值快照）。
    env_new: (parentIdx) => ret({ __parent: parentIdx >= 0 ? handles[parentIdx] : null }),
    // 直接写入指定环境层（每迭代新绑定的种子：不经 __parent 链查找）
    env_def: (idx, kid, v) => { handles[idx][strings[kid]] = v; },
    env_get: (idx, kid) => {
      const name = strings[kid];
      let e = handles[idx];
      while (e) { const v = e[name]; if (v !== undefined) return v; e = e.__parent; }
      return TAG;   // 未定义 → undefined sentinel（0x7FF9|0）
    },
    env_set: (idx, kid, v) => {   // 沿 __parent 链写到「定义该变量」的层（否则内层环境会遮蔽外层写）
      const name = strings[kid];
      let e = handles[idx];
      while (e) { if (Object.prototype.hasOwnProperty.call(e, name)) { e[name] = v; return; } e = e.__parent; }
      handles[idx][name] = v;
    },
    // 类静态字段：宿主表 nameId → { fieldId: tagged值 }；lazy 初始化（statics_ready 未标记时由产物内联初始值）。
    statics_ready: (id) => (staticReady.has(strings[id]) ? 1 : 0),
    statics_has: (id, fid) => {
      const nm = strings[fid], cid = clsCidOfKeyId(id);
      if (cid >= 0 && !clsInternalName(nm)) return clsOwnKind(cid, nm) !== 0 ? 1 : 0;
      const o = statics.get(strings[id]); return o && nm in o ? 1 : 0;
    },
    statics_mark: (id) => { staticReady.add(strings[id]); if (!statics.has(strings[id])) statics.set(strings[id], {}); },
    static_get: (id, fid) => {
      const nm = strings[fid], cid = clsCidOfKeyId(id);
      if (cid >= 0 && !clsInternalName(nm)) { const r = clsGet(cid, nm, cid); return r === null ? TAG : r; }
      const o = statics.get(strings[id]); const v = o ? o[nm] : undefined; return v === undefined ? TAG : v;
    },
    // class_env_get(self, "@@qzEnv")：self 是 wasm 实例句柄（0x7FFE|off），off 是内存偏移。
    // 读实例内存首 4 字节 clsId，查 statics[clsId|envKey]（与 C 侧 qz_clsmeta_* 一致）。
    class_env_get: (self, key) => {
      const u = BigInt.asUintN(64, self), hi = u >> 48n, off = Number(u & MASK32);
      let clsId;
      if (hi === INST_HI) { if (!mem || !off) return 0n; clsId = new DataView(mem.buffer).getInt32(off, true); }
      else if (hi === HOST_HI) {   // 宿主承载实例（extends 内建）：构造器持 __qzClsId，类 env 挂在 clsId|key
        const o = handles[off]; const f = o && o.constructor;
        clsId = f && f.__qzClsId;
      } else return 0n;
      if (clsId === undefined || clsId === null) return 0n;
      const v = statics.get(String(clsId) + "|" + strings[key]);
      return v === undefined ? 0n : v;
    },
    // class_env_get_static(self, "@@qzEnv")：self 是**类值**（静态方法 this）——宿主档为 ctor 函数句柄
    // （__qzClsId），in-module 档为 0x7FFE|clsId。静态度方法捕获的外层变量挂在 clsId|envKey 下。
    class_env_get_static: (self, key) => {
      const u = BigInt.asUintN(64, self), hi = u >> 48n, off = Number(u & MASK32);
      let clsId;
      if (hi === HOST_HI) { const f = handles[off]; clsId = f && f.__qzClsId; }
      else if (hi === INST_HI) clsId = off;               // 类值：低 32 位即 clsId（无实例内存可读）
      if (clsId === undefined || clsId === null) return 0n;
      const v = statics.get(String(clsId) + "|" + strings[key]);
      return v === undefined ? 0n : v;
    },
    class_env_set: (clsId, kid, env) => { statics.set(String(clsId) + "|" + strings[kid], env); },
    class_env_get_by_id: (clsId, kid) => { const v = statics.get(String(clsId) + "|" + strings[kid]); return v === undefined ? 0n : v; },
    class_env_parent_get: (clsId, kid) => {
      let cur = clsId;
      const seen = new Set();
      while (cur !== undefined && cur !== null && !seen.has(cur)) {
        seen.add(cur);
        const p = classRuntimeParent.has(cur) ? classRuntimeParent.get(cur)
          : (classMeta && classMeta[cur] && classMeta[cur].parent != null ? classMeta[cur].parent : null);
        if (p == null) break;
        const v = statics.get(String(p) + "|" + strings[kid]);
        if (v !== undefined) return v;
        cur = p;
      }
      return 0n;
    },
    static_set: (id, fid, v) => {
      const nm = strings[fid];
      if (typeof nm === "string" && !clsInternalName(nm)) {
        const cid = clsCidOfKeyId(id);
        if (cid >= 0) { clsSet(cid, nm, v, true); return; }
      }
      let o = statics.get(strings[id]); if (!o) { o = {}; statics.set(strings[id], o); } o[nm] = v;
    },
    // 类 getter/setter 分派（仅当程序内有该类属性访问器时由产物调用）：实例沿继承链找访问器；
    // 命中 → 调 wasm 导出方法；未命中 → 退化为字段读/写（与 qz.get_index/set_index 同语义）。
    prop_get: (recv, id) => {
      const name = strings[id];
      const u = BigInt.asUintN(64, recv), hi = u >> 48n, off = Number(u & MASK32);
      if (hi === TAG_HI && off < 8) {                    // undefined/null 上读属性 → TypeError（JS）
        throwValue(new TypeError("Cannot read properties of " + (off === 1 ? "null" : "undefined") + " (reading '" + name + "')"));
        return TAG;
      }
      if (hi === BOOL_HI || (hi !== TAG_HI && hi !== STR_HI && hi !== 0x7ffbn && hi !== HOST_HI && hi !== CLO_HI && hi !== INST_HI)) {
        // 数字/布尔等原始值：JS 会装箱（'x'.length 之类已由字符串/数组路径处理）→ 走宿主取值或 undefined
      }
      if ((hi === TAG_HI && off >= 8) || hi === INST_HI) {           // 运行时访问器（Object.defineProperty）
        syncDynAcc();
        const acc = dynAcc.get(off + "|" + name);
        if (acc) {
          if (acc.g === undefined) return TAG;
          const uu = BigInt.asUintN(64, acc.g);
          if (uu >> 48n === CLO_HI) return closureCall(acc.g, TAG, TAG, TAG, TAG, undefined, recv);
          return ret(handles[idxOf(acc.g)].call(toJS(recv)));
        }
      }
      if (hi === INST_HI && name === "stack" && errStackActive(off, hi === INST_HI)) return errStackGetTagged(off, hi === INST_HI);
      if (hi === TAG_HI && off >= 8) {                              // POJO：字段/运行期新键（usesDynAcc 程序里 emitter 把内存直读改走此处）
        const pe = fieldEntries.find(([n]) => n === name);
        if (pe && mem && new DataView(mem.buffer).getInt32(off + 4, true) >= pe[1] + 8) {
          const pv = new DataView(mem.buffer).getBigInt64(off + pe[1], true);
          if (BigInt.asUintN(64, pv) !== TAG) return pv;
        }
        syncExtras();
        const px = extras.get(off + "|" + name);
        if (px !== undefined) return px;
        // 未命中 → 落到下方通用分支（Object.prototype 方法 / 访问器绑定等）
      }
      if (hi === INST_HI && mem) {
        const clsId = new DataView(mem.buffer).getInt32(off, true);
        let c = classMeta && classMeta[clsId];
        while (c) {
          const g = own(c.getters, name);
          if (g) { if (g.usesArgs && exportsRef.qzs_setargs) exportsRef.qzs_setargs(arrWriteback([])); return exportsRef[g.name](recv, TAG, TAG, TAG, TAG); }   // getter 恒 0 实参 → arguments=[]
          c = chainNext(c);
        }
        const e = fieldEntries.find(([n]) => n === name);
        if (e && new DataView(mem.buffer).getInt32(off + 4, true) >= e[1] + 8) {
          const v = new DataView(mem.buffer).getBigInt64(off + e[1], true);
          if (BigInt.asUintN(64, v) !== TAG) return v;                    // 字段已赋值 → 自有属性（遮蔽原型方法）
        }
        syncExtras();
        const x = extras.get(off + "|" + name);
        if (x !== undefined) return x;
        if (name === "name" || name === "message") {                    // Error 子类：name/message 继承自 Error.prototype（非自有）
          const erp = errBuiltinName(clsId);
          if (erp) return name === "name" ? ret(erp) : ret("");
        }
        {
          const clsId2 = mem ? new DataView(mem.buffer).getInt32(off, true) : -1;
          const c2 = classObjImpl(clsId2);
          if (c2 && c2.prototype) {
            const d = findProtoDesc(c2.prototype, protoKeyOfName(name));
            if (d) return readProtoDesc(d, recv);
          }
        }
        return TAG;
      }
      if (name === "constructor" && (hi === STR_HI || hi === BOOL_HI || (hi !== TAG_HI && hi !== HOST_HI && hi !== CLO_HI && hi !== INST_HI && hi !== 0x7ffbn))) {
        return qzBuiltinValue(hi === STR_HI ? "String" : hi === BOOL_HI ? "Boolean" : "Number");   // 原始值 .constructor
      }
      if (hi === INST_HI && name === "constructor") {        // 实例 .constructor → 类对象（JS 语义）
        const cid = mem ? new DataView(mem.buffer).getInt32(off, true) : -1;
        return (cid >= 0 && classMeta && classMeta[cid]) ? classValueImpl(cid) : TAG;
      }
      if (hi === HOST_HI) {
        const cid0 = clsOf(recv);
        if (cid0 >= 0) { const gr = clsGet(cid0, name, cid0); return gr === null ? TAG : gr; }
        const o = handles[off];
        let hv = o == null ? undefined : o[name];
        // 类对象上的静态字段不在 JS 属性上（存 statics 表，键 __qzStaticsName），动态 `(C as any).x`
        // 须查表回退，否则工厂/类表达式静态字段读 undefined（静态方法/原型属性照旧走 o[name]）。
        if (hv === undefined && typeof o === "function") {
          const sn = o.__qzStaticsName, so = typeof sn === "string" ? statics.get(sn) : undefined;
          if (so && name in so) hv = so[name];
        }
        return Array.isArray(hv) ? tagHandle(hv) : typeof hv === "bigint" ? hv : ret(hv);   // BigInt = 已打包句柄（如描述符里的 get/set 闭包句柄）→ 直通（保持 CLO_HI → typeof "function"）
      }
      if (hi === CLO_HI) {                                   // 闭包值：函数自身属性
        {   // prop_set 可能已在其上写过属性（prototype/custom）→ 先查稳定包装
          const pf = cloProps.get(off);
          if (pf) { const cv = pf[name]; return typeof cv === "function" ? tagHandle(cv) : ret(cv); }
        }
        const dv3 = mem ? new DataView(mem.buffer) : null;
        const ar = dv3 && off + 12 <= mem.buffer.byteLength ? dv3.getInt32(off + 8, true) : 0;
        const nid = dv3 && off + 16 <= mem.buffer.byteLength ? dv3.getInt32(off + 12, true) : -1;   // -1 = 匿名
        const nm2 = (nid >= 0 && nid < strings.length) ? strings[nid] : "";
        if (name === "length") return box(ar);
        if (name === "name") return ret(nm2);
        if (name === "valueOf") return recv;
        if (name === "toString") return tagHandle(() => "function " + (nm2 || "anonymous") + "() { [native code] }");
        if (name === "call" || name === "apply" || name === "bind") {
          // rest = 实参（JS 值，tagged 句柄位型）：slots a0..a3 = 实参 0..3；>3 时溢出数组（ovf[0] = 实参 3，与调用点约定一致）
          const cm = (this2, rest) => {
            const rs = rest || [];
            const a = [0, 1, 2, 3].map(i => rs[i] === undefined ? TAG : rs[i]);
            const ovfA = rs.length > 3 ? arrWriteback(rs.slice(3).map(toJS)) : TAG;
            return toJS(closureCall(recv, a[0], a[1], a[2], a[3], ovfA, this2 === undefined ? TAG : this2));
          };
          if (name === "call") return tagHandle((this2, x0, x1, x2, x3, ...more) => cm(bitsOf(this2), [bitsOf(x0), bitsOf(x1), bitsOf(x2), bitsOf(x3), ...more.map(bitsOf)]));
          if (name === "apply") return tagHandle((this2, arr3) => cm(bitsOf(this2), ((arr3 === undefined || arr3 === TAG) ? [] : (toJS(arr3) || [])).map(bitsOf)));
          return tagHandle((...xs) => (...ys) => cm(bitsOf(xs[0]), [...xs.slice(1), ...ys].map(bitsOf)));
        }
        if (name === "prototype") {                            // 函数 prototype：稳定包装函数的原型对象
          let pf = cloProps.get(off);
          if (!pf) { pf = cloWrap(recv); cloProps.set(off, pf); }
          return tagHandle(pf.prototype);
        }
        return TAG;                                            // 其它属性：闭包值无自有属性
      }
      // Object.prototype 方法（POJO/实例）：以接收者为 self 的绑定宿主函数
      if ((hi === TAG_HI && off >= 8) || hi === INST_HI) {
        if (name === "hasOwnProperty") return tagHandle((k) => {
          const key = String(toJS(k));
          if (key === "stack" && errStackActive(off, hi === INST_HI)) return true;
          syncDynAcc(); syncNonEnum(bumpRef ? Number(bumpRef.value) : -1); syncOrder();
          if (dynAcc.has(off + "|" + key) || nonEnum.has(off + "|" + key)) return true;
          const o2 = orderMap.get(off); if (o2 && o2.indexOf(key) >= 0) return true;
          const e2 = fieldEntries.find(([n]) => n === key);
          if (e2 && mem && new DataView(mem.buffer).getInt32(off + 4, true) >= e2[1] + 8) {
            if (BigInt.asUintN(64, new DataView(mem.buffer).getBigInt64(off + e2[1], true)) !== TAG) return true;
          }
          syncExtras();
          return extras.has(off + "|" + key);
        });
        if (name === "valueOf" || name === "toString" || name === "toLocaleString") return tagHandle(() => toJS(recv));
        if (name === "isPrototypeOf" || name === "propertyIsEnumerable") return tagHandle(() => false);
      }
      // 字符串/数组：方法名 → 绑定宿主函数（truthy + 可调用）；其余属性 → 值
      if (hi === STR_HI || hi === 0x7ffbn) {
        if (hi === 0x7ffbn) { const am = arrMeta.get(off); if (am && Object.prototype.hasOwnProperty.call(am, name)) return ret(am[name]); }
        const v = toJS(recv);
        const m = v == null ? undefined : v[name];
        return typeof m === "function" ? tagHandle(m.bind(v)) : ret(m);
      }
      return ret(toJS(recv)[name]);
    },
    prop_set: (recv, id, v) => {
      const name = strings[id];
      const u = BigInt.asUintN(64, recv), hi = u >> 48n, off = Number(u & MASK32);
      if (hi === TAG_HI && off < 8) { throwValue(new TypeError("Cannot set properties of " + (off === 1 ? "null" : "undefined") + " (setting '" + name + "')")); return; }   // undefined/null 写属性 → TypeError（JS 语义）
      if (hi === CLO_HI) {                                         // 闭包值写属性（ctor.prototype.m = f / f.custom = x）
        // 必须落在一个**稳定**的包装函数上：cloWrap 每次新建，写进去的
        // prototype/custom 会在下次读取时丢失。缓存按 cell offset。
        let f = cloProps.get(off);
        if (!f) { f = cloWrap(recv); cloProps.set(off, f); }
        f[name] = toJS(v);
        return;
      }
      if ((hi === TAG_HI && off >= 8) || hi === INST_HI) {          // 运行时 setter（Object.defineProperty）优先于字段写
        syncDynAcc();
        const acc = dynAcc.get(off + "|" + name);
        if (acc) {
          if (acc.s === undefined) { throwValue(new TypeError("Cannot set property " + name + " of object which has only a getter")); return; }
          const us = BigInt.asUintN(64, acc.s);
          if (us >> 48n === CLO_HI) closureCall(acc.s, v, TAG, TAG, TAG, undefined, recv);
          else handles[idxOf(acc.s)].call(toJS(recv), toJS(v));
          return;
        }
      }
      if (hi === INST_HI && name === "stack" && errStackActive(off, hi === INST_HI)) { errStackSetTagged(off, v, hi === INST_HI); return; }
      if (hi === TAG_HI && off >= 8) {                 // POJO 字段写（usesDynAcc 程序里 emitter 把内存直写改走此处）
        const e2 = fieldEntries.find(([n]) => n === name);
        if (protGuard(off, name)) return;
        if (!e2 || !mem || new DataView(mem.buffer).getInt32(off + 4, true) < e2[1] + 8) { syncExtras(); extras.set(off + "|" + name, v); return; }
        new DataView(mem.buffer).setBigInt64(off + e2[1], v, true);
        return;
      }
      if (hi === INST_HI && mem) {
        const clsId = new DataView(mem.buffer).getInt32(off, true);
        let c = classMeta && classMeta[clsId];
        while (c) {
          const st = own(c.setters, name);
          if (st) { if (st.usesArgs && exportsRef.qzs_setargs) exportsRef.qzs_setargs(arrWriteback([toJS(v)])); exportsRef[st.name](recv, v, v, v, v); return; }   // setter 恒 1 实参 → arguments=[v]
          c = c.parent != null ? classMeta[c.parent] : null;
        }
        if (protGuard(off, name)) return;
        const e = fieldEntries.find(([n]) => n === name);
        if (!e || new DataView(mem.buffer).getInt32(off + 4, true) < e[1] + 8) { syncExtras(); extras.set(off + "|" + name, v); return; }
        new DataView(mem.buffer).setBigInt64(off + e[1], v, true);
        return;
      }
      if (hi === HOST_HI) {
        const cid0 = clsOf(recv);
        if (cid0 >= 0) { clsSet(cid0, name, v, true); return; }
        const o = handles[off]; if (o != null) o[name] = toJS(v); return;
      }
    },
    // x instanceof 内建类：按 tag / 物化后判定（Array/Object/String/Number/Boolean/Function/Error…）
    // x instanceof 内建类：按**物化后的 JS 语义**判定（原始值 instanceof String/Number/Boolean 为 false）
    instanceof_builtin: (x, id) => {
      const name = strings[id];
      const u = BigInt.asUintN(64, x), hi = u >> 48n;
      if (hi === INST_HI && classMeta && mem) {                 // wasm 类实例：沿类链查内建父类（extends Error 族）
        const off0 = Number(u & MASK32);
        if (off0 + 4 <= mem.buffer.byteLength) {
          let c = classMeta[new DataView(mem.buffer).getInt32(off0, true)];
          while (c) {
            if (c.builtinParent) {
              const bp = c.builtinParent;
              if (bp === name || (name === "Error" && /Error$/i.test(bp) && bp !== "URIError" && /^(Error|TypeError|RangeError|SyntaxError|ReferenceError|EvalError)$/.test(bp))) return 1;
              break;
            }
            c = c.parent != null ? classMeta[c.parent] : null;
          }
        }
      }
      const j = toJS(x);
      switch (name) {
        case "Array":    return (hi === 0x7ffbn || Array.isArray(j)) ? 1 : 0;
        case "Object":   return (j !== null && j instanceof Object) ? 1 : 0;   // 须查原型链：Object.create(null) 无原型 → 不是 Object 实例
        case "Function": return typeof j === "function" ? 1 : 0;
        case "String":   return (typeof j === "object" && j !== null && j instanceof String) ? 1 : 0;
        case "Number":   return (typeof j === "object" && j !== null && j instanceof Number) ? 1 : 0;
        case "Boolean":  return (typeof j === "object" && j !== null && j instanceof Boolean) ? 1 : 0;
        case "Error":    return (j instanceof Error) ? 1 : 0;
        case "TypeError": case "RangeError": case "SyntaxError": case "ReferenceError":
        case "EvalError": case "URIError":
                         return (typeof globalThis[name] === "function" && j instanceof globalThis[name]) ? 1 : 0;
        case "Map":      return (j instanceof Map) ? 1 : 0;
        case "Set":      return (j instanceof Set) ? 1 : 0;
        case "WeakMap":  return (j instanceof WeakMap) ? 1 : 0;
        case "WeakSet":  return (j instanceof WeakSet) ? 1 : 0;
        case "Promise":  return (j instanceof Promise) ? 1 : 0;
        case "RegExp":   return (j instanceof RegExp) ? 1 : 0;
        case "Date":     return (j instanceof Date) ? 1 : 0;
        default: {
          // 宿主内建类通用回退：File/Blob/URL/URLSearchParams/ArrayBuffer/Uint8Array…
          // zod v4 的 `x instanceof File` 等 Web API 类，宿主有就用原生原型链判定。
          const C = globalThis[name];
          if (typeof C === "function") return (j instanceof C) ? 1 : 0;
          throw new Error("instanceof_builtin: 未知内建类 " + name);
        }
      }
    },
    // 展开实参动态调用：call_named(nameId, argsArr, isNum)；isNum=1 → 目标为 f64 ABI（传数字）。
    call_named: (id, arr, isNum) => {
      const name = strings[id];
      const fn = exportsRef && exportsRef[name];
      if (typeof fn !== "function") throw new Error("call_named: 未导出函数 " + name);
      const raw = toJS(arr) || [];
      const args = isNum ? raw.map(Number) : raw.map(ret);   // JS 值 → tagged（bitsOf 是反向）
      // 目标可能是多参 ABI（静态方法 = self + a0..a3 共 5 槽）→ 按导出函数的实际参数个数补齐
      const n = fn.length || args.length;
      while (args.length < n) args.push(isNum ? NaN : ret(undefined));
      // 调用结果已是 tagged i64（tagged 目标）/ f64（num 目标）→ 不可再 ret（双重装箱）
      return isNum ? box(Number(fn(...args))) : fn(...args);
    },
    closure_call_spread: (handle, arr) => {
      const off = Number(BigInt.asUintN(64, handle) & 0xffff_ffffn);
      const funcidx = new DataView(mem.buffer).getUint32(off, true);
      const meta = lamMeta && lamMeta[funcidx];

      if (!meta) throw new Error("closure_call_spread: 未知 funcidx " + funcidx);
      const blk = new DataView(mem.buffer).getInt32(off + 4, true);
      const jsArr = toJS(arr) || [];
      if (meta.rest) {                                  // rest 闭包惯例：固定参… + rest 数组（否则会被摊平成单值）
        const nFixS = Math.max(meta.n - 1, 0);
        const fixedS = jsArr.slice(0, nFixS).map(ret);
        const restS = arrWriteback(jsArr.slice(nFixS));
        return exportsRef[meta.name](blk, ...fixedS, restS);
      }
      const raw = jsArr.slice(0, 4).map(ret);
      while (raw.length < 4) raw.push(TAG);
      return exportsRef[meta.name](blk, ...raw);
    },
    is_undef: (v) => (BigInt.asUintN(64, v) === TAG ? 1 : 0),   // undefined = 0x7FF9|0（null = |1 不触发默认值）
    // {...rest}：物化后去掉指定键，返回**宿主对象**（可继续读写）。
    object_rest: (v, i0, i1, i2, i3, i4, i5, i6, i7) => {
      const skip = [i0, i1, i2, i3, i4, i5, i6, i7].map(i => strings[i]);
      const o = toJS(v);
      const out = {};
      for (const k of Object.keys(o || {})) if (!skip.includes(k)) out[k] = o[k];
      if (o && typeof o === "object") for (const sy of Object.getOwnPropertySymbols(o)) if (Object.prototype.propertyIsEnumerable.call(o, sy)) out[sy] = o[sy];
      return tagHandle(out);
    },
    // 对象展开的宿主源（JSON.parse 结果等非 POJO）：物化后逐键写进目标（预登记字段 → 内存槽；其余 → extras）。
    // 含方法/访问器的对象字面量 → 宿主对象：get/set 回调 wasm 闭包（宿主 JS 侧亦按 JS 语义工作）
    obj_new: () => tagHandle({}),
    typeof_host: (v) => (typeof handles[idxOf(v)] === "function" ? 1 : 0),
    is_clsvalue: (v) => (clsOf(v) >= 0 ? 1 : 0),
    is_symbol_host: (v) => (typeof handles[idxOf(v)] === "symbol" ? 1 : 0),   // typeof 宿主 symbol → "symbol"
    is_symbol_host: (v) => (typeof handles[idxOf(v)] === "symbol" ? 1 : 0),   // typeof 宿主 symbol → "symbol"
    // 对象字面量的方法（闭包，第一个形参为 self）：宿主调用时转发接收者
    object_set_method: (o, k, v) => {
      const obj = handles[idxOf(o)];
      obj[strings[k]] = function (...args) {
        const selfH = (this && typeof this === "object" && this !== globalThis) ? tagHandle(this) : TAG;   // 实际接收者；提取后调用 this=undefined（JS 语义）
        const aa = args.slice(0, 4).map(ret);
        while (aa.length < 4) aa.push(TAG);                       // 未传实参 = TAG
        const ovfA = args.length > 3 ? ret(args.slice(3)) : undefined;   // 闭包 ABI：ovf = 实参 3..（rest/>4 形参由 callee 侧解包）
        return toJS(closureCall(v, aa[0], aa[1], aa[2], aa[3], ovfA, selfH));   // receiver 走 recv
      };
      obj[strings[k]].__qzClo = v;   // 原始闭包句柄（访问器调用需替换 this）
    },
    object_set_method_key: (o, keyHandle, v) => {   // 计算键名方法（Symbol.iterator 等）
      const obj = handles[idxOf(o)], key = toJS(keyHandle);
      obj[key] = function (...args) {
        const selfH = (this && typeof this === "object" && this !== globalThis) ? tagHandle(this) : TAG;
        const aa = args.slice(0, 4).map(ret);
        while (aa.length < 4) aa.push(TAG);                       // 未传实参 = TAG
        const ovfA = args.length > 3 ? ret(args.slice(3)) : undefined;   // 闭包 ABI：ovf = 实参 3..（rest/>4 形参由 callee 侧解包）
        return toJS(closureCall(v, aa[0], aa[1], aa[2], aa[3], ovfA, selfH));   // receiver 走 recv
      };
      obj[key].__qzClo = v;
    },
    obj_accessor: (o, k, g, s2) => {
      const name = strings[k], obj = handles[idxOf(o)], opt = {};
      const selfOf = function () { return (this && typeof this === "object" && this !== globalThis) ? tagHandle(this) : TAG; };
      if (BigInt.asUintN(64, g) >> 48n === CLO_HI) {
        opt.get = function () { return toJS(closureCall(g, TAG, TAG, TAG, TAG, undefined, selfOf.call(this))); };
        opt.get.__qzClo = g;
      }
      if (BigInt.asUintN(64, s2) >> 48n === CLO_HI) {
        opt.set = function (v) { closureCall(s2, ret(v), TAG, TAG, TAG, undefined, selfOf.call(this)); };
        opt.set.__qzClo = s2;
      }
      if (opt.get || opt.set) Object.defineProperty(obj, name, { get: opt.get, set: opt.set, configurable: true, enumerable: true });
    },
    // {..src}：把 src 的自有可枚举键按**键序**补登记到 dst（已存在保持原位、新键追加 = JS 语义）
    spread_order: (dst, src) => {
      if (!mem) return;                                  // start 段 mem 未绑定 → 跳过（模块级对象的键序由 order_note 负责）
      const sc0 = clsOf(src);
      if (sc0 >= 0) { for (const k of clsKeys(sc0, { enumOnly: true, stringsOnly: true })) clsNoteOrder(dst, k); return; }
      syncOrder(); syncExtras();
      const so = Number(BigInt.asUintN(64, src) & MASK32), dof = Number(BigInt.asUintN(64, dst) & MASK32);
      let srcList = orderMap.get(so);
      if (!srcList) { const js = toJS(src); if (!js || typeof js !== "object") return; srcList = Object.keys(js); }
      let dl = orderMap.get(dof); if (!dl) { dl = []; orderMap.set(dof, dl); }
      for (const k of srcList) {
        if (typeof k === "string" && k.charCodeAt(0) === 35) continue;
        if (nonEnum.has(so + "|" + k)) continue;   // 非枚举自有属性不参与展开
        let present = extras.has(so + "|" + k);
        if (!present) { const fe2 = fieldEntries.find(([n]) => n === k);
          present = !!(fe2 && new DataView(mem.buffer).getInt32(so + 4, true) >= fe2[1] + 8
                       && BigInt.asUintN(64, new DataView(mem.buffer).getBigInt64(so + fe2[1], true)) !== TAG); }
        if (!present) { const js2 = toJS(src); present = !!(js2 && typeof js2 === "object" && k in js2); }
        if (!present) continue;
        if (dl.indexOf(k) < 0) dl.push(k);
      }
    },
    obj_merge: (target, src) => {
      const sc0 = clsOf(src);
      if (sc0 >= 0) { clsAssignInto(target, sc0); return; }
      const tc0 = clsOf(target);
      if (tc0 >= 0) { const oo = toJS(src); if (oo != null) clsAssignFromJS(tc0, oo); return; }
      const o = toJS(src);
      if (o == null) return;
      { const hd = BigInt.asUintN(64, target) >> 48n, od = Number(BigInt.asUintN(64, target) & MASK32);   // 宿主对象目标：就地合并
        if (hd === HOST_HI) { const t0 = handles[od]; if (t0 && typeof t0 === "object") { for (const k of Object.keys(o)) t0[k] = o[k]; for (const sy of Object.getOwnPropertySymbols(o)) if (Object.prototype.propertyIsEnumerable.call(o, sy)) t0[sy] = o[sy]; } return; } }
      syncExtras();
      const u = BigInt.asUintN(64, target), off = Number(u & MASK32);
      const dv = mem ? new DataView(mem.buffer) : null;
      const size = dv ? dv.getInt32(off + 4, true) : 0;
      for (const k of Object.keys(o)) {
        const v = ret(o[k]);
        const e = fieldEntries.find(([n]) => n === k);
        if (e && dv && e[1] + 8 <= size) dv.setBigInt64(off + e[1], v, true);
        else extras.set(off + "|" + k, v);
      }
      for (const sy of Object.getOwnPropertySymbols(o)) {
        if (!Object.prototype.propertyIsEnumerable.call(o, sy)) continue;
        symBucket(off).set(sy, { kind: "data", v: ret(o[sy]), w: true, e: true, c: true });
      }
    },
    merge_symbols: (dst, src) => {
      const sc0 = clsOf(src);
      if (sc0 >= 0) return;
      const tc0 = clsOf(dst);
      if (tc0 >= 0) {
        const oo = toJS(src);
        if (oo != null) for (const sy of Object.getOwnPropertySymbols(oo)) {
          if (!Object.prototype.propertyIsEnumerable.call(oo, sy)) continue;
          clsAssignKey(dst, sy, ret(oo[sy]));
        }
        return;
      }
      const ud = BigInt.asUintN(64, dst), us = BigInt.asUintN(64, src);
      const hd = ud >> 48n, hs = us >> 48n;
      const dof = Number(ud & MASK32), sof = Number(us & MASK32);
      const pairs = [];
      if ((hs === TAG_HI && sof >= 8) || hs === INST_HI) {
        syncSym();
        const m = symProps.get(sof);
        if (m) for (const sy of m.keys()) {
          const st = symPropState(sof, sy, hs === INST_HI);
          if (!st.exists || !st.e) continue;
          let tv;
          if (st.isAcc) {
            if (st.g === undefined) tv = TAG;
            else {
              const ug = BigInt.asUintN(64, st.g);
              tv = (ug >> 48n) === CLO_HI ? closureCall(st.g, TAG, TAG, TAG, TAG, undefined, src)
                : ret(handles[idxOf(st.g)].call(toJS(src)));
            }
          } else tv = st.rec.v;
          pairs.push([sy, tv]);
        }
      } else {
        const o = toJS(src);
        if (o && (typeof o === "object" || typeof o === "function")) {
          for (const sy of Object.getOwnPropertySymbols(o))
            if (Object.prototype.propertyIsEnumerable.call(o, sy)) pairs.push([sy, bitsOf(o[sy])]);
        }
      }
      if ((hd === TAG_HI && dof >= 8) || hd === INST_HI) {
        syncSym();
        const m = symBucket(dof);
        for (const [sy, tv] of pairs) m.set(sy, { kind: "data", v: tv, w: true, e: true, c: true });
      } else if (hd === HOST_HI) {
        const t = handles[dof];
        if (t && (typeof t === "object" || typeof t === "function"))
          for (const [sy, tv] of pairs) t[sy] = toJS(tv);
      }
    },
    // 动态键取值/赋值 o[k]：POJO/实例按字段名表（fieldEntries）定位；宿主对象直接索引；数组/字符串走 toJS。
    get_index: (o, k) => {
      const u = BigInt.asUintN(64, o), hi = u >> 48n, off = Number(u & MASK32);
      if (hi === TAG_HI || hi === INST_HI) {
        if (off < 8) return handles[off];
        { const kk = toJS(k); if (typeof kk === "symbol") {
          const st = symPropState(off, kk, hi === INST_HI);
          if (st.exists) {
            if (st.isAcc) {
              if (st.g === undefined) return TAG;
              const ug = BigInt.asUintN(64, st.g);
              return (ug >> 48n) === CLO_HI ? closureCall(st.g, TAG, TAG, TAG, TAG, undefined, o) : ret(handles[idxOf(st.g)].call(toJS(o)));
            }
            return st.rec.v;
          }
          if (hi === INST_HI && mem && classMeta) {
            const sn = symMetaName(kk);
            if (sn) {
              const clsId = new DataView(mem.buffer).getInt32(off, true);
              let c = classMeta[clsId];
              while (c) {
                const g = own(c.getters, sn);
                if (g) { if (g.usesArgs && exportsRef.qzs_setargs) exportsRef.qzs_setargs(arrWriteback([])); return exportsRef[g.name](o, TAG, TAG, TAG, TAG); }
                c = chainNext(c);
              }
              const ctor0 = classObjImpl(clsId);
              if (ctor0 && ctor0.prototype) {
                const d = findProtoDesc(ctor0.prototype, kk);
                if (d) return readProtoDesc(d, o);
              }
            }
          }
          return TAG;
        } }
        const name = String(toJS(k));
        { syncDynAcc(); const acc = dynAcc.get(off + "|" + name);
          if (acc) { if (acc.g === undefined) return TAG;
            const ug = BigInt.asUintN(64, acc.g);
            return (ug >> 48n) === CLO_HI ? closureCall(acc.g, TAG, TAG, TAG, TAG, undefined, o) : ret(handles[idxOf(acc.g)].call(toJS(o))); } }
        if (name === "stack" && errStackActive(off, hi === INST_HI)) return errStackGetTagged(off, hi === INST_HI);
        const e = fieldEntries.find(([n]) => n === name);
        if (!e || !mem) { syncExtras(); const x = extras.get(off + "|" + name); return x === undefined ? TAG : x; }
        return new DataView(mem.buffer).getBigInt64(off + e[1], true);
      }
      if (hi === HOST_HI) {
        const cid0 = clsOf(o);
        if (cid0 >= 0) {
          const kv = toJS(k), nm = clsNameOfKey(kv);
          if (nm === null) return TAG;
          const gr = clsGet(cid0, nm, cid0); return gr === null ? TAG : gr;
        }
        return ret(handles[off][toJS(k)]);
      }
      if (hi === 0x7ffbn && typeof toJS(k) === "string") { const am = arrMeta.get(off); const kk = toJS(k); if (am && Object.prototype.hasOwnProperty.call(am, kk)) return ret(am[kk]); }
      return ret(toJS(o)[toJS(k)]);
    },


    // 插入序登记（程序观察键序时才由产物调用）：Object.keys/for-in/JSON.stringify/对象展开 依赖插入序
    // 键序登记（strId 版）：start 段 mem 未绑定时亦可用（模块级对象键序）
    order_note: (v, sid) => {
      const u = BigInt.asUintN(64, v); const hi = u >> 48n;
      if (!((hi === TAG_HI && Number(u & MASK32) >= 8) || hi === INST_HI)) return;
      const name = strings[sid];
      if (typeof name !== "string" || name.charCodeAt(0) === 35) return;
      syncOrder(); const off = Number(u & MASK32); let l = orderMap.get(off);
      if (!l) { l = []; orderMap.set(off, l); }
      if (l.indexOf(name) < 0) l.push(name);
    },
    field_order: (v, nameHandle) => {
      if (!mem) return;   // start 段 mem 未绑定（模块级对象键序走 qz.order_note）
      const u = BigInt.asUintN(64, v), hi = u >> 48n;
      if (!((hi === TAG_HI && Number(u & MASK32) >= 8) || hi === INST_HI)) return;
      syncOrder(); const off = Number(u & MASK32); let l = orderMap.get(off);
      if (!l) { l = []; orderMap.set(off, l); }
      const nm = toJS(nameHandle); if (typeof nm !== "string") return;   // 符号键不进插入序（Object.keys 不含符号）
      if (l.indexOf(nm) < 0) l.push(nm);
    },
    field_order_del: (v, nameHandle) => {           // delete o.k → 从插入序名单移除
      const u = BigInt.asUintN(64, v), hi = u >> 48n;
      if (!((hi === TAG_HI && Number(u & MASK32) >= 8) || hi === INST_HI)) return;
      syncOrder(); const nm = toJS(nameHandle); if (typeof nm !== "string") return;
      const l = orderMap.get(Number(u & MASK32)); if (!l) return;
      const ix = l.indexOf(nm); if (ix >= 0) l.splice(ix, 1);
    },
    field_non_enum: (v, sid) => {                 // 非枚举自有字段（Error message/cause）
      const u = BigInt.asUintN(64, v), hi = u >> 48n;
      if (!((hi === TAG_HI && Number(u & MASK32) >= 8) || hi === INST_HI)) return;
      const nm = strings[sid]; if (typeof nm !== "string") return;
      syncNonEnum(bumpRef ? Number(bumpRef.value) : -1);
      nonEnum.set(Number(u & MASK32) + "|" + nm, true);
    },
    field_order_lit: (v, sid) => {                 // 编译期常量名单（\u0000 分隔，i32 字符串 id）
      const u = BigInt.asUintN(64, v), hi = u >> 48n;
      if (!((hi === TAG_HI && Number(u & MASK32) >= 8) || hi === INST_HI)) return;
      syncOrder(); const off = Number(u & MASK32); let l = orderMap.get(off);
      if (!l) { l = []; orderMap.set(off, l); }
      for (const nm of strings[sid].split("\u0000")) { if (nm && l.indexOf(nm) < 0) l.push(nm); }
    },
    // delete o.k：宿主对象真删（原型链可继续透出）；POJO/实例 → 槽写 undefined sentinel（等价删除）
    prop_delete: (recv, id) => {
      const name = strings[id];
      const u = BigInt.asUintN(64, recv), hi = u >> 48n;
      let ok = true;
      if (hi === HOST_HI) {
        const cid0 = clsOf(recv);
        if (cid0 >= 0) { clsDelete(cid0, name, true); return; }
        const o = handles[idxOf(recv)];
        if (o !== null && typeof o === "object") {
          const d = Object.getOwnPropertyDescriptor(o, name);
          if (d && d.configurable === false) { throwValue(new TypeError("Cannot delete property '" + name + "' of object")); return; }
          delete o[name];
        }
      } else if ((hi === TAG_HI && idxOf(recv) >= 8) || hi === INST_HI) ok = deleteMemProp(idxOf(recv), name, hi === INST_HI);
      if (!ok) return;
      syncOrder(); { const l = orderMap.get(idxOf(recv)); if (l) { const ix = l.indexOf(name); if (ix >= 0) l.splice(ix, 1); } }
    },
    // 写前写保护检查（仅在程序使用 freeze/seal/preventExtensions 时由产物调用）：冻结/不可扩展对象写入 → 抛 TypeError
    prot_check: (v, nameId) => {
      const u = BigInt.asUintN(64, v), hi = u >> 48n;
      if ((hi === TAG_HI && Number(u & MASK32) >= 8) || hi === INST_HI) protGuard(Number(u & MASK32), strings[nameId]);
    },
    set_index: (o, k, v) => setIndexImpl(o, k, v),
    // k in o：宿主语义（POJO/实例先物化；数组/宿主对象直接 in）。
    in_op: (k, o) => {
      const cidIn = clsOf(o);
      if (cidIn >= 0) {
        const kv = toJS(k), nm = clsNameOfKey(kv);
        return boxBool(nm !== null && clsHas(cidIn, nm));
      }
      const u0 = BigInt.asUintN(64, o);
      if ((u0 >> 48n) === INST_HI && mem && classMeta) {          // 原型上的 getter/setter/方法 → JS: "v" in obj 为 true
        const key = String(toJS(k));
        let c = classMeta[new DataView(mem.buffer).getInt32(Number(u0 & MASK32), true)];
        while (c) { if (own(c.getters, key) || own(c.setters, key) || own(c.methods, key)) return boxBool(true); c = c.parent != null ? classMeta[c.parent] : null; }
      }
      const obj = toJS(o);
      const keyRaw = toJS(k);
      const key = typeof keyRaw === "string" ? keyRaw : null;
      // 类值（宿主句柄裹类构造器）：静态字段驻 wasm 内存，JS 对象上不可见 → 沿 classMeta 静态链判定。
      if (obj && typeof obj === "function" && obj.__qzClsId !== undefined && key !== null) {
        let c = classMeta && classMeta[obj.__qzClsId];
        while (c) {
          if (own(c.staticFields, key) || own(c.staticMethods, key) || own(c.staticGetters, key) || own(c.staticSetters, key)) return boxBool(true);
          c = c.parent != null ? classMeta[c.parent] : null;
        }
        // 非静态成员：回落 `key in obj` —— 持有函数固有/继承属性（name/length/prototype/apply/…）。
        return boxBool(key in obj);
      }
      // 箭头闭包无 prototype：own 属性已置 undefined 但 `in` 仍命中 → 特判对齐 V8。
      if (obj && typeof obj === "function" && obj.__qzArrow && key === "prototype") return boxBool(false);
      // null/primitive RHS raises TypeError (V8); surface via __err so the call-site catch sees it.
      try { return boxBool(keyRaw in obj); }
      catch (e) {
        // Host engine words this differently (QuickJS: "invalid 'in' operand"); reword to V8's phrasing.
        if (e instanceof TypeError) {
          const shown = obj === null ? "null" : obj === undefined ? "undefined" : String(obj);
          throwValue(new TypeError("Cannot use 'in' operator to search for '" + String(keyRaw) + "' in " + shown));
          return TAG;
        }
        throwValue(e); return TAG;
      }
    },   // tagged bool（不可经 ret：BigInt 会被当宿主句柄）
    // delete o.k：宿主对象真删；POJO/实例由 emitter 直接把槽写成 undefined sentinel（本函数仅宿主）。
    object_delete: (o, kid) => { const obj = handles[idxOf(o)]; if (obj !== null && typeof obj === "object") delete obj[strings[kid]]; },
    // 内建全局调用/常量：nameId + n(实际参数个数) + a0..a3 → 宿主 JS 内建 → ret。
    // n 由调用点编译期已知：变参函数（Math.max/min/hypot/Array.of/fromCharCode）按 n 取参，
    // 不传 undefined 占位（否则 Math.max(2,5) 会变 Math.max(2,5,undefined,…)=NaN）。
    builtin: (id, n, a0, a1, a2, a3, ovf) => {
      const name = strings[id];
      // ── 类值反射（Object/Reflect.*）──
      {
        const cid0 = clsOf(a0), cid1 = clsOf(a1), cid2 = clsOf(a2);
        if (name === "Reflect.get" && cid0 >= 0) {
          const kv = toJS(a1), nm = clsNameOfKey(kv);
          if (nm === null) return TAG;
          const rc = (n >= 3 && a2 !== undefined) ? clsOf(a2) : cid0;
          const gr = clsGet(cid0, nm, rc >= 0 ? rc : cid0);
          return gr === null ? TAG : gr;
        }
        if (name === "Reflect.set" && cid0 >= 0) {
          const kv = toJS(a1), nm = clsNameOfKey(kv);
          if (nm === null) return boxBool(false);
          const rc = (n >= 4 && a3 !== undefined) ? clsOf(a3) : cid0;
          try { return boxBool(clsSet(rc >= 0 ? rc : cid0, nm, a2, false)); } catch (_) { return boxBool(false); }
        }
        if (name === "Reflect.deleteProperty" && cid0 >= 0) {
          const kv = toJS(a1), nm = clsNameOfKey(kv);
          return boxBool(nm !== null && clsDelete(cid0, nm, false));
        }
        if (name === "Reflect.has" && cid0 >= 0) {
          const kv = toJS(a1), nm = clsNameOfKey(kv);
          return boxBool(nm !== null && clsHas(cid0, nm));
        }
        if (name === "Reflect.ownKeys" && cid0 >= 0) return ret(clsKeys(cid0, {}));
        if ((name === "Object.getOwnPropertyDescriptor" || name === "Reflect.getOwnPropertyDescriptor") && cid0 >= 0) {
          const kv = toJS(a1), nm = clsNameOfKey(kv);
          if (nm === null) return TAG;
          const d = clsDesc(cid0, nm);
          return d ? tagHandle(d) : TAG;
        }
        if (name === "Object.getOwnPropertyDescriptors" && cid0 >= 0) {
          const out = {};
          for (const key of clsKeys(cid0, {})) { const nm = clsNameOfKey(key); if (nm === null) continue; const d = clsDesc(cid0, nm); if (d) out[key] = d; }
          return tagHandle(out);
        }
        if (name === "Object.keys" && cid0 >= 0) return ret(clsKeys(cid0, { enumOnly: true, stringsOnly: true }));
        if (name === "Object.values" && cid0 >= 0) return ret(clsValuesArr(cid0, false));
        if (name === "Object.entries" && cid0 >= 0) return ret(clsValuesArr(cid0, true));
        if (name === "Object.getOwnPropertyNames" && cid0 >= 0) return ret(clsKeys(cid0, { stringsOnly: true }));
        if (name === "Object.getOwnPropertySymbols" && cid0 >= 0) return ret(clsKeys(cid0, { symbolsOnly: true }));
        if ((name === "Object.defineProperty" || name === "Reflect.defineProperty") && cid0 >= 0) {
          const isRef = name === "Reflect.defineProperty";
          const key = toJS(a1), desc = toJS(a2);
          const rc = clsDefineRaw(cid0, key, desc);
          if (rc === 0) return isRef ? boxBool(true) : a0;
          if (rc === 1 && isRef) return boxBool(false);
          const msg = rc === 2 ? (clsDescSyntaxError(desc) || "Invalid property descriptor") : ("Cannot redefine property: " + String(key));
          throwValue(new TypeError(msg));
          return isRef ? boxBool(false) : a0;
        }
        if (name === "Object.defineProperties" && cid0 >= 0) {
          const props = toJS(a1);
          if (props === null || props === undefined) { throwValue(new TypeError("Cannot convert undefined or null to object")); return a0; }
          const pkeys = Object.keys(props).concat(Object.getOwnPropertySymbols(props).filter(sy => Object.prototype.propertyIsEnumerable.call(props, sy)));
          const items = [];
          for (const key of pkeys) {
            const desc = props[key];
            const msg = clsDescSyntaxError(desc);
            if (msg) { throwValue(new TypeError(msg)); return a0; }
            items.push([key, desc]);
          }
          for (const [key, desc] of items) {
            const rc = clsDefineRaw(cid0, key, desc);
            if (rc) { throwValue(new TypeError(rc === 2 ? (clsDescSyntaxError(desc) || "Invalid property descriptor") : ("Cannot define property: " + String(key)))); return a0; }
          }
          return a0;
        }
        if (name === "Object.hasOwn" && cid0 >= 0) {
          const kv = toJS(a1), nm = clsNameOfKey(kv);
          if (nm === null) return boxBool(false);
          return boxBool(clsOwnKind(cid0, nm) !== 0);
        }
        if (name === "Object.assign" && a0 !== undefined && (cid0 >= 0 || [a1, a2, a3].some(x => clsOf(x) >= 0))) {
          const slots = [a0, a1, a2, a3].slice(0, Math.max(1, n || 1));
          for (let i = 1; i < slots.length; i++) {
            const src = slots[i]; if (src === undefined) continue;
            const sc = clsOf(src);
            if (cid0 >= 0) {
              if (sc >= 0) clsAssignInto(a0, sc);
              else { const js = toJS(src); if (js != null) clsAssignFromJS(cid0, js); }
            } else if (sc >= 0) {
              clsAssignInto(a0, sc);
            } else {
              const js = toJS(src); if (js == null) continue;
              for (const k of Object.keys(js)) clsAssignKey(a0, k, ret(js[k]));
              for (const sy of Object.getOwnPropertySymbols(js)) if (Object.prototype.propertyIsEnumerable.call(js, sy)) clsAssignKey(a0, sy, ret(js[sy]));
            }
          }
          return a0;
        }
        if (/^(Object|Reflect)\.(freeze|seal|preventExtensions|isFrozen|isSealed|isExtensible)$/.test(name) && cid0 >= 0) {
          const isReflectOp = name.startsWith("Reflect."), op = name.slice(name.indexOf(".") + 1);
          if (op === "isFrozen") return boxBool(clsIsFrozenDerived(cid0));
          if (op === "isSealed") return boxBool(clsIsSealedDerived(cid0));
          if (op === "isExtensible") return boxBool(clsIsExtensible(cid0));
          if (op === "preventExtensions") { clsPreventExtensions(cid0); return isReflectOp ? boxBool(true) : a0; }
          if (op === "freeze") { clsFreezeSeal(cid0, true); return a0; }
          clsFreezeSeal(cid0, false); return a0;
        }
        if (name === "Reflect.preventExtensions" && cid0 >= 0) { clsPreventExtensions(cid0); return boxBool(true); }
        if (name === "Reflect.isExtensible" && cid0 >= 0) return boxBool(clsIsExtensible(cid0));
      }
      if (Object.prototype.hasOwnProperty.call(BUILTIN_CONSTS, name)) return ret(BUILTIN_CONSTS[name]);
      if (name === "String" && a0 !== undefined) {                  // String(实例) → 调其 toString（JS ToPrimitive）
        const h = BigInt.asUintN(64, a0) >> 48n;
        if (h === TAG_HI || h === INST_HI) {
          const off2 = Number(BigInt.asUintN(64, a0) & MASK32);
          if (off2 >= 8 && mem) {
            const clsId = new DataView(mem.buffer).getInt32(off2, true);
            let c = classMeta && classMeta[clsId];
            while (c) {
              const m = own(c.methods, "toString");
              if (m) return exportsRef[m.name](a0, TAG, TAG, TAG, TAG);
              c = c.parent != null ? classMeta[c.parent] : null;
            }
          }
        }
      }
      // 展开实参 + 内建函数：Math.max(...a) 等
      if (name === "builtin_spread") {
        if (strings[a0] === "Object.assign") {   // >4 源（直接路径仅 4 个实参槽）：合并语义
          const srcs = (toJS(a1) || []).map(x => toJS(x));
          return ret(Object.assign({}, ...srcs));
        }
        const fn2 = BUILTIN_FNS[strings[a0]] || (BUILTIN_CTORS.has(strings[a0]) ? globalThis[strings[a0]] : undefined);
        if (typeof fn2 !== "function") throw new Error("builtin_spread: 非函数 " + strings[a0]);
        return ret(fn2.apply(null, toJS(a1)));
      }
      // Object/Reflect.freeze/seal/preventExtensions/isFrozen/isSealed/isExtensible：就地作用于 POJO/实例（旁表写保护）
      if (/^(Object|Reflect)\.(freeze|seal|preventExtensions|isFrozen|isSealed|isExtensible)$/.test(name) && a0 !== undefined) {
        const h = BigInt.asUintN(64, a0) >> 48n, off0 = Number(BigInt.asUintN(64, a0) & MASK32);
        const isReflectOp = name.startsWith("Reflect.");
        if (isReflectOp && name !== "Reflect.isExtensible" && name !== "Reflect.preventExtensions") {
          // Reflect 只有 isExtensible/preventExtensions；其余落到通用反射路径
        } else if ((h === TAG_HI && off0 >= 8) || h === INST_HI) {
          syncProt();
          const op2 = name.slice(name.indexOf(".") + 1), inst0 = h === INST_HI;
          if (op2 === "isFrozen") return boxBool(pojoIsSealedOrFrozen(off0, inst0, true));
          if (op2 === "isSealed") return boxBool(pojoIsSealedOrFrozen(off0, inst0, false));
          if (op2 === "isExtensible") return boxBool(!(frozen.has(off0) || sealed.has(off0) || nonExt.has(off0)));
          if (op2 === "preventExtensions" && isReflectOp) { nonExt.add(off0); return boxBool(true); }
          if (op2 === "freeze") { frozen.add(off0); sealed.add(off0); nonExt.add(off0); markAllProps(off0, false, false, inst0); return a0; }   // 既有属性：writable/configurable = false
          if (op2 === "seal") { sealed.add(off0); nonExt.add(off0); markAllProps(off0, undefined, false, inst0); return a0; }                     // 既有属性：configurable = false
          nonExt.add(off0); return a0;
        }
      }
      // Object.defineProperties(target, props)：对 POJO/实例就地注册（与 defineProperty 同路径；此前走原生物化副本 → getOwnPropertyNames 静默漏报）
      if (name === "Object.defineProperties" && a0 !== undefined) {
        const hD = BigInt.asUintN(64, a0) >> 48n, offD = Number(BigInt.asUintN(64, a0) & MASK32);
        if ((hD === TAG_HI && offD >= 8) || hD === INST_HI) {
          const props = toJS(a1);
          if (props === null || props === undefined) { throwValue(new TypeError("Cannot convert undefined or null to object")); return a0; }
          const items = [];
          const pkeys = Object.keys(props).concat(Object.getOwnPropertySymbols(props).filter(sy => Object.prototype.propertyIsEnumerable.call(props, sy)));
          for (const key of pkeys) {
            const desc = props[key];
            if (!validatePropDesc(offD, key, desc, hD === INST_HI)) { throwValue(new TypeError("Object.defineProperties failed")); return a0; }
            items.push([key, desc]);
          }
          for (const [key, desc] of items) {
            if ("get" in desc || "set" in desc) { applyAccessorDesc(offD, key, desc, hD === INST_HI); continue; }
            if ("value" in desc || "writable" in desc) { applyValueDesc(offD, key, desc, hD === INST_HI); continue; }
            applyGenericDesc(offD, key, desc, hD === INST_HI);
          }
          return a0;
        }
        if (hD === HOST_HI) { Object.defineProperties(handles[offD], toJS(a1)); return a0; }
      }
      // Object.defineProperty(target, key, desc)：就地定义；enumerable:false 记入 nonEnum（物化/keys 跳过）
      if (name === "Object.defineProperty" && a0 !== undefined) {
        const h = BigInt.asUintN(64, a0) >> 48n, off0 = Number(BigInt.asUintN(64, a0) & MASK32);
        const key = toJS(a1), desc = toJS(a2);
        if ((h === TAG_HI && off0 >= 8) || h === INST_HI || h === HOST_HI) {
          if (h === HOST_HI) { Object.defineProperty(handles[off0], key, desc); return a0; }
          if (!validatePropDesc(off0, key, desc, h === INST_HI)) { throwValue(new TypeError("Object.defineProperty failed")); return a0; }
          if ("get" in desc || "set" in desc) { applyAccessorDesc(off0, key, desc, h === INST_HI); return a0; }
          if ("value" in desc || "writable" in desc) { applyValueDesc(off0, key, desc, h === INST_HI); return a0; }
          applyGenericDesc(off0, key, desc, h === INST_HI);
          return a0;
        }
      }
      // Reflect.defineProperty(target, key, desc)：POJO/实例走与 Object.defineProperty 相同的就地路径
      if (name === "Reflect.defineProperty" && a0 !== undefined) {
        const hR = BigInt.asUintN(64, a0) >> 48n, offR = Number(BigInt.asUintN(64, a0) & MASK32);
        if ((hR === TAG_HI && offR >= 8) || hR === INST_HI) {
          const key = toJS(a1), desc = toJS(a2);
          if (!validatePropDesc(offR, key, desc, hR === INST_HI)) return boxBool(false);
          if ("get" in desc || "set" in desc) applyAccessorDesc(offR, key, desc, hR === INST_HI);
          else if ("value" in desc || "writable" in desc) applyValueDesc(offR, key, desc, hR === INST_HI);
          else applyGenericDesc(offR, key, desc, hR === INST_HI);
          return boxBool(true);
        }
      }
      // Object/Reflect.getOwnPropertyDescriptor(o, k)：POJO/实例 → 组装描述符（含 writable/configurable/enumerable）
      if ((name === "Object.getOwnPropertyDescriptor" || name === "Reflect.getOwnPropertyDescriptor") && a0 !== undefined) {
        const h0 = BigInt.asUintN(64, a0) >> 48n, off0 = Number(BigInt.asUintN(64, a0) & MASK32);
        if ((h0 === TAG_HI && off0 >= 8) || h0 === INST_HI) {
          const raw0 = toJS(a1);
          if (typeof raw0 === "symbol") {
            const st = symPropState(off0, raw0, h0 === INST_HI);
            if (!st.exists) return TAG;
            if (st.isAcc) return tagHandle({ get: accHandleFn(st.g), set: accHandleFn(st.s), enumerable: st.e, configurable: st.c });
            return tagHandle({ value: st.value, writable: st.w, enumerable: st.e, configurable: st.c });
          }
          const key = String(raw0);
          if (key === "stack" && errStackActive(off0, h0 === INST_HI)) {
            const st0 = errStackGetState(off0);
            return tagHandle({ get: () => toJS(errStackGetTagged(off0, true)), set: (v) => { errStackSetTagged(off0, ret(v), true); }, enumerable: !!st0.enumerable, configurable: !!st0.configurable });
          }
          syncDynAcc();
          { const acc0 = dynAcc.get(off0 + "|" + key);
            if (acc0) {
              syncPropFlags(); syncNonEnum(bumpRef ? Number(bumpRef.value) : -1);
              const fl0 = propFlags.get(off0 + "|" + key) || {};
              return tagHandle({ get: accHandleFn(acc0.g), set: accHandleFn(acc0.s), enumerable: !nonEnum.has(off0 + "|" + key), configurable: fl0.c !== false });
            } }
          const e2 = fieldEntries.find(([n]) => n === key);
          let has = false, val = undefined;
          if (e2 && mem && new DataView(mem.buffer).getInt32(off0 + 4, true) >= e2[1] + 8) {
            const raw = BigInt.asUintN(64, new DataView(mem.buffer).getBigInt64(off0 + e2[1], true));
            if (raw !== TAG) { has = true; val = toJS(raw); }
          }
          if (!has) { syncExtras(); if (extras.has(off0 + "|" + key)) { has = true; val = toJS(extras.get(off0 + "|" + key)); } }
          if (!has) { syncOrder(); const ord0 = orderMap.get(off0); if (ord0 && ord0.indexOf(key) >= 0) { has = true; val = undefined; } }   // 显式 undefined 自有属性
          if (!has) return TAG;
          syncPropFlags(); syncNonEnum(bumpRef ? Number(bumpRef.value) : -1);
          const fl = propFlags.get(off0 + "|" + key) || {};
          return tagHandle({ value: val, writable: fl.w !== false, enumerable: !nonEnum.has(off0 + "|" + key), configurable: fl.c !== false });
        }
      }
      // Object.getOwnPropertyDescriptors(o)：POJO/实例 → 逐键组装描述符（含 writable/enumerable/configurable + 访问器 get/set）
      if (name === "Object.getOwnPropertyDescriptors" && a0 !== undefined) {
        const h0 = BigInt.asUintN(64, a0) >> 48n, off0 = Number(BigInt.asUintN(64, a0) & MASK32);
        if ((h0 === TAG_HI && off0 >= 8) || h0 === INST_HI) {
          syncExtras(); syncNonEnum(bumpRef ? Number(bumpRef.value) : -1); syncDynAcc(); syncPropFlags(); syncOrder();
          const ord0 = orderMap.get(off0) || [];
          const dv2 = mem ? new DataView(mem.buffer) : null;
          const size2 = dv2 ? dv2.getInt32(off0 + 4, true) : 0;
          const keys = [];
          if (errStackActive(off0, h0 === INST_HI)) keys.push("stack");
          for (const [n, idx] of fieldEntries) {
            if (idx >= size2) continue;
            if (typeof n === "string" && n.charCodeAt(0) === 35) continue;
            if (BigInt.asUintN(64, dv2.getBigInt64(off0 + idx, true)) !== TAG || ord0.indexOf(n) >= 0 || nonEnum.has(off0 + "|" + n)) keys.push(String(n));
          }
          for (const [k] of extras) { const bar = k.indexOf("|"); if (Number(k.slice(0, bar)) === off0 && keys.indexOf(k.slice(bar + 1)) < 0) keys.push(k.slice(bar + 1)); }
          for (const k of dynAcc.keys()) { const bar = k.indexOf("|"); if (Number(k.slice(0, bar)) === off0 && keys.indexOf(k.slice(bar + 1)) < 0) keys.push(k.slice(bar + 1)); }
          if (errStackIsInst(off0, h0 === INST_HI) && !errStackActive(off0, h0 === INST_HI)) { syncOrder(); const oo = orderMap.get(off0); const si = keys.indexOf("stack"); if (si >= 0 && oo && oo.indexOf("stack") > 0) { keys.splice(si, 1); keys.push("stack"); } }
          { const isIx = (k2) => /^(0|[1-9]\d*)$/.test(k2) && Number(k2) < 4294967295;
            keys.sort((a, b) => { const na = isIx(a) ? Number(a) : -1, nb = isIx(b) ? Number(b) : -1;
              if (na >= 0 && nb >= 0) return na - nb; if (na >= 0) return -1; if (nb >= 0) return 1; return 0; }); }
          const out = {};
          for (const key of keys) {
            const fl = propFlags.get(off0 + "|" + key) || {};
            if (key === "stack" && errStackActive(off0, h0 === INST_HI)) {
              const st0 = errStackGetState(off0);
              out[key] = { get: () => toJS(errStackGetTagged(off0, true)), set: (v) => { errStackSetTagged(off0, ret(v), true); }, enumerable: !!st0.enumerable, configurable: !!st0.configurable };
              continue;
            }
            const acc2 = dynAcc.get(off0 + "|" + key);
            if (acc2) {
              out[key] = { get: accHandleFn(acc2.g), set: accHandleFn(acc2.s),
                enumerable: !nonEnum.has(off0 + "|" + key), configurable: fl.c !== false };
            } else {
              let has = false, val = undefined;
              const e2 = fieldEntries.find(([n]) => n === key);
              if (e2 && dv2 && dv2.getInt32(off0 + 4, true) >= e2[1] + 8) {
                const raw = BigInt.asUintN(64, dv2.getBigInt64(off0 + e2[1], true));
                if (raw !== TAG) { has = true; val = toJS(raw); }
              }
              if (!has && extras.has(off0 + "|" + key)) { has = true; val = toJS(extras.get(off0 + "|" + key)); }
              if (!has && (ord0.indexOf(key) >= 0 || nonEnum.has(off0 + "|" + key))) has = true;
              if (!has) continue;
              out[key] = { value: val, writable: fl.w !== false, enumerable: !nonEnum.has(off0 + "|" + key), configurable: fl.c !== false };
            }
          }
          { syncSym(); const m = symProps.get(off0); if (m) for (const sy of m.keys()) {
            const st = symPropState(off0, sy, h0 === INST_HI);
            if (!st.exists) continue;
            out[sy] = st.isAcc ? { get: accHandleFn(st.g), set: accHandleFn(st.s), enumerable: st.e, configurable: st.c }
              : { value: st.value, writable: st.w, enumerable: st.e, configurable: st.c };
          } }
          return tagHandle(out);
        }
      }
      // Object.getOwnPropertyNames(o)：预登记字段（已赋值）+ extras（含非枚举）
      if (name === "Object.getOwnPropertyNames" && a0 !== undefined) {
        const h = BigInt.asUintN(64, a0) >> 48n, off0 = Number(BigInt.asUintN(64, a0) & MASK32);
        if ((h === TAG_HI && off0 >= 8) || h === INST_HI) return ret(pojoOwnStringKeys(off0, h === INST_HI));
      }
      // Reflect.has：POJO/实例 → 自有内存表 + 类原型链（含显式 undefined / 非枚举）
      if (name === "Reflect.has" && a0 !== undefined) {
        const h = BigInt.asUintN(64, a0) >> 48n, off0 = Number(BigInt.asUintN(64, a0) & MASK32);
        if ((h === TAG_HI && off0 >= 8) || h === INST_HI) {
          const inst = h === INST_HI;
          const key = toJS(a1);
          if (typeof key === "symbol") {
            if (symPropState(off0, key, inst).exists) return boxBool(true);
            if (inst && classMeta && mem) {
              const sn = symMetaName(key);
              if (sn) {
                let c = classMeta[new DataView(mem.buffer).getInt32(off0, true)];
                while (c) {
                  if (own(c.getters, sn) || own(c.setters, sn) || own(c.methods, sn)) return boxBool(true);
                  c = chainNext(c);
                }
              }
            }
            return boxBool(false);
          }
          const name2 = String(key);
          const st = hostPropState(off0, name2, inst);
          if (st && st.exists) return boxBool(true);
          if (inst && classMeta && mem) {
            const clsId = new DataView(mem.buffer).getInt32(off0, true);
            if (name2 === "constructor") return boxBool(true);
            let c = classMeta[clsId];
            while (c) {
              if (own(c.getters, name2) || own(c.setters, name2) || own(c.methods, name2)) return boxBool(true);
              c = chainNext(c);
            }
            const ebp = classMeta[clsId] && classMeta[clsId].builtinParent;
            if (ebp === "Error" && (name2 === "name" || name2 === "message")) return boxBool(true);
          }
          return boxBool(name2 in Object.prototype);
        }
      }
      // Reflect.ownKeys：POJO/实例 → 真实自有字符串键 + 符号键（避免物化注入合成 hook）
      if (name === "Reflect.ownKeys" && a0 !== undefined) {
        const h = BigInt.asUintN(64, a0) >> 48n, off0 = Number(BigInt.asUintN(64, a0) & MASK32);
        if ((h === TAG_HI && off0 >= 8) || h === INST_HI) {
          const strKeys = pojoOwnStringKeys(off0, h === INST_HI);
          syncSym();
          const mSym = symProps.get(off0);
          const symKeys = [];
          if (mSym) for (const sy of mSym.keys()) { if (symPropState(off0, sy, h === INST_HI).exists) symKeys.push(sy); }
          return ret(strKeys.concat(symKeys));
        }
      }
      // Reflect.get：宿主对象自有访问器 + 自定义 receiver → 直接按原始 receiver 调闭包
      if (name === "Reflect.get" && a0 !== undefined && (BigInt.asUintN(64, a0) >> 48n) === HOST_HI && n >= 3) {
        const obj = handles[idxOf(a0)], key = toJS(a1);
        if (obj && typeof obj === "object") {
          const d = Object.getOwnPropertyDescriptor(obj, key);
          if (d && d.get) {
            if (d.get.__qzClo !== undefined) return closureCall(d.get.__qzClo, TAG, TAG, TAG, TAG, undefined, a2);
            return ret(d.get.call(toJS(a2)));
          }
        }
      }
      // Reflect.set / Reflect.deleteProperty：目标为 POJO/实例 → 就地改（物化副本无效）
      if ((name === "Reflect.set" || name === "Reflect.deleteProperty") && a0 !== undefined) {
        const h0 = BigInt.asUintN(64, a0) >> 48n, off0 = Number(BigInt.asUintN(64, a0) & MASK32);
        if ((h0 === TAG_HI && off0 >= 8) || h0 === INST_HI) {
          if (name === "Reflect.set") return boxBool(reflectSetMem(a0, a1, bitsOf(toJS(a2)), n >= 4, a3));
          return boxBool(reflectDeleteMem(a0, a1));
        }
        if (name === "Reflect.set" && h0 === HOST_HI) {
          const obj = handles[off0], key = toJS(a1);
          if (obj && typeof obj === "object") {
            const d = Object.getOwnPropertyDescriptor(obj, key);
            if (d && d.set) {
              if (d.set.__qzClo !== undefined) closureCall(d.set.__qzClo, a2, TAG, TAG, TAG, undefined, n >= 4 ? a3 : a0);
              else d.set.call(toJS(n >= 4 ? a3 : a0), toJS(a2));
              return boxBool(true);
            }
            if (d && (("get" in d) || !d.writable)) return boxBool(false);
            if (n >= 4) {
              if (!d && !Object.isExtensible(obj)) return boxBool(false);
              return boxBool(defineDataOnReceiver(a3, key, bitsOf(toJS(a2))));
            }
          }
        }
        if (h0 === 0x7ffbn) {
          if (name === "Reflect.set" && n < 4) {
            const kk = toJS(a1);
            if (typeof kk === "string") setIndexImpl(a0, a1, a2);
            else if (typeof kk === "number") {
              const arr = arrRead(a0);
              const i2 = Number(kk);
              while (arr.length <= i2) arr.push(undefined);
              arr[i2] = toJS(a2);
              arrSetInPlace(a0, arr);
            } else {
              const arr = arrRead(a0);
              arr[kk] = toJS(a2);
              arrSetInPlace(a0, arr);
            }
            return boxBool(true);
          }
          if (name === "Reflect.deleteProperty") {
            const kk = toJS(a1);
            if (typeof kk === "string" || typeof kk === "number" || typeof kk === "symbol") {
              const arr = arrRead(a0);
              const ok = delete arr[kk];
              arrSetInPlace(a0, arr);
              return boxBool(!!ok);
            }
          }
        }
      }
      if (name === "Reflect.construct" && a0 !== undefined) {   // Reflect.construct(用户类, argsArray) → wasm 实例
        if ((BigInt.asUintN(64, a0) >> 48n) === HOST_HI) {
          const cobj = handles[idxOf(a0)];
          const cid = cobj && cobj.__qzClsId;
          if (cid !== undefined) return buildInstance(cid, toJS(a1) || []);
        }
      }
      // Object.keys/values/entries/getOwnPropertyNames(wasm 数组)：索引键（0..len-1，升序）+ 自定义字符串键（插入序）
      if ((name === "Object.keys" || name === "Object.values" || name === "Object.entries" || name === "Object.getOwnPropertyNames")
          && a0 !== undefined && (BigInt.asUintN(64, a0) >> 48n) === 0x7ffbn) {
        const offA = Number(BigInt.asUintN(64, a0) & MASK32);
        const dvA = mem ? new DataView(mem.buffer) : null;
        const lenA = dvA ? dvA.getInt32(offA, true) : 0;
        const dataA = dvA ? dvA.getInt32(offA + 8, true) : 0;
        const keysA = [];
        const elemA = (i) => (dvA && dataA) ? dvA.getBigInt64(dataA + i * 8, true) : TAG;
        for (let i = 0; i < lenA; i++) {                       // 稀疏：洞不计入 Object.keys/values/entries
          const raw = elemA(i);
          if (BigInt.asUintN(64, raw) === HOLE) { if (name === "Object.getOwnPropertyNames") keysA.push(String(i)); continue; }
          keysA.push(String(i));
        }
        const enm = [];
        for (const k of keysA) enm.push(k);
        syncArrMeta(); syncOrder();
        const amA = arrMeta.get(offA);
        const ck = amA ? Object.keys(amA) : [];
        for (const k of ck) if (enm.indexOf(k) < 0) enm.push(k);
        if (name === "Object.getOwnPropertyNames") { enm.push("length"); return ret(enm); }
        const keysOut = enm;
        const valA = (k) => /^\d+$/.test(k) ? toJS(elemA(Number(k))) : (amA ? amA[k] : undefined);
        if (name === "Object.keys") return ret(keysOut);
        if (name === "Object.values") return ret(keysOut.map(valA));
        return ret(keysOut.map(k => [k, valA(k)]));
      }
      if (name === "Object.assign" && a0 !== undefined) {          // 就地合并（POJO/实例为目标）并返回目标句柄
        const h = BigInt.asUintN(64, a0) >> 48n;
        const off0 = Number(BigInt.asUintN(64, a0) & MASK32);
        if ((h === TAG_HI && off0 >= 8) || h === INST_HI || h === HOST_HI) {
          syncOrder();
          let dl0 = orderMap.get(off0); if (!dl0) { dl0 = []; orderMap.set(off0, dl0); }   // JS：已存在键保持原位、新键追加（此前不登记 → 物化退化为槽序）
          for (const src of [a1, a2, a3].filter(givenSlot)) {
            const o = toJS(src);
            if (o == null) continue;
            for (const k of Object.keys(o)) {
              if (dl0.indexOf(k) < 0) dl0.push(k);
              if (h === HOST_HI) { handles[off0][k] = o[k]; continue; }
              const e2 = fieldEntries.find(([n]) => n === k);
              const v = bitsOf(o[k]);
              if (e2 && mem && new DataView(mem.buffer).getInt32(off0 + 4, true) >= e2[1] + 8) new DataView(mem.buffer).setBigInt64(off0 + e2[1], v, true);
              else { syncExtras(); extras.set(off0 + "|" + k, v); }
            }
            for (const sy of Object.getOwnPropertySymbols(o)) {
              if (!Object.prototype.propertyIsEnumerable.call(o, sy)) continue;
              if (h === HOST_HI) { handles[off0][sy] = o[sy]; continue; }
              setIndexImpl(a0, tagHandle(sy), bitsOf(o[sy]));
            }
          }
          return a0;
        }
      }
      try {
      // 宿主句柄原样参与的对象内省（物化会丢原型/附加属性）
      if (/^Object\.(getPrototypeOf|setPrototypeOf|getOwnPropertyDescriptor|getOwnPropertyDescriptors|create)$/.test(name) && a0 !== undefined
          && BigInt.asUintN(64, a0) >> 48n === HOST_HI) {
        const o0 = handles[idxOf(a0)], fn0 = BUILTIN_FNS[name];
        if (name === "Object.create") return ret(Object.create(o0, a1 !== undefined ? toJS(a1) : undefined));
        if (name === "Object.setPrototypeOf") { Object.setPrototypeOf(o0, toJS(a1)); return a0; }
        if (name === "Object.getPrototypeOf") return ret(Object.getPrototypeOf(o0));
        if (name === "Object.getOwnPropertyDescriptor") return ret(Object.getOwnPropertyDescriptor(o0, toJS(a1)));
        return ret(Object.getOwnPropertyDescriptors(o0));
      }
      let fn = BUILTIN_FNS[name] || (BUILTIN_CTORS.has(name) ? globalThis[name] : undefined);
      if (fn === undefined && typeof globalThis[name] === "function") fn = globalThis[name];   // 内建全局函数作调用（Symbol/BigInt/Reflect/…）
      let recv;                                                             // 点号成员的接收者（静态方法要求 this = 父对象）
      if (fn === undefined && name.indexOf(".") > 0) {                       // 点号成员（Symbol.for / Reflect.has / Number.isInteger…）
        const segs = name.split(".");
        let cur = globalThis;
        for (let i = 0; i < segs.length - 1; i++) { cur = cur == null ? undefined : cur[segs[i]]; }
        recv = cur;
        fn = cur == null ? undefined : cur[segs[segs.length - 1]];
      }
      let arity = 0;                                  // 表项 [fn, arity] = 固定元数（调用点按此裁剪实参）
      if (Array.isArray(fn)) { arity = fn[1]; fn = fn[0]; }
      if (typeof fn !== "function") throw new Error("qz.builtin 未实现: " + name);
      let flat = [a0, a1, a2, a3];
      if (ovf !== undefined && ovf !== TAG) flat = flat.concat((toJS(ovf) || []).slice(1).map(bitsOf));   // ovf[0] = 实参 3（已在 a3）
      const args = flat.slice(0, arity || n).map(toJS);
      if (BUILTIN_REQUIRE_NEW.has(name)) {
        // 规范：这些构造器无 [[Call]]。产物里 `qz.builtin(name, …)` 只对应普通调用
        // （new 形态走 qz.new_builtin）→ 一律 TypeError，不得静默构造。
        throw new TypeError("Constructor " + name + " requires 'new'");
      }
      // 普通调用按各自 [[Call]]：Date(x) 产字符串；Error/RegExp/Array 的 [[Call]] 等价 construct。
      // 结果经 ret → 对象落宿主句柄表（两档同形，方法/属性走真 JS 对象路径）。
      return ret(fn.apply(recv, args));
      } catch (e) {
        const msg = e && e.message ? String(e.message) : "";
        if (!(e instanceof Error) || /^(qz\.|builtin_spread|未定义)/.test(msg)) throw e;
        throwValue(e);        // JSON.stringify 循环引用等 → 设 __err，调用点的 _emitErrCheck 转入 catch
        return TAG;
      }
    },
    // 位运算：BIG（BigInt）→ 精确 JS 位语义（无截断；混合 BigInt×number 由原生 op 抛 TypeError）；数字走 ToInt32/f64。
    band: (a, b) => (isBigH(a) || isBigH(b)) ? ret(toJS(a) & toJS(b)) : box((toJS(a) | 0) & (toJS(b) | 0)),
    bor:  (a, b) => (isBigH(a) || isBigH(b)) ? ret(toJS(a) | toJS(b)) : box((toJS(a) | 0) | (toJS(b) | 0)),
    bxor: (a, b) => (isBigH(a) || isBigH(b)) ? ret(toJS(a) ^ toJS(b)) : box((toJS(a) | 0) ^ (toJS(b) | 0)),
    shl:  (a, b) => (isBigH(a) || isBigH(b)) ? ret(toJS(a) << toJS(b)) : box((toJS(a) | 0) << ((toJS(b) | 0) & 31)),
    shr:  (a, b) => (isBigH(a) || isBigH(b)) ? ret(toJS(a) >> toJS(b)) : box((toJS(a) | 0) >> ((toJS(b) | 0) & 31)),
    ushr: (a, b) => (isBigH(a) || isBigH(b)) ? ret(toJS(a) >>> toJS(b)) : box((toJS(a) | 0) >>> ((toJS(b) | 0) & 31)),
    lt:   (a, b) => bool(toJS(a) < toJS(b)),
    gt:   (a, b) => bool(toJS(a) > toJS(b)),
    le:   (a, b) => bool(toJS(a) <= toJS(b)),
    ge:   (a, b) => bool(toJS(a) >= toJS(b)),
    // == / === 对「对象类句柄」（POJO 0x7FF9|off≥8、实例 0x7FFE、宿主 0x7FFD）按 (tag|off) 身份比较
    // （物化对象每次新建，不能靠引用相等）；其余按 toJS 值比较（宽松 == 另走 qz.eq）。
    seq:  (a, b) => {
      const ua = BigInt.asUintN(64, a), ub = BigInt.asUintN(64, b);
      const oa = isObjHandle(ua), ob = isObjHandle(ub);
      if (oa && ob && (ua >> 48n) === HOST_HI && (ub >> 48n) === HOST_HI) {
          // 宿主承载值：同一 JS 值（如 Symbol.for 的结果）可能每次拿到不同句柄，
          // 按底层值的严格相等比较（对象/symbol 身份、字符串内容）。
          return bool(toJS(a) === toJS(b));
      }
      return oa || ob ? bool(oa && ob && ua === ub) : bool(toJS(a) === toJS(b));
  },
    sne:  (a, b) => { const ua = BigInt.asUintN(64, a), ub = BigInt.asUintN(64, b); const oa = isObjHandle(ua), ob = isObjHandle(ub); return oa || ob ? bool(!(oa && ob && ua === ub)) : bool(toJS(a) !== toJS(b)); },
    // 宽松相等 == / 不等 !=：JS 强制转换（ToPrimitive/ToNumber；1=="1"=true、null==undefined=true）
    eq:   (a, b) => { const ua = BigInt.asUintN(64, a), ub = BigInt.asUintN(64, b); const oa = isObjHandle(ua), ob = isObjHandle(ub); return bool(oa && ob ? ua === ub : toJS(a) == toJS(b)); },   // 两个对象 → 身份；其余走 JS 宽松相等（含对象↔原始值强转）
    ne:   (a, b) => bool(toJS(a) != toJS(b)),
    bnot: (a) => isBigH(a) ? ret(~toJS(a)) : box(~(toJS(a) | 0)),
    to_num: (a) => isBigH(a) ? throwValue(new TypeError("Cannot convert a BigInt value to a number")) : box(+toJS(a)),   // +10n → TypeError（JS）；BigInt 不可拆箱为 number
    neg: (a) => box(-toJS(a)),                          // 一元 -：ToNumber（对象 valueOf）
    // 真值判定：不经 toJS——类实例/POJO 句柄（0x7FF9|内存偏移）不在 JS handles 表中，
    // 经 toJS 会取到 undefined 而误判 falsy。按 tag 直接判：idx=0=undefined→假；其余查 handles[idx]（null→假、对象→真）。
    truthy: (v) => {
      const u = BigInt.asUintN(64, v), hi = u >> 48n;
      if (hi === TAG_HI) { const idx = Number(u & MASK32); if (idx === 0) return 0; if (idx === 1) return 0; return idx >= 8 ? 1 : (handles[idx] ? 1 : 0); }  // 0x7FF9：0=undefined/1=null→假；POJO(idx>=8)→真；其余查 handles[idx]
      if (hi === STR_HI) return strRead(v).length ? 1 : 0;          // 0x7FFA：字符串
      if (hi === 0x7ffbn) return 1;                                 // 0x7FFB：wasm 原生数组（恒真；Boolean([])=true）
      if (hi === BOOL_HI) return Number(u & 1n);                    // 0x7FFC：布尔（复用低 32 = 0/1）
      if (hi === INST_HI) return 1;                                 // 0x7FFE：类实例（恒真）
      if (hi === CLO_HI) return 1;                                  // 0x7FFF：闭包值（函数，恒真）
      if (hi === HOST_HI) return handles[idxOf(v)] ? 1 : 0;         // 0x7FFD：宿主对象（查 handles）
      return bitsToNum(v) ? 1 : 0;
    },
    // .length 宿主回退：宿主数组/宿主字符串句柄/POJO（物化后取 JS .length；无 length 字段 → undefined）
    length_of: (v) => { const x = toJS(v); return ret(x == null ? undefined : x.length); },
    take_err: () => takeErr(),
    wasm_threw: () => {},
    args_take: () => 0n,
    method_ovf_get: () => 0n,
    log:  (v) => console.log("  [qz]", typeof toJS(v) === "string" ? toJS(v) : String(toJS(v))),
    // 字符串方法：recv + 方法名 id + 2 参（undefined 句柄 = 缺省）→ 结果字符串句柄。
    str_method: (recv, mid, a0, a1) => doStrMethod(recv, mid, a0, a1),
    // 通用方法调用：字符串 → doStrMethod；数组(0x7FFB) → doArrMethod；类实例（内存 [0]=__cls id）
    // → 沿继承链查 classMeta[clsId].methods[name] 调 wasm 导出方法（self=recv, a0..a3）。
    method_call: (recv, mid, a0, a1, a2, a3, ovf) => {
      // mid 高 8 位 = 实参个数 + 1（≤4；0 = 旧约定无计数，-1 表示未知）；低 24 位 = 字符串 id。
      const enc = (mid >>> 24) & 0xff;
      const argc = enc ? enc - 1 : -1;
      mid = mid & 0xffffff;
      if (BigInt.asUintN(64, recv) >> 48n === BOOL_HI) {   // 布尔装箱：toString/valueOf（数字分支按 f64 位解析会得 NaN）
        const bv = (BigInt(recv) & 1n) === 1n;
        if (strings[mid] === "toString" || strings[mid] === "valueOf") return ret(bv.toString());
      }
      try {
      if (isStrH(recv)) return doStrMethod(recv, mid, a0, a1, a2, a3, argc);
      if (isArrH(recv)) return doArrMethod(recv, mid, a0, a1, a2, a3, (ovf === undefined || ovf === TAG) ? [] : (toJS(ovf) || []).slice(1), argc);
      const name = strings[mid];
      if (isBigH(recv)) {                                    // BigInt：toString([radix]) / valueOf；其余 → TypeError（JS）
        const bv = handles[idxOf(recv)];
        if (name === "toString") { const rx = toJS(a0); return ret(bv.toString(rx === undefined ? undefined : Number(rx))); }
        if (name === "valueOf") return recv;
        throwValue(new TypeError("BigInt." + name + " is not a function"));
        return TAG;
      }
      if ((BigInt.asUintN(64, recv) >> 48n) === CLO_HI && (name === "toString" || name === "valueOf")) {
        const dv4 = mem ? new DataView(mem.buffer) : null;
        const off4 = Number(BigInt.asUintN(64, recv) & MASK32);
        const nid4 = dv4 && off4 + 16 <= mem.buffer.byteLength ? dv4.getInt32(off4 + 12, true) : -1;
        const nm4 = (nid4 >= 0 && nid4 < strings.length) ? strings[nid4] : "";
        if (name === "valueOf") return recv;
        return ret("function " + (nm4 || "anonymous") + "() { [native code] }");
      }
      // 函数值接收者（闭包 0x7FFF / 宿主函数）：Function.prototype 三件套
      const hiR = BigInt.asUintN(64, recv) >> 48n;
      if (name === "call" || name === "apply" || name === "bind") {
        const rawFn = hiR === HOST_HI ? handles[idxOf(recv)] : null;
        if (hiR === CLO_HI || typeof rawFn === "function") {
          const callIt = (self2, rest) => {
            if (hiR === CLO_HI) {
              const a = [0, 1, 2, 3].map(i => rest[i] === undefined ? TAG : rest[i]);
              const ovfA = rest.length > 3 ? arrWriteback(rest.slice(3).map(toJS)) : undefined;
              return toJS(closureCall(recv, a[0], a[1], a[2], a[3], ovfA, self2 === undefined ? TAG : self2));   // receiver 走 recv（宿主按 synthThis 前置）
            }
            return rawFn.apply(thisArgOf(self2), rest.map(toJS));
          };
          // 实参 = a1..a3 + ovf[1..]（ovf[0] = 实参 3，已在 a3）
          const ovfV = (ovf === undefined || ovf === TAG) ? [] : (toJS(ovf) || []);
          const innerArgs = [a1, a2, a3].filter(givenSlot).concat(ovfV.slice(1).map(bitsOf));   // 未传的槽（TAG 填充）须滤掉，否则 bind 的预置实参会右移错位
          if (name === "call") return ret(callIt(a0, innerArgs));
          if (name === "apply") { const arr2 = (a1 === undefined || a1 === TAG) ? [] : (toJS(a1) || []).map(bitsOf); return ret(callIt(a0, arr2)); }
          // bind：返回宿主函数（thisArg 固定在前）——经 qz.call_value 可调用
          const boundSelf = a0, boundPre = innerArgs.slice();
          return tagHandle(function (...xs) { return callIt(boundSelf, boundPre.concat(xs.map(bitsOf))); });
        }
      }
      if (isHostH(recv)) {                                   // 宿主对象（JSON.parse 结果等）：调真实 JS 方法
        const obj = handles[idxOf(recv)];
        // 宿主承载的类实例（class extends 内建）：先查类方法链（自有/继承 wasm 方法）→ 命中则派发，否则落真 JS 方法（继承的内建方法）
        if (obj != null && (typeof obj === "object" || typeof obj === "function")) {
          let pp = Object.getPrototypeOf(obj), hClsId = -1;
          while (pp && hClsId < 0) { const cns = pp.constructor; if (cns && typeof cns.__qzClsId === "number") hClsId = cns.__qzClsId; pp = Object.getPrototypeOf(pp); }
          if (hClsId >= 0) {
            let cc = classMeta && classMeta[hClsId];
            while (cc) {
              const m = own(cc.methods, name);
              if (m && exportsRef && typeof exportsRef[m.name] === "function") return dispatchMethCls(exportsRef[m.name], m, recv, a0, a1, a2, a3, ovf);
              cc = chainNext(cc);
            }
          }
        }
        const fnH = obj == null ? undefined : obj[name];
        if (typeof fnH === "bigint" && (BigInt.asUintN(64, fnH) >> 48n) === CLO_HI) {   // 属性上是闭包值（wasm 函数）→ 调用并传 receiver（JS 语义：obj.m() 的 this = obj）
          const as2 = [a0, a1, a2, a3];
          const ex2 = (ovf === undefined || ovf === TAG) ? [] : (toJS(ovf) || []);
          const ovfA2 = ex2.length > 1 ? arrWriteback(ex2.slice(1).map(toJS)) : undefined;
          return ret(closureCall(fnH, as2[0], as2[1], as2[2], as2[3], ovfA2, recv));
        }
        const fn = fnH;
        if (typeof fn !== "function") { throwValue(new TypeError(name + " is not a function")); return TAG; }   // JS 语义（可捕获；此前内部 loud 不可捕获）
        const as = [a0, a1, a2, a3].map(toJS);
        if (ovf !== undefined && ovf !== TAG) as.push(...(toJS(ovf) || []).slice(1));   // ovf[0] = 实参 3（已在 a3）；其余接在 4 槽之后（rest/>4 形参）
        while (as.length && as[as.length - 1] === undefined) as.pop();   // 未传实参必须省略（否则 setFullYear(2021,undefined) → Invalid Date）
        return ret(fn.apply(obj, as));
      }
      // POJO/实例：Object.prototype 内建方法（hasOwnProperty / toString / valueOf …）
      {
        const h0 = BigInt.asUintN(64, recv) >> 48n;
        const off0 = Number(BigInt.asUintN(64, recv) & MASK32);
        if ((h0 === TAG_HI && off0 >= 8) || h0 === INST_HI) {
          if (name === "hasOwnProperty") {
            const key = String(toJS(a0));
            if (key === "stack" && errStackActive(off0, h0 === INST_HI)) return boxBool(true);
            const e2 = fieldEntries.find(([n]) => n === key);
            if (e2 && mem && new DataView(mem.buffer).getInt32(off0 + 4, true) >= e2[1] + 8) {
              const v = new DataView(mem.buffer).getBigInt64(off0 + e2[1], true);
              if (BigInt.asUintN(64, v) !== TAG) return boxBool(true);
            }
            syncExtras(); syncDynAcc(); syncOrder();
            {   // defineProperty 定义的访问器（dynAcc）与插入序表（orderMap）里的键也是自有属性（此前只查内存槽 → 静默漏报）
              if (extras.has(off0 + "|" + key) || dynAcc.has(off0 + "|" + key)) return boxBool(true);
              const ord0 = orderMap.get(off0);
              if (ord0 && ord0.indexOf(key) >= 0) return boxBool(true);
            }
            return boxBool(extras.has(off0 + "|" + key));
          }
          if (name === "toString" || name === "toLocaleString" || name === "valueOf") {
            // 类/原型链上若自定义了同名方法 → 不套用 Object.prototype 默认值（否则静默遮蔽类方法）
            let cid0 = h0 === INST_HI && mem ? new DataView(mem.buffer).getInt32(off0, true) : -1;
            let cc0 = cid0 >= 0 && classMeta ? classMeta[cid0] : null;
            let hasOwnM = false;
            while (cc0) { if (own(cc0.methods, name)) { hasOwnM = true; break; } cc0 = chainNext(cc0); }
            if (!hasOwnM) {   // 无类自定义方法 → 按真实 JS 原型链（Error.prototype.toString → "Name: msg"；带 Symbol.toStringTag → "[object Tag]"）
              try {
                const oo0 = toJS(recv);
                const fn0 = oo0 == null ? null : oo0[name];
                if (typeof fn0 === "function") return ret(fn0.call(oo0));
              } catch (_) {}
              return ret("[object Object]");
            }
            let cc1 = cid0 >= 0 ? classMeta[cid0] : null, mOwner = null;      // 类自定义同名方法 → 直接派发 wasm 方法
            while (cc1) { if (own(cc1.methods, name)) { mOwner = cc1; break; } cc1 = cc1.parent != null ? classMeta[cc1.parent] : null; }
            const mm0 = mOwner && mOwner.methods[name];
            if (mm0 && exportsRef[mm0.name]) return exportsRef[mm0.name](recv, a0, a1, a2, a3);
            return ret("[object Object]");
          }
        }
      }
      // 纯数值接收者（高16位非任何句柄 tag）→ Number.prototype 方法
      {
        const vnum = bitsToNum(recv);
        if (name === "toString") return ret(vnum.toString(toJS(a0) !== undefined ? toJS(a0) : 10));
        if (name === "toFixed") return ret(vnum.toFixed(Number(toJS(a0))));
        if (name === "valueOf") return ret(vnum);
        if (name === "toLocaleString" || name === "toExponential" || name === "toPrecision") return ret(vnum[name](toJS(a0) !== undefined ? Number(toJS(a0)) : undefined));
        const hi = BigInt.asUintN(64, recv) >> 48n;
        if (hi !== TAG_HI && hi !== STR_HI && hi !== BOOL_HI
            && hi !== HOST_HI && hi !== INST_HI && hi !== 0x7ffbn) {
          const n = bitsToNum(recv);
          const g = (x) => (x === undefined ? undefined : toJS(x));
          switch (name) {
            case "toString": return ret(n.toString(g(a0) === undefined ? 10 : g(a0)));
            case "toFixed": return ret(n.toFixed(g(a0)));
            case "toPrecision": return ret(g(a0) === undefined ? n.toString() : n.toPrecision(g(a0)));
            case "toExponential": return ret(n.toExponential(g(a0)));
            case "toLocaleString": return ret(n.toLocaleString("en-US"));
            case "valueOf": return recv;
            default: throw new Error("method_call: 数值无方法 " + name);
          }
        }
      }
      const off = Number(BigInt.asUintN(64, recv) & 0xffff_ffffn);
      // POJO/实例：字段持有闭包值（0x7FFF）→ 直接调用该闭包（对象字面量里的方法 / 模块模式）
      // 字段持有宿主函数句柄（0x7FFD，如提取的类方法 `c.m` 存入字段）→ 以 recv 为 this 调用（c14 this-bind-matrix）。
      {
        const h = BigInt.asUintN(64, recv) >> 48n;
        if ((h === TAG_HI && off >= 8) || h === INST_HI) {
          const fe = fieldEntries.find(([n]) => n === name);
          if (fe && mem && new DataView(mem.buffer).getInt32(off + 4, true) >= fe[1] + 8) {
            const fv = new DataView(mem.buffer).getBigInt64(off + fe[1], true);
            const fh = BigInt.asUintN(64, fv) >> 48n;
            if (fh === CLO_HI) return closureCall(fv, a0, a1, a2, a3, ovf, recv, argc);   // 方法位置的闭包值：receiver = recv，ovf 透传（rest/>4 形参）
            if (fh === HOST_HI) {
              const f = handles[idxOf(fv)];
              if (typeof f === "function") {
                const exA = (ovf === undefined || ovf === TAG) ? [] : (toJS(ovf) || []);
                const as3 = argc >= 0 ? [a0, a1, a2, a3].slice(0, Math.min(argc, 4)).map(toJS)
                                     : [a0, a1, a2, a3].map(toJS);
                if (argc < 0) while (as3.length && as3[as3.length - 1] === undefined) as3.pop();   // 未传实参必须省略
                return ret(f.apply(toJS(recv), as3.concat(exA.slice(1))));
              }
            }
          }
        }
      }
      // 宿主对象（0x7FFD，如 matchAll 的迭代器）：按 JS 属性查方法并调用。
      // 缺省实参仍以尾部 undefined 表示（无实参个数信息），与字段分支同一约定。
      if (hiR === HOST_HI) {
        const ho = handles[off];
        const hf2 = ho == null ? undefined : ho[name];
        if (typeof hf2 === "function") {
          const as3 = [a0, a1, a2, a3].map(toJS);
          while (as3.length && as3[as3.length - 1] === undefined) as3.pop();
          const exA = (ovf === undefined || ovf === TAG) ? [] : (toJS(ovf) || []);
          return ret(hf2.apply(ho, as3.concat(exA.slice(1))));
        }
        throw new Error("method_call: 宿主对象无方法 " + name);
      }
      // 仅类实例(0x7FFE)走类方法派发：POJO(0x7FF9) 的 clsId 恒为 0，会撞第一个类的 id
      if ((BigInt.asUintN(64, recv) >> 48n) !== INST_HI) throw new Error("method_call: 无方法 " + name);
      const clsId = new DataView(mem.buffer).getInt32(off, true);   // 免 4 对齐
      {
        const ctor0 = classObjImpl(clsId);
        const proto0 = ctor0 && ctor0.prototype;
        const pd = proto0 ? findProtoDesc(proto0, protoKeyOfName(name)) : null;
        if (pd) {
          let fnVal;
          if (Object.prototype.hasOwnProperty.call(pd, "value")) fnVal = pd.value;
          else if (typeof pd.get === "function") fnVal = pd.get.call(toJS(recv));
          if (typeof fnVal === "function" && !originalProtoMethods.has(fnVal)) {
            const jsArgs = [];
            const slots0 = [a0, a1, a2, a3];
            for (let i = 0; i < 4; i++)
              if (argc >= 0 ? i < argc : givenSlot(slots0[i])) jsArgs.push(toJS(slots0[i]));
            if (ovf !== undefined && ovf !== TAG) jsArgs.push(...(toJS(ovf) || []).slice(1).map(toJS));
            try { return ret(fnVal.apply(toJS(recv), jsArgs)); }
            catch (err) { throwValue(err); return TAG; }
          } else if (fnVal !== undefined && typeof fnVal !== "function" &&
                     !(typeof fnVal === "bigint" && (BigInt.asUintN(64, fnVal) >> 48n) === CLO_HI)) {
            throwValue(new TypeError(name + " is not a function"));
            return TAG;
          }
        }
      }
      let c = classMeta && classMeta[clsId];
      while (c) {
        const m = own(c.methods, name);
        if (m) { const fn = exportsRef[m.name]; return dispatchMethCls(fn, m, recv, a0, a1, a2, a3, ovf, argc); }
        c = chainNext(c);
      }
      throw new Error("method_call: 类 " + clsId + " 无方法 " + name);
      } catch (e) {
        const msg = e && e.message ? String(e.message) : "";
        if (!(e instanceof Error) || /^(method_call|qz\.|for-of|instanceof_builtin|arr_|str_|call_value|closure|未定义)/.test(msg)) throw e;
        throwValue(e);        // 标准库语义错误（RangeError/TypeError…）→ 设 __err，调用点的 _emitErrCheck 转入 catch
        return TAG;
      }
    },
    // 数组 .length= 赋值：截断或扩容（扩容量不足换 data 块，新槽补 undefined 句柄 0x7FF9|0）。
    arr_cache_push: () => {},
    arr_cache_pop: () => {},
    // a[i] = v（越界：JS 扩容并补 undefined 槽）；返回所赋之值
    arr_set_index: (recv, i, v) => {
      if ((BigInt.asUintN(64, recv) >> 48n) !== 0x7ffbn) return setIndexImpl(recv, i, v);   // 宿主对象/POJO/实例 → 交 set_index（此前按 wasm 数组写 → 静默丢失）
      const a = arrRead(recv);
      const idx = Math.trunc(toJS(i));
      if (idx < 0 || !isFinite(idx)) return v;
      if (a.length < idx) a.length = idx;      // JS 语义：跳过的下标是**洞**（不是 undefined）
      a[idx] = toJS(v);
      arrSetInPlace(recv, a);
      return v;
    },
    // delete a[i] → 槽置 undefined（长度不变；JS 的「洞」在本表示里等同 undefined）
    // delete o[k]（数组 → 槽置 undefined；POJO/实例 → 字段置 undefined；宿主对象 → delete）
    delete_index: (o, k) => {
      { const u = BigInt.asUintN(64, o);                              // wasm 数组 + 数值键 → 写洞（JS：delete a[i] 产生洞，length 不变）
        if ((u >> 48n) === 0x7ffbn) {
          const kk = toJS(k);
          if (typeof kk === "number") { const a2 = arrRead(o); if (kk >= 0 && kk < a2.length) { const dv = new DataView(mem.buffer); const off0 = Number(u & MASK32); dv.setBigInt64(dv.getInt32(off0 + 8, true) + Math.trunc(kk) * 8, BigInt.asIntN(64, HOLE), true); } return 1n; }
        } }
      const u = BigInt.asUintN(64, o), hi = u >> 48n, off = Number(u & MASK32);
      if (hi === 0x7ffbn) {                                  // wasm 数组：槽置 undefined（长度不变）
        const a = arrRead(o);
        const idx = Math.trunc(toJS(k));
        if (idx >= 0 && idx < a.length) { a[idx] = undefined; arrSetInPlace(o, a); }
        return 1n;
      }
      if (hi === HOST_HI) {
        const cidD = clsOf(o);
        if (cidD >= 0) {
          const kv = toJS(k), nm = clsNameOfKey(kv);
          const ok = nm !== null && clsDelete(cidD, nm, true);
          return ok ? 1n : 0n;
        }
        const obj = handles[off], key = toJS(k);
        if (obj != null && (typeof obj === "object" || typeof obj === "function")) {
          const d = Object.getOwnPropertyDescriptor(obj, key);
          if (d && d.configurable === false) { throwValue(new TypeError("Cannot delete property '" + String(key) + "' of object")); return 1n; }
          delete obj[key];
        }
        return 1n;
      }
      if ((hi === TAG_HI && off >= 8) || hi === INST_HI) {    // POJO/实例：字段槽置 undefined
        const rawK = toJS(k);
        if (typeof rawK === "symbol") {
          const st = symPropState(off, rawK, hi === INST_HI);
          if (st.exists) {
            if (!st.c) { throwValue(new TypeError("Cannot delete property " + String(rawK) + " of object")); return 1n; }
            symBucket(off).delete(rawK);
          }
          return 1n;
        }
        const nm = String(rawK);
        if (!deleteMemProp(off, nm, hi === INST_HI)) return 1n;
        syncOrder(); const l = orderMap.get(off);
        if (l) { const ix = l.indexOf(nm); if (ix >= 0) l.splice(ix, 1); }
        return 1n;
      }
      return 1n;
    },
    arr_delete_index: (recv, i) => {
      const a = arrRead(recv);
      const idx = Math.trunc(toJS(i));
      if (idx >= 0 && idx < a.length) { a[idx] = undefined; arrSetInPlace(recv, a); }
      return 1n;
    },
    // 变参数组方法：实参数组 + 名 → push/unshift/splice/concat（含就地变更与返回值语义）
    empty_array: () => arrWriteback([]),          // rest 形参未传实参 → 空数组
    arr_apply: (recv, mid, arr) => {
      if ((BigInt.asUintN(64, recv) >> 48n) !== 0x7ffbn) throw new Error("arr_apply: 非 wasm 数组接收者");
      const name = strings[mid], args = toJS(arr) || [], a = arrRead(recv);
      let r;
      switch (name) {
        case "push":    r = a.push(...args); arrSetInPlace(recv, a); return box(r);
        case "pop":     r = a.pop(); arrSetInPlace(recv, a); return ret(r);
        case "unshift": r = a.unshift(...args); arrSetInPlace(recv, a); return box(r);
        case "splice":  r = a.splice(...args); arrSetInPlace(recv, a); return ret(r);
        case "concat":  return ret(a.concat(...args));
        default: throw new Error("arr_apply: 不支持 " + name);
      }
    },
    // 字符串 → 码点字符数组（for…of 按码点迭代，与 JS 一致）
    str_chars: (v) => arrWriteback(Array.from(strRead(v))),
    // 内建函数值读取（Math.expm1 / JSON.stringify 之类，作为值而非调用）→ 宿主函数句柄
    // 内建成员读（作为值）：常量 → 值；函数 → 宿主函数句柄；未知 → undefined
    // 正则字面量：宿主 RegExp（/pat/flags 原文 → new RegExp）。typeof → object ✓ instanceof RegExp ✓
    regex: (id) => {
      const src = strings[id];
      const m = /^\/(.*)\/([a-z]*)$/s.exec(src);
      if (!m) throw new Error("regex: 无法解析字面量 " + src);
      return tagHandle(new RegExp(m[1], m[2]));
    },
    // 对象字面量 super.m(args)：this → 物化 → 原型链上取 m → 以 this = receiver 调用
    super_method: (recv, mid, a0, a1, a2, a3, ovf) => {
      const name = strings[mid];
      const o = toJS(recv);
      const proto = (o != null && (typeof o === "object" || typeof o === "function")) ? Object.getPrototypeOf(o) : null;
      if (proto == null) throwValue(new TypeError("super." + name + " 的原型为空"));
      const as4 = [a0, a1, a2, a3].map(toJS);
      const ex = (ovf === undefined || ovf === TAG) ? [] : (toJS(ovf) || []).slice(1);
      const ovfA = ex.length ? arrWriteback(ex) : undefined;
      { const ph = bitsOf(proto), uh = BigInt.asUintN(64, ph), hiP = uh >> 48n, offP = Number(uh & MASK32);
        if (hiP === TAG_HI && offP >= 8 && mem) {                    // POJO 原型：方法存于字段槽（闭包值）
          const fi = fieldEntries.find(([n]) => n === name);
          if (fi) {
            const v = new DataView(mem.buffer).getBigInt64(offP + fi[1], true), uv = BigInt.asUintN(64, v);
            if ((uv >> 48n) === CLO_HI) return ret(closureCall(v, ret(as4[0]), ret(as4[1]), ret(as4[2]), ret(as4[3]), ovfA, recv));
            if ((uv >> 48n) === HOST_HI) { const f2 = handles[Number(uv & MASK32)]; if (typeof f2 === "function") { const all0 = as4.concat(ex); while (all0.length && all0[all0.length-1] === undefined) all0.pop(); return ret(f2.apply(o, all0)); } }
          }
        } }
      let sp = proto;   // 跳过用户类 proto（protoCls 标记；其方法已挂 → 否则 super 命中本类覆写致递归）→ 落到内建/基原型方法
      while (sp != null && (typeof sp === "object" || typeof sp === "function") && protoCls.has(sp)) sp = Object.getPrototypeOf(sp);
      const f3 = sp != null ? sp[name] : undefined;
      if (typeof f3 !== "function") throwValue(new TypeError("super." + name + " 不是函数"));
      const all = as4.concat(ex); while (all.length && all[all.length - 1] === undefined) all.pop();
      return ret(f3.apply(o, all));
    },
    // 动态父 super.m(args)：home 类（动态 extends 的合成类）的**运行时父链**上查实例方法。
    // home.parent 在 emit 期不可静态解析 → 宿主按 classRuntimeParent/classMeta.parent 走链。
    super_method_dyn: (recv, homeId, mid, a0, a1, a2, a3) => {
      const name = strings[mid];
      const u = BigInt.asUintN(64, recv);
      if ((u >> 48n) !== INST_HI) throw new Error("super_method_dyn: 接收者不是类实例");
      const home = classMeta && classMeta[homeId];
      if (!home) throw new Error("super_method_dyn: home 类不存在 " + homeId);
      let c = chainNext(home);
      while (c) {
        const m = own(c.methods, name);
        if (m) {
          const fn = exportsRef && exportsRef[m.name];
          if (typeof fn !== "function") throw new Error("super_method_dyn: 方法导出缺失 " + m.name);
          const out = fn(recv, a0, a1, a2, a3);
          return out === undefined ? TAG : out;   // void 方法 → undefined（与 callM 同归一）
        }
        c = chainNext(c);
      }
      throwValue(new TypeError("super." + name + " 不是函数"));
      return TAG;
    },
    super_prop_get_dyn: (recv, homeId, mid) => {
      const name = strings[mid];
      const u = BigInt.asUintN(64, recv);
      if ((u >> 48n) !== INST_HI) throw new Error("super_prop_get_dyn: 接收者不是类实例");
      const home = classMeta && classMeta[homeId];
      if (!home) throw new Error("super_prop_get_dyn: home 类不存在 " + homeId);
      let c = chainNext(home);
      while (c) {
        const g = own(c.getters, name);
        if (g) { const fn = exportsRef && exportsRef[g.name]; if (typeof fn !== "function") throw new Error("super_prop_get_dyn: getter 导出缺失 " + g.name); const out = fn(recv, TAG, TAG, TAG, TAG); return out === undefined ? TAG : out; }
        if (own(c.methods, name)) { throwValue(new TypeError("super." + name + " 作值引用父类方法不支持")); return TAG; }   // 原型上的普通方法 → super.m 作值（loud）
        c = chainNext(c);
      }
      return TAG;   // 数据字段只存实例、不在原型上 → undefined（JS Get(父原型, v, this)）
    },
    super_prop_set_dyn: (recv, homeId, mid, value) => {
      const name = strings[mid];
      const u = BigInt.asUintN(64, recv);
      if ((u >> 48n) !== INST_HI) throw new Error("super_prop_set_dyn: 接收者不是类实例");
      const off = Number(u & MASK32);
      const home = classMeta && classMeta[homeId];
      if (!home) throw new Error("super_prop_set_dyn: home 类不存在 " + homeId);
      let c = chainNext(home);
      while (c) {
        const st = own(c.setters, name);
        if (st) { const fn = exportsRef && exportsRef[st.name]; if (typeof fn !== "function") throw new Error("super_prop_set_dyn: setter 导出缺失 " + st.name); if (st.usesArgs && exportsRef.qzs_setargs) exportsRef.qzs_setargs(arrWriteback([toJS(value)])); fn(recv, value, value, value, value); return; }   // 父原型 setter
        c = chainNext(c);
      }
      // 无 setter → JS [[Set]] 数据语义：在接收者实例上建/写自有字段（与 prop_set INST_HI 一致）
      if (mem) {
        const e = fieldEntries.find(([n]) => n === name);
        if (e && new DataView(mem.buffer).getInt32(off + 4, true) >= e[1] + 8) { new DataView(mem.buffer).setBigInt64(off + e[1], value, true); return; }
        syncExtras(); extras.set(off + "|" + name, value);
      }
    },
    // super.m 作值：返回该类实例方法的可调用值（未绑定 this；调用时按 call-time this 分派）
    method_value: (ownerClsId, mid) => {
      const name = strings[mid];
      const c = classMeta && classMeta[ownerClsId];
      const m = c && own(c.methods, name);
      if (!m) { throwValue(new TypeError("super." + name + " 不是函数")); return TAG; }
      const en = m.name, usesArgs = !!m.usesArgs;
      return tagHandle(function (...args) {
        const selfH = this === undefined ? TAG : this === null ? (TAG | 1n) : bitsOf(this);
        const a = args.map(bitsOf);
        const a4 = a.slice(0, 4); while (a4.length < 4) a4.push(TAG);
        const ovf1 = a.length > 4 ? arrWriteback(a.slice(3).map(toJS)) : TAG;
        if (m.rest && m.n - 1 < 4) a4[m.n - 1] = arrWriteback(args.slice(m.n - 1));   // rest 尾形参：槽须收到「从该位起的实参数组」
        if (usesArgs && exportsRef.qzs_setargs) exportsRef.qzs_setargs(arrWriteback(args));   // 被调方法用 arguments → 写全量实参
        return toJS(exportsRef[en](selfH, ...a4, ovf1));
      });
    },
    builtin_member: (id) => {
      const name = strings[id];
      if (Object.prototype.hasOwnProperty.call(BUILTIN_CONSTS, name)) return ret(BUILTIN_CONSTS[name]);
      const e = BUILTIN_FNS[name];
      let f = Array.isArray(e) ? e[0] : (e || (BUILTIN_CTORS.has(name) ? globalThis[name] : undefined));
      if (f === undefined && Object.prototype.hasOwnProperty.call(globalThis, name)) f = globalThis[name];   // 内建全局作值（Symbol/BigInt/Math/JSON/Reflect…）
      if (f === undefined && name.indexOf(".") > 0) {                       // 点号成员（Symbol.for / Object.prototype.toString / Number.isInteger…）→ 沿 globalThis 走
        let cur = globalThis;
        for (const seg of name.split(".")) { cur = cur == null ? undefined : cur[seg]; if (cur === undefined) break; }
        f = cur;
      }
      return f === undefined ? TAG : tagHandle(f);    // 函数/原型对象/其它值皆返回句柄
    },
    // 内建函数 + 展开实参（Math.max(...a) 等）
    // [...x]：按迭代协议并入（数组/字符串/迭代器/Map/Set）
    // 实例的 .stack：Error 族（extends Error）→ 按当前 name/message 合成（栈文本实现定义，这里给同一格式）
    err_stack: (v) => {
      const u = BigInt.asUintN(64, v), hi2 = u >> 48n;
      if (hi2 === HOST_HI) { const o = handles[idxOf(v)]; return ret(o == null ? undefined : o.stack); }
      if (hi2 !== INST_HI || !mem || !classMeta) return TAG;
      const off = Number(u & MASK32);
      const dv = new DataView(mem.buffer);
      let c = classMeta[dv.getInt32(off, true)], isErr = false;
      while (c) { if (c.builtinParent && /Error$/.test(c.builtinParent)) { isErr = true; break; } c = c.parent != null ? classMeta[c.parent] : null; }
      if (!isErr) return TAG;
      const rd = (nm) => { const e = fieldEntries.find(([n]) => n === nm); if (!e) return undefined;
        const t = dv.getBigInt64(off + e[1], true); return BigInt.asUintN(64, t) === TAG ? undefined : toJS(t); };
      const nm2 = String(rd("name") === undefined ? "Error" : rd("name")), ms = rd("message");
      return ret(ms === undefined || ms === "" ? nm2 : nm2 + ": " + ms);
    },
    // 用户标签模板 strings 对象：cooked 数组 + .raw = raw 数组（tag(s, ...v) 的 s.raw 可用）
    tagged_strings: (cooked, raw) => {
      const c = toJS(cooked) || [], r = toJS(raw) || [];
      const o = Array.from(c);
      Object.defineProperty(o, "raw", { value: r, enumerable: false, configurable: true, writable: true });
      return tagHandle(o);
    },
    spread_into: (acc, x) => {
      const a2 = arrRead(acc);
      for (const v of toJS(x)) a2.push(v);
      arrSetInPlace(acc, a2);
      return acc;
    },
    // 顶层函数作值（回调/别名/属性宿主）：包装为宿主 JS 函数，调用时按 arity 补值后直调 wasm 导出。
    // isNum=1：目标是 f64 ABI → 实参按 Number 传、结果按裸数返回（调用方再装箱）；
    // 否则 tagged 位型进出。此前不分模式，f64 导出收到 tagged 位型 → BigInt 转换报错。
    fn_value: (sid, arity, hasThis, isNum) => {
      const nm = strings[sid];
      const n = arity | 0;
      fnCacheMap = fnCacheMap || new Map();
      const hit = fnCacheMap.get(nm);
      if (hit !== undefined) return hit;                       // 同名 → 同一宿主句柄（属性/身份稳定）
      const hv = tagHandle(function (...as) {
        const f = exportsRef && exportsRef[nm];
        if (typeof f !== "function") throw new Error("fn_value: 未导出函数 " + nm);
        if (isNum && !hasThis) {                               // f64 ABI：JS 少传 = NaN（与 call_named 一致）
          const a3 = as.slice(0, n).map(x => Number(x));
          while (a3.length < n) a3.push(NaN);
          return f(...a3);
        }
        const a2 = as.slice(0, n).map(x => (x === undefined || x === null) ? TAG : bitsOf(x));   // JS 少传 = undefined → TAG
        while (a2.length < n) a2.push(TAG);
        if (hasThis) {   // 带 TS `this` 形参的顶层函数：receiver 由宿主前置于第一形参（ABI 恒 (this, 实参…)）
          const rv = (this === undefined || this === null) ? TAG : bitsOf(this);
          return toJS(f(rv, ...a2.slice(0, Math.max(n - 1, 0))));
        }
        return toJS(f(...a2));
      });
      fnCacheMap.set(nm, hv);
      return hv;
    },
    // host-backed 模块级绑定作值：从 bindInterp 注入的 interpJs 副本取同名绑定，包装成 tagged 值。
    // 原用途仅是 async/generator 函数（无 wasm 导出，不能走 fn_value）；single-source 后也承载
    // 对象/字符串 const：wasm 侧模块初始化不再求值这些绑定，统一读 interp 副本这一份。
    // 同名恒等同一句柄（ret 对对象/函数走 hostOf 缓存，结果再按名缓存）。
    interp_fn_value: (sid) => {
      const nm = strings[sid];
      fnCacheMap = fnCacheMap || new Map();
      const hit = fnCacheMap.get(nm);
      if (hit !== undefined) return hit;
      if (!interpFns || !(nm in interpFns)) { throwValue(new Error("interp_fn_value: 未注册 interp 绑定 " + nm)); return TAG; }
      const hv = ret(interpFns[nm]);
      fnCacheMap.set(nm, hv);
      return hv;
    },
    builtin_spread: (id, arr) => {
      const name = strings[id];
      if (name === "Object.assign") {   // >4 源（直接路径仅 4 实参槽）：合并语义（POJO 目标就地合并由直接路径覆盖）
        return ret(Object.assign({}, ...(toJS(arr) || [])));   // toJS(arr) 已是 JS 值数组
      }
      const e2 = BUILTIN_FNS[name];
      let f = Array.isArray(e2) ? e2[0] : (e2 || (BUILTIN_CTORS.has(name) ? globalThis[name] : undefined));
      if (f === undefined && typeof globalThis[name] === "function") f = globalThis[name];
      if (typeof f !== "function") throw new Error("builtin_spread: 非函数 " + name);
      return ret(f.apply(null, toJS(arr) || []));
    },
    builtin_fn: (id) => {
      const name = strings[id];
      const e = BUILTIN_FNS[name];
      const f = Array.isArray(e) ? e[0] : (e || (BUILTIN_CTORS.has(name) ? globalThis[name] : undefined));
      if (typeof f !== "function") throw new Error("builtin_fn: 非函数 " + name);
      return tagHandle(f);
    },
    arr_set_len: (recv, n) => {
      const want = Math.max(0, Math.trunc(toJS(n)));
      { const u0 = BigInt.asUintN(64, recv);                      // 宿主对象（Object.create(Array.prototype) 等）：按 JS 属性写 length（此前按 wasm 数组解析内存 → 静默 0）
        if ((u0 >> 48n) === HOST_HI) { const o0 = handles[Number(u0 & MASK32)]; if (o0 != null && typeof o0 === "object") o0.length = want; return box(want); } }
      const off = Number(BigInt.asUintN(64, recv) & MASK32);
      const dv = new DataView(mem.buffer);
      let dataOff = dv.getInt32(off + 8, true);
      let cap = dv.getInt32(off + 4, true);
      const oldLen = dv.getInt32(off, true);
      if (want > cap) {
        const newData = bumpRef.value;
        const newCap = want * 2;
        bumpRef.value += newCap * 8;
        for (let i = 0; i < oldLen; i++) dv.setBigInt64(newData + i * 8, dv.getBigInt64(dataOff + i * 8, true), true);
        dataOff = newData;
        dv.setInt32(off + 8, dataOff, true);
        dv.setInt32(off + 4, cap = newCap, true);
      }
      const undef = BigInt.asIntN(64, TAG);
      for (let i = oldLen; i < want; i++) dv.setBigInt64(dataOff + i * 8, undef, true);   // 扩容槽补 undefined
      dv.setInt32(off, want, true);
      return numToBits(want);
    },
    bindClasses: (ex, cm) => { exportsRef = ex; classMeta = cm; tryRunModuleInit(); },   // 最后一次 bind → 触发模块初始化
    bindInterp: (m) => { interpFns = m; },
    /* 循环级句柄表水位（emit tagged-core 的 loop save/restore 调这里）：
     * 每迭代分配的对象句柄在迭代末释放，避免 host 句柄表随循环无界增长。
     * 语义与 guest_entry.c qz_save_handles/qz_restore_handles 一致：水位以下（0/1 固定槽）永不释放。 */
    save_handles: () => handles.length,
    restore_handles: (saved) => {
      const s = Math.max(saved | 0, 2);
      for (let i = s; i < handles.length; i++) {
        const v = handles[i];
        if (typeof v === "object" || typeof v === "function") {
          if (v !== null && hostOf.get(v) !== undefined) hostOf.delete(v);
        } else if (typeof v === "symbol" && symOf.get(v) !== undefined) symOf.delete(v);
      }
      handles.length = s;
    },
    bindFields,
    bindBump,
    setInWasm: (v) => { inWasm = !!v; },   // glue 的 __call 在进入/退出 wasm 时置位，供 gc 拒绝不安全的时机
    /* gc(exportsObj)：从静态根 + 显式传入的额外根出发，标记可达块，其余挂空闲链。
     * 前提：堆块链可遍历（每个 bump 分配都写了 [rc][size][kind][nslots] 头，
     * wasm 侧 emitBumpAlloc 与宿主侧 bumpAlloc 一致）。此前宿主块不写头 → 链断。
     *
     * 根集：wasm 侧 __dump_roots 给出的模块级变量 + 调用方给的 extraRoots。
     * 返回回收字节数（便于压测观察稳态）。 */
    gc: (exportsObj, extraRoots) => {
      /* 只能在宿主边界调用（wasm 帧不存活时）。wasm 内的 tagged 局部变量既有句柄不落线性内存，
       * 无法扫描：若在帧存活期间回收，那些句柄会指向已挂空闲链的块 → use-after-free。
       * inWasm 由调用点置位（见 build.js 的 __call 包装），此处直接拒绝而不是静默破坏堆。 */
      if (inWasm) throw new Error("qz.gc: 不能在 wasm 调用进行中回收（局部句柄不可扫描）");
      if (!mem || !bumpRef) return 0;
      const start = bumpRef.value === 0 ? 0 : (exportsObj && exportsObj.__perm_bump ? exportsObj.__perm_bump.value : 0);
      const end = bumpRef.value;
      if (end <= start) return 0;
      const dv = new DataView(mem.buffer);
      // ── 1. 校验块链（不建索引：size/kind/nslots 都在块头里，用时装 dv 直读）──
      // 建 Map<hdr,{...}> 会在每块上分配一个对象字面量，GC 自身成了分配源（实测 3MB 堆 86ms）。
      for (let h = start; h < end;) {
        const size = dv.getInt32(h + 4, true);
        if (size < RC_HDR || (size & 7) !== 0 || h + size > end) return 0;   // 链损坏 → 放弃（宁漏勿错）
        h += size;
      }
      // ── 2. 标记：句柄低 32 位是**数据区**偏移，块表以**块头**为键，故差 RC_HDR ──
      // 此前直接用句柄偏移查块表 → 永远查不到（句柄 dataOff = hdr+16），
      // 结果「保留可达根」时也把所有块当垃圾回收（实测 freed=480 且根对象被清）。
      const marked = new Set();
      const stack = [];
      /* 句柄 → 块头。堆内标签：0x7FF9 对象、0x7FFB 数组、0x7FFE 实例、0x7FFF 闭包。
       * 漏掉 0x7FFF 会让闭包块被判不可达而回收（实测 mk() 返回闭包后 gc freed=72）。
       * 0x7FF8 BigInt 低 32 位是 handles 槽、0x7FFA 字符串、0x7FFC 布尔、0x7FFD 宿主句柄
       * 都不在线性堆里，一律跳过。 */
      const pushHiLo = (hi, low) => {
        if (hi !== 0x7ff9 && hi !== 0x7ffb && hi !== 0x7ffe && hi !== 0x7fff) return;
        const hdr = low - RC_HDR;
        if (hdr < start || hdr >= end) return;                       // 堆外
        const size = dv.getInt32(hdr + 4, true);
        if (size < RC_HDR || (size & 7) !== 0 || hdr + size > end) return;   // 非块首
        stack.push(hdr);
      };
      const pushHandle = (v) => {
        const b = BigInt.asUintN(64, BigInt(v));
        pushHiLo(Number(b >> 48n), Number(b & MASK32));
      };
      // 静态根来自 wasm 导出的 __dump_roots(0)：直接写内存，避免 i64 全局被降为 Number。
      if (exportsObj && exportsObj.__dump_roots && bumpRef) {
        const base = bumpRef.value;
        const n = exportsObj.__dump_roots(base);              // 写到 bump 当前处（只读不改 bump）
        for (let i = 0; i < n; i++) pushHandle(dv.getBigInt64(base + i * 8, true));
      }
      for (const r of (extraRoots || [])) pushHandle(r);
      /* 宿主 handles 池里的对象也持有堆句柄（例：闭包环境 {__parent, env: 0x7FF9|off}），
       * 它们不在 wasm 线性内存里，mark 遍历看不到 → 必须整体当根扫。
       * 漏了这层：实测 gc 后 env 槽指向的 {v:88} 块被回收，churn 把它复用成数组块，
       * 闭包调用结果从 88 变成 undefined。 */
      for (const o of handles) {
        if (o === null || typeof o !== "object") continue;
        for (const k in o) { const v = o[k]; if (typeof v === "bigint") pushHandle(v); }
      }
      while (stack.length) {
        const h = stack.pop();
        if (marked.has(h)) continue;
        marked.add(h);
        const kind = dv.getInt32(h + 8, true), size = dv.getInt32(h + 4, true);
        if (kind === K_ARR) {                                // [8]=dataOff，子引用在 dataOff 起 nslots 个
          const dataOff = dv.getInt32(h + RC_HDR + 8, true);
          const n = dv.getInt32(h + 12, true);
          for (let i = 0, p = dataOff; i < n; i++, p += 8) pushHandle(dv.getBigInt64(p, true));
        } else if (kind === K_POJO) {                         // 槽 [8,size) 每 8 字节
          for (let p = h + RC_HDR + 8; p + 8 <= h + size; p += 8) pushHandle(dv.getBigInt64(p, true));
        }
      }
      // ── 3. 清扫：不可达即回收，挂空闲链 ──
      // 判据只用可达性，不看 rc：rc 由引用计数增量维护，二者会不一致
      // （模块级根被清空后 rc 仍为 1）。以 rc 为条件会让这些块永不回收（实测 freed=0）。
      let freed = 0;
      const fl = exportsObj && exportsObj.__freelist;
      for (let h = start; h < end;) {
        const size = dv.getInt32(h + 4, true);
        if (!marked.has(h)) {
          if (fl) { dv.setInt32(h, fl.value, true); fl.value = h; }   // hdr[0] = 旧链头；链头 = h
          freed += size;
        }
        h += size;
      }
      return freed;
    },
    // 供宿主检查用（不在 wasm import 面）
    // 宿主 JS 值 → wasm 句柄位型：复用 bitsOf（string→0x7FFA 写回、array→0x7FFB、bool→num、其它→0x7FF9）。
    // 此前仅 number→numToBits、其余一律 tagHandle → 字符串入参得 0x7FF9 假句柄，wasm 侧 .length/concat
    // 落到 str_len 读垃圾，静默返回 0 / 丢操作数。修复后与 bitsOf/arrWriteback 语义一致。
    _toJS: toJS, _fromJS: (x) => bitsOf(x),
    _handles: handles, _TAG: TAG,
    // 闭包调用：闭包句柄 → wasm；宿主函数句柄（bind 结果/宿主回调）→ 直接调用（调用点无法静态区分）
    closure_call: (handle, a0, a1, a2, a3, recv) => {
      { const uA = BigInt.asUintN(64, handle), hiA = uA >> 48n;   // 闭包体用 arguments → 先写 __args（此层由 wasm 直接调用，内部 closureCall 未必进入）
        if (hiA === CLO_HI && mem && exportsRef && typeof exportsRef.qzs_setargs === "function" && lamMeta) {
          const offA = Number(uA & 0xffff_ffffn);
          if (offA + 4 <= mem.buffer.byteLength) {
            const mA = lamMeta[new DataView(mem.buffer).getUint32(offA, true)];
            if (mA && mA.needsArgs) {
              const flatA = [a0, a1, a2, a3].map(toJS).filter(x => x !== undefined);
              exportsRef.qzs_setargs(arrWriteback(mA.synthThis ? flatA.slice(1) : flatA));
            }
          }
        } }
      if (BigInt.asUintN(64, handle) >> 48n === HOST_HI) {
        const f = handles[idxOf(handle)];
        if (typeof f !== "function") throw new Error("closure_call: 非函数值");
        const as = [a0, a1, a2, a3].map(toJS);
        while (as.length && as[as.length - 1] === undefined) as.pop();
        try { return ret(f(...as)); }
        catch (e) { if (!(e instanceof Error)) throw e; throwValue(e); return TAG; }   // 被调抛错 → __err（wasm catch 可捕获）
      }
      return closureCall(handle, a0, a1, a2, a3, undefined, recv);
    },
    bindClosures: (ex, lm) => { exportsRef = ex; lamMeta = lm; },
    oom: () => { throw new RangeError("qz arena exhausted: bump heap overflowed literal segment"); },
  };
  // this.x 于静态方法内（运行时代）：沿宿主 ctor 的 __proto__ 链（= JS 静态继承链）查静态字段
  api.static_get_dyn = (selfH, id) => {
    const key = strings[id];
    const cidD = clsOf(selfH);
    if (cidD >= 0 && typeof key === "string" && key.charCodeAt(0) !== 35 && !key.startsWith("@@qz")) {
      const gr = clsGet(cidD, key, cidD);
      return gr === null ? TAG : gr;
    }
    let cur = handles[idxOf(selfH)];
    while (cur && typeof cur === "function") {
      const nm = String(cur.__qzStaticsName || "");   // 静态表键 = 编译期类名（ctor.name 是 JS 显示名，可能被合成改名顶替）
      // statics 以类名文本为键；直接按名查（不再依赖名字是否已登记进 strings，
      // 否则 static_set_dyn 新建的派生类槽位会因 cid<0 读不到）。
      const o = nm ? statics.get(nm) : undefined;
      if (o && !/^(Array|Object|String|Number|Boolean|Function|Error|TypeError|RangeError|SyntaxError|ReferenceError|EvalError|URIError|RegExp|Date|Map|Set|Promise|WeakMap|WeakSet)$/.test(nm)
          && key in o) { const v = o[key]; return v === undefined ? TAG : v; }
      cur = Object.getPrototypeOf(cur);
    }
    return TAG;
  };
  // 静态方法内 this.x = v：JS 写接收者类**自有**静态属性（不沿父链）
  api.static_set_dyn = (selfH, id, v) => {
    const key = strings[id];
    const cidD = clsOf(selfH);
    if (cidD >= 0 && typeof key === "string" && key.charCodeAt(0) !== 35 && !key.startsWith("@@qz")) {
      clsSet(cidD, key, v, true); return;
    }
    const cur = handles[idxOf(selfH)];
    if (typeof cur !== "function") return;
    const nm = String(cur.__qzStaticsName || "");   // 与 static_get_dyn 同一把键：编译期类名
    if (!nm) return;
    let o = statics.get(nm);
    if (!o) { o = {}; statics.set(nm, o); }
    o[strings[id]] = v;
  };
  // 展开实参传给动态接收者方法：obj.m(...args)（实参数组已在 wasm 侧构造成 qz 数组）
  api.method_spread = (recv, mid, arr) => {
    const a = (toJS(arr) || []).map(bitsOf);
    const a0 = a.length > 0 ? a[0] : TAG, a1 = a.length > 1 ? a[1] : TAG, a2 = a.length > 2 ? a[2] : TAG, a3 = a.length > 3 ? a[3] : TAG;
    const ovfA = a.length > 3 ? arrWriteback(a.slice(3).map(toJS)) : TAG;   // ovf[0] = 实参 3（已在 a3）
    if (exportsRef && exportsRef.qzs_setargs) exportsRef.qzs_setargs(arr);   // 被调类方法用 arguments 时读 __args（arr 即全量实参数组句柄；非 arguments 方法不读，无副作用）
    // 实参个数已知（全量数组），编码进 mid：缺省槽与显式 undefined/null 由此区分。
    return api.method_call(recv, mid | ((Math.min(a.length, 4) + 1) << 24), a0, a1, a2, a3, ovfA);
  };
  api.elem_get_guard = (o, k) => api.get_index(o, k);   // guest elem_get_guard 的同一实现（表内保留原语）
  return api;
}
module.exports = { makeQzvm, QZ_CONTRACT_VERSION };

if (require.main === module) {
  const qz = makeQzvm(["a"]);
  console.assert(qz._toJS(qz._fromJS(42)) === 42, "number 往返");
  console.assert(qz._toJS(qz._fromJS(8999999000)) === 8999999000, "大数 53 位");
  const o = qz.object_new();
  console.assert(qz._toJS(o) !== undefined && typeof qz._toJS(o) === "object", "句柄往返");
  console.log("qzvm self-check ok");
}
