/* consts.js — qz.* contract surface + name encoding + builtin global set + source-text utilities (leaf module, no internal dependencies)
 * A piece split out of emitter.js; see the top comment of ../emitter.js for the module graph. */
"use strict";
const ts = require("typescript");

// QZ contract version: bump whenever the QZ primitive surface (consts.js QZ / host exports /
// guest_entry.c) changes shape or semantics. Emitted products export it as __qz_contract;
// the standalone host (qzvm.js) and in-module guest (guest_entry.c) echo their own version and
// refuse a mismatch, so a product/host skew fails loudly instead of surfacing as silent drift.
const QZ_CONTRACT_VERSION = 1;

// ---------- qz.* import registration (tagged-mode runtime) ----------
// Values are always i64: a number is the raw f64 bit pattern (NaN-box), a handle is high 16 bits 0x7FF9 | low 32-bit offset.
// This representation is independent of host word size (wasm f64 is always IEEE-754 double; 32-bit hosts are lowered to soft/hard float by wamrc),
// so 32- and 64-bit devices share it with no per-target-width change.
// alloc offsets / field-name ids are still i32; truthy returns a bare i32 (0/1) for direct use in wasm conditions.
const QZ = {
  alloc:  { params: ["i32"],  results: ["i32"] },
  object_new:   { params: [],             results: ["i64"] },
  object_set:   { params: ["i64", "i32", "i64"], results: [] },
  object_get:   { params: ["i64", "i32"], results: ["i64"] },
  string_new:   { params: ["i32"],        results: ["i64"] },
  string_concat:{ params: ["i64", "i64"], results: ["i64"] },
  to_string:{ params: ["i64"], results: ["i64"] },                 // ToString（string hint）
  add:  { params: ["i64", "i64"], results: ["i64"] },
  sub:  { params: ["i64", "i64"], results: ["i64"] },
  mul:  { params: ["i64", "i64"], results: ["i64"] },
  div:  { params: ["i64", "i64"], results: ["i64"] },
  rem:  { params: ["i64", "i64"], results: ["i64"] },
  lt:   { params: ["i64", "i64"], results: ["i64"] },
  gt:   { params: ["i64", "i64"], results: ["i64"] },
  le:   { params: ["i64", "i64"], results: ["i64"] },
  ge:   { params: ["i64", "i64"], results: ["i64"] },
  seq:  { params: ["i64", "i64"], results: ["i64"] },
  sne:  { params: ["i64", "i64"], results: ["i64"] },
  truthy: { params: ["i64"], results: ["i32"] },
  str_len: { params: ["i64"], results: ["i64"] },
  length_of: { params: ["i64"], results: ["i64"] },   // .length host fallback (host array/POJO materialization)
  prop_get: { params: ["i64", "i32"], results: ["i64"] },      // instance property read (through the getter chain)
  prop_set: { params: ["i64", "i32", "i64"], results: [] },    // instance property write (through the setter chain)
  object_rest: { params: ["i64", "i32", "i32", "i32", "i32", "i32", "i32", "i32", "i32"], results: ["i64"] },  // {...rest} (at most 8 excluded keys)
  is_undef: { params: ["i64"], results: ["i32"] },           // v === undefined
  instanceof_builtin: { params: ["i64", "i32"], results: ["i32"] },   // x instanceof builtin class -> 0/1
  call_named: { params: ["i32", "i64", "i32"], results: ["i64"] },      // spread args: dynamic call by name (isNum=1 -> f64 ABI)
  closure_call_spread: { params: ["i64", "i64"], results: ["i64"] },    // spread args: dynamic closure call



  log:  { params: ["i64"], results: [] },
  band: { params: ["i64", "i64"], results: ["i64"] },
  bor:  { params: ["i64", "i64"], results: ["i64"] },
  bxor: { params: ["i64", "i64"], results: ["i64"] },
  shl:  { params: ["i64", "i64"], results: ["i64"] },
  shr:  { params: ["i64", "i64"], results: ["i64"] },
  ushr: { params: ["i64", "i64"], results: ["i64"] },
  pow:  { params: ["i64", "i64"], results: ["i64"] },
  // string method: recv + method-name id + 2 args (default = undefined handle) -> result string handle (0x7FF9).
  // Goes through the JS fallback (correct UTF-8/UTF-16 semantics); the result joins the handles table, and toJS restores it to a JS string.
  str_method: { params: ["i64", "i32", "i64", "i64"], results: ["i64"] },
  // closure call: closure_call(handle, a0, a1, a2, a3) -> i64. The JS side uses the funcidx inside the handle to
  // jump to __lam_N (wasm export), at most 4 args (default undefined handle). Returns a tagged value.
  closure_call: { params: ["i64", "i64", "i64", "i64", "i64", "i64", "i64"], results: ["i64"] },   // handle, a0..a3, ovf, recv
  // generic method-call fallback: method_call(recv, mid, a0, a1, a2, a3) -> i64.
  // The qz side dispatches on recv type: string -> str_method logic; class instance (memory [0]=__cls!=0) ->
  // calls the wasm export __m_<C>$<m>(recv, a0..a3) via classMeta[clsId].methods[mid] (including the inheritance chain).
  // At most 4 args (default undefined handle). The wasm side calls directly only when the owner is statically known, otherwise it uses this fallback.
  // Class instances are allocated inline in wasm (bump, see _emitNewCall) -- not through the host, hence no matching import.
  method_call: { params: ["i64", "i32", "i64", "i64", "i64", "i64", "i64"], results: ["i64"] },   // recv, mid, a0..a3, ovf (args 4..)
  arr_set_len: { params: ["i64", "i64"], results: ["i64"] },
  arr_cache_push: { params: ["i32", "i64", "i32"], results: [] },
  arr_cache_pop: { params: ["i32", "i32"], results: [] },
  arr_set_index: { params: ["i64", "i64", "i64"], results: ["i64"] },   // a[i]=v (grow on out-of-range)
  arr_delete_index: { params: ["i64", "i64"], results: ["i64"] },       // delete a[i]
  delete_index: { params: ["i64", "i64"], results: ["i64"] },           // delete o[k] / a[i]
  spread_order: { params: ["i64", "i64"], results: [] },   // {..src}: register src's key order into dst
  obj_merge: { params: ["i64", "i64"], results: [] },           // {...hostObj} materialized merge
  merge_symbols: { params: ["i64", "i64"], results: [] },       // {...src} copy own enumerable symbol properties
  obj_new: { params: [], results: ["i64"] },                    // new host object (literal with methods/accessors)
  obj_accessor: { params: ["i64", "i32", "i64", "i64"], results: [] },   // defineProperty(get/set closure callbacks)
  object_set_method: { params: ["i64", "i32", "i64"], results: [] },     // object method (closure + self forwarding)
  object_set_method_key: { params: ["i64", "i64", "i64"], results: [] }, // computed-key method (Symbol.iterator etc.)
  typeof_host: { params: ["i64"], results: ["i32"] },                    // whether a host value is a JS function -> 0/1
  is_clsvalue: { params: ["i64"], results: ["i32"] },                    // whether a tagged value is a class value -> 0/1
  is_symbol_host: { params: ["i64"], results: ["i32"] },                  // whether a host value is a JS symbol -> 0/1
  err_stack: { params: ["i64"], results: ["i64"] },                      // .stack of Error-family instances (synthesized)
  tagged_strings: { params: ["i64", "i64"], results: ["i64"] },          // user tagged template: cooked+raw -> strings object with .raw
  field_order: { params: ["i64", "i64"], results: [] },                  // register insertion order on property write (key is a string handle, needs memory)
  order_note: { params: ["i64", "i32"], results: [] },                  // same, key taken from strings[strId]: **does not touch memory** -> usable in the start section (module init)
  field_order_lit: { params: ["i64", "i32"], results: [] },
  field_non_enum: { params: ["i64", "i32"], results: [] },              // mark a field on obj as non-enumerable own property (Error message/cause)
  field_order_del: { params: ["i64", "i64"], results: [] },              // sync insertion-order list on property delete              // bulk registration (\u0000-separated list, compile-time constant)
  prot_check: { params: ["i64", "i32"], results: [] },                       // write-protection check (freeze/seal)
  prop_delete: { params: ["i64", "i32"], results: [] },                       // delete o.k (real host delete / POJO slot set to undefined)
  elem_get_guard: { params: ["i64", "i64"], results: ["i64"] },         // reserved
  // special case for array .length= assignment: set_len(handle, n_i64) -> new length i64. The host handles truncation/growth (growth fills undefined).
  // The wasm side only uses it for 0x7FFB arrays; strings/others do not apply.
  // num mode ** : wasm has no native f64.pow -> host Math.pow (f64 x 2 -> f64).
  math_pow: { params: ["f64", "f64"], results: ["f64"] },
  // num % host fallback: the only full-precision route on division overflow/division by zero/NaN input (fmod semantics)
  math_rem: { params: ["f64", "f64"], results: ["f64"] },
  // num-mode bit-op operand conversion: JS ToInt32 (wrap modulo 2^32, NaN/Inf -> 0).
  // wasm i32.trunc_f64_s traps outside the i32 range, so the wrapping lives in the host.
  to_i32: { params: ["f64"], results: ["i32"] },
  // unary ~ / + (tagged): ~a = ~(ToInt32(ToNumber(a))); +a = ToNumber(a). The host toJS dereferences.
  bnot: { params: ["i64"], results: ["i64"] },
  to_num:{ params: ["i64"], results: ["i64"] },
  neg:  { params: ["i64"], results: ["i64"] },   // unary -: negate after ToNumber (object valueOf / string parse)
  // ?? test: a == null || a == undefined (including the host-side standalone null handle) -> i32(0/1)
  is_nullish: { params: ["i64"], results: ["i32"] },
  // IsObject(v) (objects/functions; null and primitives false) -> i32(0/1)
  is_object: { params: ["i64"], results: ["i32"] },
  // loose equality == / inequality !=: JS coercion (ToPrimitive/ToNumber; 1=="1"=true, null==undefined=true)
  eq:  { params: ["i64", "i64"], results: ["i64"] },
  ne:  { params: ["i64", "i64"], results: ["i64"] },
  // typeof uses inline wasm classification (see emitTaggedExpr): it cannot distinguish a "host-side handles index" from
  // a "POJO memory offset" (both share the 0x7FF9 low-32-bit space), so there is no host fallback.
  // builtin global: nameId(i32) + n(actual arg count,i32) + a0..a3(i64) -> i64 (host dispatches by name)
  builtin: { params: ["i32", "i32", "i64", "i64", "i64", "i64", "i64"], results: ["i64"] },   // nameId, n, a0..a3, ovf (args 3..)
  // a instanceof C: a must be a class instance (dedicated tag 0x7FFE) -> clsId(i32) -> tagged bool
  instanceof_op: { params: ["i64", "i32"], results: ["i64"] },
  class_value: { params: ["i32"], results: ["i64"] },
  class_expr_value: { params: ["i32", "i64", "i32"], results: ["i64"] },   // class expression as value: cloned clsId + class-specific env (0=no captures) + "@@qzEnv" key
  class_add_method_dyn: { params: ["i64", "i64", "i32"], results: [] },   // (class value, runtime name, synthesized-name strId) -> clone own methods, register name->synth method (computed-property-name method)
  class_env_get: { params: ["i64", "i32"], results: ["i64"] },   // (self tagged, "@@qzEnv" strId) -> env index for that class; looked up by the instance's **runtime clsId**, each cloned class holds its own
  class_env_get_static: { params: ["i64", "i32"], results: ["i64"] },   // same, but self is a **class value** (static method): host-tier function handle / in-module 0x7FFE|clsId
  class_env_set: { params: ["i32", "i32", "i64"], results: [] },   // (clsId, "@@qzEnv" strId, env) -> statics[clsId|envKey]=env (same key as class_env_get)
  class_env_get_by_id: { params: ["i32", "i32"], results: ["i64"] },   // (clsId, "@@qzEnv" strId) -> statics[clsId|envKey] (direct lookup by clsId, not via self; lets a subclass env chain to the parent env)
  class_env_parent_get: { params: ["i32", "i32"], results: ["i64"] },   // (clsId, "@@qzEnv" strId) -> walk the inheritance chain for the parent env (after dynamic parent classRuntimeParent/classMeta.parent rewrite); 0=none
  builtin_value: { params: ["i32"], results: ["i64"] },
  ref_get: { params: ["i32"], results: ["i64"] },                      // read an undeclared name as global; missing -> ReferenceError (loud)
  brand_check: { params: ["i64", "i32"], results: ["i64"] },   // private name in o (brand check): non-object -> TypeError (JS semantics)
  method_spread: { params: ["i64", "i32", "i64"], results: ["i64"] },   // obj.m(...args): args array -> method_call dispatch
  super_method: { params: ["i64", "i32", "i64", "i64", "i64", "i64", "i64"], results: ["i64"] },   // object-literal super.m(): resolve along the receiver prototype chain               // builtin global as value (String/Number/Array/... -> host handle, cached so === holds)                  // class name as value: clsId -> host constructor object handle
  super_method_dyn: { params: ["i64", "i32", "i32", "i64", "i64", "i64", "i64"], results: ["i64"] },   // dynamic-parent super.m(): self + homeClsId + mid + a0..a3 -> find the instance method along home's runtime parent chain
  super_prop_get_dyn: { params: ["i64", "i32", "i32"], results: ["i64"] },   // dynamic-parent super.v read: self + homeClsId + mid -> along the runtime parent chain, getter (call it)/method (loud)/else undefined (data fields are not on the prototype)
  super_prop_set_dyn: { params: ["i64", "i32", "i32", "i64"], results: [] },   // dynamic-parent super.v = x write: along the runtime parent chain, setter (call it)/else create an own field on the receiver instance (JS [[Set]] data semantics)
  method_value: { params: ["i32", "i32"], results: ["i64"] },   // (ownerClsId, mid) -> callable value of that class's instance method (this unbound; super.m as value)
  new_dynamic: { params: ["i64", "i64", "i64", "i64", "i64"], results: ["i64"] },   // construct from a runtime class value: class object + a0..a3 -> instance handle
  // new builtin class (Reflect.construct semantics): nameId, n=arg count (-1=spread args, inferred from unfilled slots), a0..a3, ovf -> host object handle.
  // Reason for keeping it separate from builtin: at the ABI level construct and call must be distinguishable (Map/Set/WeakMap/WeakSet/Proxy have no [[Call]]),
  // and construct needs n -- new Array(undefined) and new Array() differ semantically.
  new_builtin: { params: ["i32", "i32", "i64", "i64", "i64", "i64", "i64"], results: ["i64"] },
  new_builtin_sub: { params: ["i32", "i32", "i32", "i64", "i64", "i64", "i64", "i64"], results: ["i64"] },   // user class extends builtin: clsId + parentNameId + n + a0..a3 + ovf -> host builtin instance (proto chain includes the class prototype)
  class_value_dyn: { params: ["i32", "i64"], results: ["i64"] },             // dynamic parent class value: clsId + parent class object -> class object (records the runtime parent chain)
  super_ctor: { params: ["i32", "i64", "i64", "i64", "i64", "i64"], results: [] },   // dynamic-parent constructor forwarding: clsId + self + a0..a3
  instanceof_dyn: { params: ["i64", "i64"], results: ["i64"] },                 // runtime class value/builtin value instanceof: value + right-hand side -> tagged bool
  in_op: { params: ["i64", "i64"], results: ["i64"] },   // k in o → tagged bool
  statics_ready: { params: ["i32"], results: ["i32"] },        // class static fields: whether initialized
  statics_has: { params: ["i32", "i32"], results: ["i32"] },     // whether the class has that static (runtime parent-chain lookup)
  statics_mark: { params: ["i32"], results: [] },
  static_get: { params: ["i32", "i32"], results: ["i64"] },    // (classId, fieldId) → tagged
  static_get_dyn: { params: ["i64", "i32"], results: ["i64"] },   // this.x inside a static method (runtime): (self handle, fieldId) -> tagged    // (classId, fieldId) -> tagged
  static_set: { params: ["i32", "i32", "i64"], results: [] },
  static_set_dyn: { params: ["i64", "i32", "i64"], results: [] },   // this.x = v inside a static method: (self class value, fieldId, v) -> write the receiver class's own static
  get_index: { params: ["i64", "i64"], results: ["i64"] },   // o[k] (dynamic key): host reads by name/index
  method_ovf_get: { params: [], results: ["i64"] },         // C 档动态类方法 >4 形参：取调用点暂存的溢出数组
  args_take: { params: [], results: ["i64"] },              // C 档宿主回调/展开调用暂存的全量实参数组（arguments provider 回退）
  set_index: { params: ["i64", "i64", "i64"], results: [] }, // o[k] = v
  env_new: { params: ["i32"], results: ["i64"] },        // closure environment: parentIdx(-1=root) -> environment handle
  env_def: { params: ["i32", "i32", "i64"], results: [] },   // write directly into that environment level (per-iteration binding seed)
  arr_apply: { params: ["i64", "i32", "i64"], results: ["i64"] },     // variadic array method (args array)
  empty_array: { params: [], results: ["i64"] },                 // default rest parameter -> empty array
  str_chars: { params: ["i64"], results: ["i64"] },                   // string -> array of code-point characters
  builtin_fn: { params: ["i32"], results: ["i64"] },                  // builtin function value (read as a value)
  builtin_member: { params: ["i32"], results: ["i64"] },              // builtin member read as a value
  regex: { params: ["i32"], results: ["i64"] },                        // regex literal -> host RegExp
  str_dup: { params: ["i64"], results: ["i64"] },                     // private copy of a string (immutable semantics)
  iter_array: { params: ["i64"], results: ["i64"] },                 // non-array iterable -> wasm array
  iter_array_n: { params: ["i64", "i32"], results: ["i64"] },        // iterable -> array; limit >= 0 closes iterator after limit elements
  iter_new: { params: ["i64"], results: ["i64"] },               // for-of: target -> iterator state handle
  iter_pull: { params: ["i64"], results: ["i64"] },               // for-of: advance once; returns 1=done / 0=continue (BigInt)
  iter_val: { params: ["i64"], results: ["i64"] },                // for-of: take the current iteration value (already pulled)
  iter_close: { params: ["i64"], results: [] },                   // for-of: early-termination call (break/return) -> iterator.return?.()
  bigint_lit: { params: ["i32"], results: ["i64"] },              // BigInt literal (string id) -> BIG_HI handle
  bigint_binop: { params: ["i32", "i64", "i64"], results: ["i64"] },   // BigInt binary op (op, a, b); op: 0+ 1- 2* 3/ 4% 5=== 6!== 7< 8<= 9> 10>=
  fn_value: { params: ["i32", "i32", "i32", "i32", "i32"], results: ["i64"] },   // top-level function as value: name id, arity, hasThis, isNum, shared-table trampoline slot (in-module)
  interp_fn_value: { params: ["i32"], results: ["i64"] },   // interp fallback function as value: host handle of the interpJs copy function, by name
  builtin_spread: { params: ["i32", "i64"], results: ["i64"] },        // builtin function + spread args
  spread_into: { params: ["i64", "i64"], results: ["i64"] },    // [...x]: merge into an array by the iteration protocol
  call_value: { params: ["i64", "i64", "i64", "i64", "i64", "i64", "i64"], results: ["i64"] },   // v, a0..a3, overflow args array, recv   // value call (closure/host function)
  timer_set: { params: ["i64", "i64", "i32"], results: ["i64"] },   // callback handle, delay ms, repeat -> timer id (number)
  timer_clear: { params: ["i64"], results: ["i64"] },               // timer id -> undefined
  call_named_rest: { params: ["i32", "i64", "i32"], results: ["i64"] },             // spread args + rest trailing args for the callee
  env_get: { params: ["i32", "i32"], results: ["i64"] }, // (envIdx, nameId) -> tagged (along the __parent chain)
  env_set: { params: ["i32", "i32", "i64"], results: [] },
  object_delete: { params: ["i64", "i32"], results: [] },  // delete a host object field
  // object spread {..o}: n(i32) + pieces(i64 x 4) -> Object.assign({}, ...) -> host object handle
  obj_assign: { params: ["i32", "i64", "i64", "i64", "i64"], results: ["i64"] },
  oom: { params: [], results: [] },   // bump arena out of range: the host throws RangeError (instead of an unreachable trap, so the host can catch it)
  take_err: { params: [], results: ["i64"] },   // take the C-side pending throw (reduce on empty array/frozen write) -> writes __err, errcheck turns it into catch
  wasm_threw: { params: ["i64"], results: [] },   // in-module: trampoline reports a product throw (__err) to guest C before clearing __err
  save_handles:    { params: [], results: ["i32"] },   // loop-level handle table save (for per-iter QuickJS object free)
  restore_handles: { params: ["i32"], results: [] },   // loop-level handle table restore (free handles above saved count)
};

// JS builtin globals (unimplemented; on a hit, give a clear error instead of the misleading "undefined captured variable/function").
const BUILTIN_GLOBALS = new Set(["Math", "JSON", "Array", "Object", "String", "Number", "Boolean", "Date",
    "Function", "RegExp", "Map", "Set", "WeakMap", "WeakSet", "WeakRef", "FinalizationRegistry", "Promise", "Symbol", "BigInt", "Error", "TypeError",
    "RangeError", "SyntaxError", "ReferenceError", "EvalError", "URIError", "Reflect", "Proxy",
    "parseInt", "parseFloat", "isNaN", "isFinite", "encodeURIComponent", "decodeURIComponent", "queueMicrotask",
    "encodeURI", "decodeURI", "structuredClone", "globalThis", "Intl", "Atomics", "SharedArrayBuffer",
    "atob", "btoa"]);
// Builtin classes usable as `new X(...)` targets (host-constructed; matches qzvm BUILTIN_CTORS).
const EMITTER_BUILTIN_CTORS = new Set(["Error", "TypeError", "RangeError", "SyntaxError", "ReferenceError",
    "EvalError", "URIError", "Map", "Set", "WeakMap", "WeakSet", "WeakRef", "FinalizationRegistry", "Date", "Array", "Object", "RegExp", "Promise", "Proxy",
    "Uint8Array", "Int8Array", "Uint16Array", "Int16Array", "Uint32Array", "Int32Array", "Float32Array", "Float64Array", "BigInt64Array", "BigUint64Array", "ArrayBuffer", "DataView", "URL", "URLSearchParams", "File", "Blob", "TextEncoder", "TextDecoder"]);
// Register qz.* imports. only = the collected "actually used" set (Set<"qz.<name>">); omitted/undefined
// registers everything (backward compatible). Registering on demand is required by brain [[aot-generic-compiler-target]]:
// the import surface = the demand-driven minimal contract surface, not the whole qzjs private ABI.
function registerQz(m, only) { for (const k of Object.keys(QZ)) { if (only && !only.has("qz." + k)) continue; m.importFn("qz", k, QZ[k].params, QZ[k].results); } return m; }

// Encoding of class methods/constructors in function names (internal prefix, avoids clashing with user function names).
const MTH_PREFIX = "__m_";
// Function source text (Function.prototype.toString semantics): strip TS type annotations per AST (parameter/return types/type assertions),
// matching the JS text after tsc transpilation (the oracle runs the tsc-transpiled output).
function stripTsTypes(node, sf) {
    const removals = [];
    const walk = (n) => {
        if (n.type && (ts.isParameter(n) || ts.isFunctionLike(n) || ts.isPropertyDeclaration(n)
            || ts.isVariableDeclaration(n) || ts.isPropertySignature(n))) {
            let s1 = n.type.pos;                       // the type node pos excludes the leading colon -> strip it too (with whitespace)
            const ft = sf.text;
            while (s1 > 0 && (ft[s1 - 1] === ":" || ft[s1 - 1] === " " || ft[s1 - 1] === "\t")) s1--;
            removals.push([s1, n.type.end]);
        }
        if ((ts.isAsExpression(n) || ts.isTypeAssertionExpression(n) || ts.isSatisfiesExpression(n)) && n.type) removals.push([n.expression.end, n.type.end]);
        ts.forEachChild(n, walk);
    };
    walk(node);
    const base = node.getStart(sf);
    let txt = node.getText(sf);
    for (const [s0, e0] of removals.sort((a, b) => b[0] - a[0])) {
        const a1 = s0 - base, b1 = e0 - base;
        if (a1 >= 0 && b1 <= txt.length && a1 < b1) txt = txt.slice(0, a1) + txt.slice(b1);
    }
    return txt;
}
// Whether the function body references arguments (arrows inherit the outer binding; nested function/method have their own -> do not descend)
function usesArguments(node) {
    let hit = false;
    const walk = (n, isRoot) => {
        if (hit) return;
        if (!isRoot && (ts.isFunctionDeclaration(n) || ts.isFunctionExpression(n) || ts.isMethodDeclaration(n)
            || ts.isGetAccessorDeclaration(n) || ts.isSetAccessorDeclaration(n) || ts.isConstructorDeclaration(n))) return;
        if (ts.isIdentifier(n) && n.text === "arguments") { hit = true; return; }
        ts.forEachChild(n, (c) => walk(c, false));
    };
    if (node) walk(node, true);
    return hit;
}
function ctorName(cls) { return MTH_PREFIX + cls + "$ctor"; }
// [Symbol.<name>] computed property name -> "@@name"; non-well-known Symbol -> null (not supported yet)
function symbolNameOf(expr) {
    if (!expr) return null;
    if (ts.isPropertyAccessExpression(expr) && ts.isIdentifier(expr.expression) && expr.expression.text === "Symbol") {
        const n = expr.name.text;
        if (/^(iterator|asyncIterator|toPrimitive|toStringTag|hasInstance|isConcatSpreadable|species|unscopables|match|matchAll|replace|search|split)$/.test(n)) return n;
    }
    return null;
}
function methName(cls, m) { return MTH_PREFIX + cls + "$" + m; }
function staticMethName(cls, m) { return "__sm_" + cls + "$" + m; }

module.exports = { QZ, QZ_CONTRACT_VERSION, registerQz, BUILTIN_GLOBALS, EMITTER_BUILTIN_CTORS, MTH_PREFIX, stripTsTypes, usesArguments, ctorName, symbolNameOf, methName, staticMethName };
