---
id: aot-cross-tier-semantics
title: "AOT 跨档语义一致性：闭包/数组/动态类的两档对齐"
category: decision
status: active
created: "2026-10-19T18:41:21"
updated: "2026-12-31T15:53:26"
---

<!-- compiled_truth -->
AOT 两档（in-module = C 侧 libqzvm；独立档 = JS 宿主 qzvm.js）必须**语义等价**，差异只允许在「实现载体」。判据是 `audit_corpus*.js` 的 wasm-vs-js 输出对比：**任何 diff 都是缺陷**，除非是 loud 报错（显式抛错）。静默错值不可接受。

## 已修的静默错值类别

1. **闭包值（0x7FFF）不是 JS 对象** → 属性读写 / `new` / `instanceof` 全失效。C 侧曾让 `qz_tojs(0x7FFF)` 返回 undefined，`ctor.prototype.m = f` 于是静默写坏线性内存。
2. **数组句柄（0x7FFB）在 C 侧 `qz_tojs` 无映射** → `a.join()` / `indexOf` 收到 undefined 实参，内建静默返回 +0。
3. **arena 块偏移回收后，缓存的 JS 数组镜像变脏** → C 侧 `qz_tojs(0x7FFB)` 直接返回旧镜像，读回长度 0、`join` 得 ""（实测）。镜像缓存必须命中即重灌。

## 硬约束（推导得出，非风格选择）

- **C 侧不能把 wasm 闭包物化成 JS 函数**。QuickJS 在 wasm 内运行，JS 回调再进 wasm 蹦床会 "null function or function signature mismatch"（栈/表上下文破坏）。闭包调用统一走 `closure_call` 的 `call_indirect`。
- 数组高阶方法（map/filter/reduce/find/some/every/forEach/findIndex）在 C 侧**必须自己遍历**，回调经 `closure_call` 派发，实参与结果全程 tagged。交给 JS 内建 = 静默错值。
- **`sort`/`toSorted` 两档都自实现同一确定性稳定归并**，不委托宿主引擎——委托时矛盾 comparator 的结果与比较次数都实现相关，跨档一致无从检验；规范已定部分（默认排序、稳定性、undefined 落尾、TypeError 文案）仍逐条对 V8 oracle。详见 [[aot-sort-deterministic-merge]]。
- 数组原地变异（reverse/sort/splice/push/pop/shift/unshift/fill/copyWithin）改的是 JS 侧副本 → **必须写回 wasm 内存**。独立档靠 `arrOf` WeakMap 保持别名；C 侧靠「arena 块偏移 → JS 数组」缓存 + 写回，且**命中也必须按块重灌**（`qz_arr_fill`）：块地址会被回收复用，同址缓存项可能是更早那个数组的镜像，直接返回即静默错值。重灌既保住别名身份，又让内容跟上块。
- 声明式类的动态 extends 用 `class_value_dyn` **就地**改写 `classMeta.parent`：紧随其后的 `super()` 按 clsId 查父构造器，返回克隆 id 会查不到。工厂式类表达式（`class_expr_value`）相反——每次求值必须克隆出新 clsId，否则 `new A() instanceof B` 误判。
- emitter 给部分方法名加 in-module 特化后缀（`"reduce$i"`）。C 侧 strcmp 前必须按 `$` 截断，否则整段回调路径被跳过。
- **静态成员捕获的 env 必须用 `class_env_get_static` 读取**：静态方法/getter/setter 的 self 是**类值**（宿主档 ctor 句柄带 `__qzClsId`；C 档 `0x7FFE|clsId`，低 32 位即 clsId、无实例内存），不能复用按实例内存首 4 字节取 clsId 的 `class_env_get`。宿主档把静态访问器装到类对象上（`const C = mk(); C.g` / `C.g = v` 可动态读写）；C 档按 clsId 反查 classMeta + `g_statics`，静态方法/getter/setter/字段读写/字段删除均已支持。
- **`0x7FFE` 一名两值：类实例（低 32 位 = 线性内存 offset）与类值（低 32 位 = clsId）**。凡发射内存快路径（字段直读/直写、`++/--`、delete 槽写）必须先过**量级门**：`u32 < 本档 arena 基址` 即类值 → 交宿主。界取 in-module `INMOD_HOST_LIMIT`(12MiB)、独立档 8（那边类值是 `0x7FFD` 宿主句柄）。不做门，`C.tag = 9` 会拿 clsId 当基址 `i64.store`，**静默写坏 libqzvm 数据段**；宿主侧对应物是 `qz_clsvalue_of`（动态或静态类值），`prop_delete`/`in_op`/`to_string`/`spread_order`/`obj_assign`/`builtin(Object.*)`/`get_index`/`set_index`/`delete_index` 都必须先分流——类值物化即读垃圾。守卫要放在任何 `qz_tojs` 之前。
- **in-module 档的「接收者当对象」原语一律在宿主层写内存，不写物化副本**：POJO 无回写通道（只有数组有 `qz_arr_writeback`），`qz_tojs` 出来的是副本 → `delete o.x`/`delete a[i]`/`prop_set` 落副本就是静默 no-op。正确形态：属性名经 `qz_field_index_named` → 槽 `(i+1)*8` 写值或 undefined 句柄（`qz_pojo_materialize` 按显式键名单决定字段存在性：名单内 undefined 槽写自有属性 undefined，名单外未赋值槽跳过 ⇒ `in`/`keys`/JSON 自动跟上）；显式键名单位于 host `orderMap` / guest 对象私有 Symbol 隐藏数组（JS 反射不可见；旧字符串 `__qz_keys` 会泄漏到 `getOwnPropertyNames`），`usesKeyOrder` 必须覆盖 `in`/`hasOwn`/`getOwnPropertyDescriptor(s)`/`Reflect.ownKeys`/`hasOwnProperty` 等存在性观察；guest 展开槽复制从偏移 16 起（跳过偏移 8 的 `__cls` 写保护标记，否则冻结源展开把冻结标抄进 dst）；冻结/密封 POJO 也缓存，用 state+sig 判 arena 同位复用；换模块字段表 `__set_fields` 清 POJO 缓存（bump 地址跨模块复用）；数组元素写 undefined 句柄 + `qz_arr_fill` 见句柄即 `JS_DeleteProperty` 造真洞。`delete` 恒返回 true（emitter 硬编码，且 delete 不调 `prot_check`）→ 非 configurable/freeze 接收者无从拒绝。
- **契约面签名核对只比参数个数是盲区**：wasm 类型段不经 JS API 暴露，结果类型不符只在**产物真 import 该原语时**由引擎拒绝（`imported function does not match the expected type`，整模块实例化失败）。`obj_accessor` 曾 C 侧返回 i64 / 契约 void ⇒ 任何含字面量访问器的产物在 C 档起不来，而 125 项签名核对全绿。新增/改动原语时结果类型必须与 `consts.js` 逐字对齐；调用点丢弃返回值的，C 侧就写 `void`。
- **`g_accs`（运行期访问器表）以（对象句柄, nameId）为键 → 句柄跨调用回收即串味**：C 档不能把 wasm 闭包包成 JS 函数，访问器只能登记在宿主表里由 `prop_get`/`prop_set` 分派；同一形状第二次调用会命中陈旧条目（实测 `delete o.gv` 后 `o.gv = 9` 读回 undefined）。字面量方法（`object_set_method`/`object_set_method_key`）在 C 档无承载 → 构造期 loud。
- **`super.v` 走原型语义**：数据字段只存在实例上、不在原型链 → 读为 undefined；父 getter 照常调用；父方法作值 loud。动态父（运行期解析的 `class extends B`）的 `super.v` 读/写 loud，`super.m()` 走 `super_method_dyn` 按 home 的运行时父链派发。
- **静态字段的「类键」按档取**（`_staticClassKey`）：C 档键 = clsId（与 `static_get_dyn`/classMeta 同空间），独立档键 = 类名 strId。静态读写、`statics_ready`/`statics_mark`/`statics_has` 必须统一经该 helper；混用（如用 strId 写、clsId 读）在 strId≠clsId 时静默读 0。
- **静态方法/访问器内 `this` = 运行期接收者类**：`B.getX()` 调继承自 A 的静态方法时 `this === B`。读 `this.x` 沿运行期父链（C 档 classMeta parent 链 / 宿主 ctor `__proto__` 链）；写 `this.x` 写**接收者自有**静态（`static_set_dyn`），不是定义类；`this.x++/--`、复合赋值同理；私有静态 `this.#n` 的键 = `#定义类#名`（词法归属，不走接收者类）。惰性静态守卫必须覆盖接收者的整条父链（`_emitStaticsChainGuard`），只初始化接收者自身会让父链字段读到 undefined。
- **void 方法没有 wasm 返回值**：直调点与类方法蹦床都按**登记签名**判定（`wasm-encoder.funcResults`），不得按名字猜（`$ctor/$set` 规则漏掉 `: void` 静态/实例方法 → 调用点 `local.set` 栈失衡、产物校验失败）。C 侧蹦床 ABI 恒为 `(self,a0..a3) → i64`，被调 void 时补 undefined 占位。
- **类表达式/嵌套 class 声明的静态字段/静态块**：静态表按类名共享且只初始化一次，无法重放「每次求值重建静态状态」的 JS 语义 → 仅模块顶层 `const/let C = class {…}`（求值一次、类名稳定）受支持，其余编译期 loud 并给出改法。
- **未声明标识符读一律经 `qz.ref_get`（strId）运行期查全局**：globalThis 有 → 宿主句柄；无 → ReferenceError（loud、可 catch）。发射期静默 undefined 兜底已废除（违「静默错值 > loud」裁决）；唯一例外是 `typeof x` 规范特例——未声明标识符仍编译期常量 "undefined"。该原语三处必须同步：consts.js QZ 签名表 + 两档宿主面（qzvm.js `ref_get` / guest_entry.c `qz_guest_ref_get`），且每个调用点后紧跟 `_emitErrCheck`。
- **方法/构造器形参默认值与解构形参的 prologue 只在 `_mEnter` 内发射一次**，位置在 capMap/env 就绪之后、env 种子写入之前（与 emitFunc 同序）。提前发射（capMap 空）会让默认式中的捕获名落 ref_get 误抛 ReferenceError；发射两次则默认式重复执行、且 env 种子停留在形参原始值（被捕获的默认值进不了 env）。c44 即此双发射回归。
- **提取的类方法 strict this 语义**：类体恒 strict，`C.prototype.m` 读出的 HOST_HI wrapper 以调用点 thisArg 为 `this`，undefined/null **不**回填原实例——`c.m.call(null)` 抛 TypeError（与 V8 一致）；`method_call` 的 POJO/实例字段派发同时接受 HOST_HI 可调用体。
- **跨函数 throw 取回优先 `__take_err()`**：i64 **返回值**经 qzjs 的 WAMR 绑定是 BigInt（精确）；读 `__err` 全局则经 JS_NewInt64 落 Number，>2^53 的 tagged 句柄被舍成垃圾。旧产物无该导出时才退回全局读取。
- **P4 装配路径结案**：build.js 实参补齐 + take_err 后，glue_audit 与 compileTS 直连档对齐。剩余差异全是**宿主引擎差异**——oracle=V8(node) vs 生产档=qzjs(quickjs-ng)：Math.cbrt 精度、Intl 千分位/排序 collation（c2/c11）、WAMR/qzjs 栈深度（c7）。c22/c29 的 sort 差异**不再是宿主差异**：两档自实现确定性归并后，规范已定部分对 V8 归零，规范未定部分改由 `impldiff` 钉本实现值（见 [[aot-sort-deterministic-merge]]）。glue_audit 基线对导出函数须**裸调用**（`g(...args)`）——`exp[fn](...)` 会把 exports 泄进顶层函数的 this。


- **显式 undefined / 非枚举自有属性 / Error 子类（2026-12-29 批）**：自有属性元数据由 host 旁表（`orderMap`、`nonEnum`、`propFlags`、`extras`）与 guest 块旁元数据表（`qz_pmeta_t`：attrs + `has_extra` + extra 值）承载；新增原语 `field_non_enum(obj, nameId)`（consts/qzvm/guest 三处同步）。Error 子类 `super(msg, options)` 仅在 msg !== undefined 时写非枚举 `message`，仅在 options 为对象且 `in "cause"` 时写非枚举 `cause`，**不写自有 `name`**；`name`/`message` 默认值由 host `errBuiltinName`（沿 classMeta.parent 找最近 builtinParent）与 guest `qz_clsmeta_err_builtin` 回落到内建原型名/空串（`prop_get` 与 `in_op` 同步），`e.name = ...` 后才有自有键。`name`/`message` 读必须绕过字段直读快路径走 `prop_get`；含 Error 子类或 `Object.defineProperty` 时对象展开一律走 `obj_merge`（槽级复制会带上非枚举字段），`spread_order`/guest 均跳过非枚举键。`Object.defineProperty`/`defineProperties`/`Reflect.defineProperty` 值描述符缺省按规范（新属性 W/E/C 全 false，既有属性保留原 attrs），host `applyValueDesc` 与 guest `qz_mem_define_data_js` 同语义，guest extra 值/attrs 随 `qz_pojo_clear_props`（删除全部自有字符串属性，不止可枚举）与缓存刷新一致。已知边界：guest 的访问器描述符仍回落 JS 镜像路径（未接管）；V8 `Object.getOwnPropertyNames(e)`/own-check 里的 `stack` 自有性未合成（两档一致地只在 `.stack` 读取时由 `err_stack` 合成）。



- **访问器描述符 / 反射 / 删除清理（2026-12-29 批）**：`Object.defineProperty`/`Object.defineProperties`/`Reflect.defineProperty` 的 `{get,set}` 描述符在两档都落对象自有元数据：host 用 `dynAcc`（闭包/宿主函数引用 + enumerable/configurable），guest 用 `qz_pmeta_t.is_acc/get_clo/set_clo`（闭包 offset 0x7FFF 或宿主函数句柄），`getOwnPropertyDescriptor(s)` 返回真实 JS 函数句柄并在 `prop_get`/`prop_set`/`get_index`/`set_index` 统一分派；缺省 attrs 对既有属性保留、新属性默认 false；通用描述符（只含 attrs）按现有种类保留访问器或数据；数据↔访问器互转清旧槽；`delete` 同时清元数据/槽/extra/order。`Reflect.defineProperty` 纳入 `usesDynAcc`（compile-ts）。已知边界：符号键访问器描述符仍 loud（两档抛 TypeError）；非 configurable 重定义约束与 getter/setter 非函数的精确 TypeError 文案未强制。



- **Error 族实例自有 `stack` 隐式访问器（2026-12-29 batch 50）**：`Error`/`TypeError`/… 子类实例在未 delete 前自有 `stack` 为不可枚举、可配置的访问器（`get/set` 均 function），首次读取按当前 `name`（缺省沿 classMeta 内建父名）与 `message` 合成并缓存，之后改 `name` 不刷新；赋值仅改访问器值并保留 accessor；`delete e.stack` 置墓碑，此后重赋值转为可枚举数据属性并排到自有键末尾。host 用 `errStackState`（`off -> state | null` 墓碑）+ `errStackActive/GetTagged/SetTagged/Remove`，guest 用 `qz_pmeta_t.is_acc`：2=隐式 stack accessor、3=tombstone，并新增 `stack_set/stack_val` 缓存；emitter 对静态 `stack` 读写与 `++/--` 强制走 `qz.prop_get/prop_set`，动态键走 index 原语。**必须用实例 tag 区分 Error 实例与 POJO**：POJO `[0]=clsId` 常为 0 与首个 Error 类 id 撞车，host 所有 stack 判定须传 `inst`（`hi===INST_HI`），guest 须校验 `(tag>>48)==0x7FFE` 且 `fill_props` 带 `is_inst`；否则普通 POJO 会凭空多出 `stack` 键。已知边界：无自定义 ctor 的 `class E extends Error {}`（函数内 class 经动态类值路径）构造仍 loud `Cannot convert Error: x to a BigInt`，属既有动态类/宿主承载缺口；符号键访问器及 non-configurable 精确 TypeError 仍按既有边界。验证：`audit_corpus50` 3/3、`corpus48` 17/17、`corpus49` 6/6 及全部含 `extends Error` 的历史 corpus 串行 0 diff；`e2e_esemantics` 27/27、`test_aot` ALL PASS、`test_m6b_e2e`/`test_inmodule_guest_e2e` PASS。



- **符号键属性语义跨档对齐（batch 52，2026-12-29）**：host 用 `symProps` 记录（`kind:"data"/"acc"` + w/e/c + 闭包/宿主函数引用）并叠加 frozen/sealed/nonext 有效态；guest 用 `qz_symprop_t` 旁表（off + JSValue symbol 键 + 描述符/访问器），随 `__set_fields`/destroy 清理并在 `qz_pojo_fill_props` 物化、`qz_pojo_clear_props` 清除（`JS_GPN_SYMBOL_MASK`）。两档统一支持 symbol 的 `defineProperty/defineProperties/Reflect.defineProperty/getOwnPropertyDescriptor(s)`、accessor get/set、delete/configurable/frozen 规则、`in`/`hasOwn`、spread/rest、`Object.assign`/`obj_merge`；POJO spread 快路径由槽 memcpy 后追加 `qz.merge_symbols(dst,src)`（consts/qzvm/guest 三处 ABI 同步）复制 own enumerable symbol（getter 求值，目标为 data 属性）。动态元素写入错误检查（`_emitStoreElem`）补 block depth 记账，确保冻结对象写入 TypeError 可被 try/catch 捕获。新增 `audit_corpus52.js` 纳入 `e2e_esemantics`。


- **Reflect 属性操作跨档对齐（batch 54，2026-12-29）**：host 与 guest 的 `Reflect.set/deleteProperty/get/has/ownKeys/getOwnPropertyDescriptor/preventExtensions/isExtensible` 均支持 POJO/类实例内存与类原型链，覆盖字符串/symbol 键、访问器自定义 receiver、writable/configurable/frozen/sealed/non-extensible、Error name/message/stack、`Object.prototype` 回落。host 内存写入走旁表/槽，宿主对象字面量访问器用 `__qzClo` 直调 wasm 闭包保留 receiver；guest 字面量访问器对象句柄额外定义真实 JS accessor（`JS_DefinePropertyGetSet`）并保留 `g_accs` 供自定义 receiver 直调。`typeof` 对 symbol 句柄返回 `"symbol"`；`usesKeyOrder` 覆盖 Reflect 反射 API；数组 `Reflect.set/deleteProperty` 写回 wasm 块。`audit_corpus54.js` 25 例两档对齐。



- **类值反射跨档对齐（batch 55，2026-12-29）**：host `qzvm.js` 与 guest `guest_entry.c` 为类值（host `0x7FFD` ctor handle / guest `0x7FFE|clsId`）补齐 V8 反射面：`Object.keys/values/entries/getOwnPropertyNames/getOwnPropertySymbols/getOwnPropertyDescriptor(s)/hasOwn/freeze/seal/preventExtensions/isFrozen/isSealed/isExtensible`、`Reflect.ownKeys/has/get/set/deleteProperty/getOwnPropertyDescriptor/preventExtensions/isExtensible`、`Object.assign`/spread 的类值源与目标。类元数据序列化新增 `nameStrId/ctorLen/staticOrder/staticFieldOrder`（header 52）；静态字段字节码/动态存储继续走旁表；host 用 `clsStateMap`/`clsDelSet`/`clsFnCache`，guest 用 `g_statics`/`g_static_del`/`g_clsflags`/`clsmeta` 查找，并在 `__set_clsmeta` 重新注入时重置全部按程序编号的类状态（同一 libqzvm 实例多程序测试不串味）。静态成员查找沿 `classMeta.parent`（含继承 getter/setter/method 的 receiver 语义）；删除写墓碑使父链成员透出；只读/冻结/密封按描述符拒绝写入或删除并抛 TypeError。emitter：`(this as any).x` 经运行期类值属性路径，不再折叠成定义类的静态读；类值目标属性写走 `prop_set`（host 新增 `object_set` 类值分流）；spread 对 `0x7FFE` 类值用 `is_clsvalue` 排除 slot 合并；`C.x=...`/`static_set` 后补 `_emitErrCheck`。新增 `is_clsvalue`（consts/qzvm/guest 三处）。新增 `audit_corpus55.js`（18 例，host `audit_diff` 与 guest probe 双档 0 diff），接入 `e2e_esemantics.mjs`（89/89）；`test_aot.js`、`test_m6b_e2e.sh`、`test_inmodule_guest_e2e.sh` 全绿。



- **类值 defineProperty 跨档对齐（batch 56，2026-12-29）**：host `qzvm.js` 与 guest `guest_entry.c` 的类值自有属性统一为每类一张 canonical own-property 表（`clsStateMap.props` / `g_clsprops`），涵盖 `length`/`name`/`prototype`、静态字段/方法/访问器及 freeze/seal/extensible 状态；删除 `clsDefs`/`g_static_del`/`g_clsflags` 等补丁层。`Object.defineProperty`/`Object.defineProperties`/`Reflect.defineProperty` 按 V8 规则实现：新属性缺省 `w/e/c=false`，既有属性保留未给字段，non-configurable 校验（不可改 enumerable/configurable、不可 data↔accessor、writable=false 时 value 需 SameValue、accessor get/set 需同一函数值），data↔accessor 转换，`Reflect` Apply 失败返回 false、语法错误抛 TypeError，`Object.defineProperties` 先做全部描述符 ToPropertyDescriptor 校验再应用。guest 增加动态字符串键 intern 表，支持未出现在 emitter 字符串表中的运行期属性名；反射/枚举/展开/`Object.assign`/描述符读取均走同一张表。新增 `test/aot-corpus/audit_corpus56.js` 17 例并在 `e2e_esemantics` 注册。

- **派生冻结/密封判定与 well-known symbol 属性读取（batch 57，2026-12-30）**：`Object.isFrozen`/`Object.isSealed` 改为按实际自有属性描述符派生（host 类值 `clsIsFrozenDerived/clsIsSealedDerived` 遍历 canonical `clsStateMap.props`；host POJO/实例 `pojoIsSealedOrFrozen` 遍历 `pojoOwnStringKeys` + `symProps`；guest 类值 `qz_class_is_sealed_derived/qz_class_is_frozen_derived` 遍历 `g_clsprops`），不再只读 freeze/seal 标志。emitter `o[Symbol.x]` 读取改走真实 symbol 键的 `qz.get_index`（与写路径一致），不再折叠成内部 `"@@x"` 字符串；host/guest `get_index` 在实例 symbol 键未命中自有属性时回落类原型 getter/method（guest 方法提取仍 loud）。新增 `audit_corpus57.js` 18 例，host 全量 corpus 0 diff、guest e2e 124/124、test_aot/test_m6b_e2e/test_inmodule_guest_e2e 全 PASS。已知剩余边界：guest 类值 `C.prototype` 为空对象（原型反射未实现）、host/guest 字符串索引 `C["@@toStringTag"]` 仍与内部符号名冲突、类计算属性静态字段编译期 loud。



- **类原型对象与实例原型链跨档对齐（batch 58，2026-12-30）**：host `qzvm.js` 与 guest `guest_entry.c` 现在把 `C.prototype` 实体化为真实原型对象（`constructor`、非枚举方法/访问器、symbol 键、父类/内建原型链），实例物化时挂到该原型；原型与实例读取共用同一方法 wrapper 身份（guest `g_cls_inst_fn_cache`、host `mkInstMethod` + `originalProtoMethods`），并支持原型数据属性读取与方法覆写后的动态派发（`method_call` 检测原型当前值非编译期 wrapper 时调用覆盖函数）。`Object.getPrototypeOf`/`Reflect.getPrototypeOf` 符合类原型链语义。emitter 在程序触及 `.prototype`/`getPrototypeOf`/`isPrototypeOf` 时置 `usesProto`，让实例/POJO 内存读走 `qz.prop_get` 以回落原型链；`qz_pojo_keys_get` 改为只读自有隐藏键表，避免原型上的隐藏键列表污染实例物化；guest `in_op`/`Reflect.has` 对 Error 子类实例的 `stack` 不再继承 QuickJS `Error.prototype.stack`。新增 `test/aot-corpus/audit_corpus58.js`（11 例）并接入 `e2e_esemantics.mjs`（135/135）。



- **静态初始化重入 / guest 函数元数据 / 数组空槽 / 私有字段（batch 59，2026-12-30）**：`_emitStaticsGuardBody` 在进入静态初始化守卫后**先** `statics_mark` 再按源码序求值字段/static 块，修复 `static c = initC()` 而 `initC` 读取 `S.b` 时重入同一初始化序列导致 wasm 自递归栈溢出（c10 `static-block-order`，V8 `"5|6|12"`）；host/guest 两档同改。guest lambda 元数据表扩为每闭包 28 字节行（slot/synth/n/rest/fnLen/nameOff/nameLen，所有闭包而不只是 synthThis），`compile-ts.js` 产出 `fnLen`（首默认值/rest 前形参数）与 `displayName`，生产 loader 与 `test/m6b-poc/clsmeta_ser.mjs` 同步；`guest_entry.c` 物化闭包时设置 `.length`/`.name`。guest 数组回调（map/filter/forEach/some/every/reduce/reduceRight）用 `JS_HasProperty` 区分数值与空槽：空槽跳过、`map` 保留空槽、`reduce` 无初值找首个既有索引（全空槽抛 TypeError）；`new Array(3).filter/reduce` 对齐 V8。guest `qz_pojo_fill_props` 跳过 `#` 前缀私有字段键（实例 self 槽不进 Object.keys/反射面）。`e2e_esemantics.mjs` 纳入 `audit_corpus10.js`（159/159）；host corpus 全量 0 diff，`test_aot.js`、`test_m6b_e2e.sh`、`test_inmodule_guest_e2e.sh` 全 PASS。



- **guest 位运算 ToInt32 / 无符号右移（batch 60，2026-12-30）**：guest 原语的 `bnot`/`band`/`bor`/`bxor`/`shl`/`shr`/`ushr` 与 `to_i32` 统一用 `qz_bit_i32`（ECMAScript ToInt32：截断后 mod 2^32 再环绕，NaN/±Inf→0）替代 C `(int32_t)double` 强转；`ushr` 返回 unsigned 32-bit 数值（`-1 >>> 0 === 4294967295`），`shl/shr` 返回 signed int32。修复 guest 在越界操作数/负数上的静默错值（旧 corpus 中 `num-bitwise` 等）；`e2e_esemantics.mjs` 新增 `p60-bitwise-toint32`（160/160）。host 档 `qzvm.js` 的 `to_i32` 用 JS `x|0`、位运算用原生 JS 语义作为对照。



- **guest 环境索引 0 哨兵（batch 61，2026-12-30）**：`env_new` 现在保留索引 0 为「无环境」哨兵，真实环境层从 1 开始；`env_def`/`env_set`/`env_get` 拒绝/返回 undefined 处理 `envIdx<=0`，避免 emitter 以 `blk=0` 表示无父层时第一个真实环境成为后续环境的父层，导致 `env_set` 沿链覆写外层闭包变量（`closure-counter` 从 `"1|2|3"` 修正为 `"1|2|1"`，`makePair()` 各实例计数隔离）。`e2e_esemantics.mjs` 新增 `p61-closure-env-isolation`（161/161）。



- **guest `instanceof_op` 沿父链比对（batch 62，2026-12-30）**：静态类右值 `instanceof_op` 不再只比实例 clsId 直接相等，而是复用 `qz_clsmeta_item_off` 沿 `classMeta` 父链查找（与 `instanceof_dyn` 一致），修复 `b instanceof A` 对派生类实例返回 false 的问题；`e2e_esemantics.mjs` 新增 `p62-instanceof-parent` 覆盖三级继承与负例（162/162）。



- **guest 字符串关系比较按 UTF-16（batch 63，2026-12-30）**：`lt`/`gt`/`le`/`ge` 在两个操作数均为字符串时用 `JS_ToCStringLenUTF16` 按 UTF-16 code unit 字典序比较（ECMA IsLessThan）；混合类型仍走 `JS_ToFloat64` 数值比较。修复旧 corpus `str-compare` 中 `"a"<"b"` 等全部为 0 的问题；`e2e_esemantics.mjs` 新增 `p63-string-relational`（163/163）。



- **guest `+` 的 ToPrimitive(default)（batch 64，2026-12-30）**：guest `add` 不再把所有句柄当字符串直接 `JS_ToString` 拼接；对象先走 OrdinaryToPrimitive（`valueOf` 后 `toString`），任一 primitive 为字符串时做字符串拼接，否则数值相加；`string_concat` 复用同一 `qz_guest_add` 路径（对齐宿主 `toJS(a)+toJS(b)`）。修复 `1+true`、`!0+1`、数组/对象拼接以及类 `valueOf`/`toString` 分派（`n+1`、`""+n`、`String(n)`）；`e2e_esemantics.mjs` 新增 `p64-add-toprimitive`（164/164）。



- **guest 句柄表数组长度写入 + for-in 键枚举（batch 65，2026-12-30）**：`_emitStoreLength` 对 in-module 句柄表对象/数组（0x7FF9 且低 32 位低于 arena 基址）改走 `qz.set_index`，不再把句柄下标当内存基址写字段（`slice()` 结果 `b.length = 2` 正确截断）。guest `builtin` 新增 `Object.keysIn`：沿原型链收集自有及继承可枚举字符串键并去重，修复类实例与 POJO 的 `for-in` 键为空。`e2e_esemantics.mjs` 新增 `p65-array-length-forin`（165/165）。



- **Symbol.toPrimitive / 闭包 arguments / 静态类链式方法（batch 66，2026-12-30）**：guest `qz_to_primitive_default` 优先调用 `[Symbol.toPrimitive](hint)`（默认 hint="default"，返回对象/非函数抛 TypeError）；`_emitClosureCall` 对被调 lambda 标记 `_qzNeedsArgs` 时用 `_emitMethodArgsForProvider` 把全量实参写入 `__args`；guest `method_call` 的静态类分支改用 `qz_clsvalue_of` 识别所有类值而不仅是动态类表达式，修复 `M.inc().inc().get()`。`e2e_esemantics.mjs` 新增 `p66-symbol-toprimitive`、`p67-closure-arguments`、`p68-static-method-chain`（168/168）。



- **POJO 物化自引用/环处理（batch 67，2026-12-30）**：`qz_pojo_materialize` 新建与缓存命中路径在填充属性前先把缓存项标记为填充中（state=4）并插入缓存，递归物化同一 offset 时直接返回同一部分对象，填充成功后再恢复状态/冻结标记；自引用对象的 `JSON.stringify` 由 QuickJS 抛 TypeError 且可被 try/catch 捕获。`e2e_esemantics.mjs` 新增 `p69-json-circular`（169/169）。



- **typeof 动态类值 + 可选链调用接收者（batch 67，2026-12-30）**：`typeof` 的 0x7FFE 分支用 `qz.is_clsvalue` 区分类值（"function"）与实例（"object"）；可选调用 `o.m?.(...)`/`o.nested?.fn2?.(...)` 对属性访问求值接收者一次并通过 `qz.call_value` 第 7 参传入 `this`，修复 `arr?.map?.(...)`。e2e 新增 `p70-class-expr-typeof`、`p71-optional-chain-receiver`（171/171），corpus15 对应用例清零。



- **对象字面量计算键方法（batch 67，2026-12-30）**：`qz_guest_object_set_method_key` 不再抛错，改为把 `qz_closure_materialize` 包装的闭包经 `JS_ValueToAtom` 写到宿主对象，支持 `[Symbol.iterator]()` 自定义迭代器；corpus7 `iter-custom-symbol`、corpus15 `iterator-custom-object` 通过。新增 `p72-custom-symbol-iterator`（e2e 172/172）。



- **对象展开与 POJO 键序（batch 68，2026-12-30）**：`{...src}` 展开对句柄表对象（0x7FF9 低 32 位 < arena 基址）改走 `qz.obj_merge`，不再按内存槽复制（修复 spread getter 不触发/复制全字段）；`qz_pojo_clear_props` 保留隐藏键序 Symbol，`qz_pojo_fill_props` 的键名单循环不再跳过 extra 键（按名单顺序落属性），`spread_order` 无隐藏名单时回退自有可枚举键枚举。修复 corpus11 `prop-order-runtime-keys`/`rest-spread-objects`、corpus `num-to-string-radix-obj`、corpus18 `spread-getters`（除数组元素身份相等）；新增 `p73-spread-getters-order`（e2e 173/173）。



- **数组回调拦截限定数组接收者（batch 69，2026-12-30）**：`qz_array_callback_op` 对非 0x7FFB 接收者先检查 `JS_IsArray`，非数组返回 `QZ_NO_CALLBACK_OP`，使 `Map.prototype.forEach` 落到宿主 JS 方法并以闭包回调执行；修复 corpus21 `map-set-operations`，新增 `p74-map-foreach-callback`（e2e 174/174）。



- **缓存对象/数组身份回映（batch 70，2026-12-30）**：`qz_ret` 对来自 `g_pojo_cache` / `g_arr_cache` 的 JS 对象/数组返回其原内存句柄（0x7FF9 POJO、0x7FFE 实例、0x7FFB 数组），恢复 Object.assign 嵌套引用共享、Map 存取同一数组、展开元素 `===`；`spread_into` 在返回内存数组句柄前先 `qz_arr_writeback` 写回迭代结果。修复 corpus13 `object-assign-shallow`、corpus5 `nested-container`、corpus18 `spread-getters`/`map-set-identity-deep`/`array-from-holes-length`；新增 `p75-object-array-identity`（e2e 175/175）。



- **动态调用 rest 形参闭包打包（batch 71，2026-12-30）**：闭包元数据 `[off+16]` 标志改为位域（bit0=arrow，bit1=rest），guest 箭头判定改 `&1`；`qz_guest_closure_call` 在收到溢出数组且闭包带 rest 标志时，将 `a0..a2` + 溢出数组重建为 rest 数组放入 rest 槽（支持 `(...xs)` 与前缀固定参），修复 corpus12 `higher-order-callbacks-arities`；新增 `p76-dynamic-rest-closure`（e2e 176/176）。



- **空值属性访问抛 TypeError（batch 72，2026-12-30）**：`qz_guest_prop_get` / `qz_guest_prop_set` 在接收者为 null/undefined 时抛 TypeError（写 `qz_set_throw`），read/write 发射点的 `_emitErrCheck` 捕获并转入 catch；修复 corpus14 `undefined-access-matrix`/`this-bind-matrix`、corpus17 `error-shapes`；新增 `p77-nullish-property-throws`（e2e 177/177）。


- Batch 73 (2026-12-30): object spread/assign now boxes primitive string sources (`obj_merge`) and routes >4-arg `Object.assign` with a memory target through memory merges (`builtin_spread`); dynamic rest closures with <4 args pack provided slots; array spread converts holes to undefined; fast push/pop sync cached JS arrays (`arr_cache_push`/`arr_cache_pop`) so `values()` iterators stay live; guest missing method lookups throw TypeError. Fixes corpus13/25/30/33/37 cases; e2e_esemantics 182/182.


- Batch 74 (2026-12-30): guest `instanceof_op`/`instanceof_dyn` now dispatch static `Symbol.hasInstance` (`@@hasInstance`) methods along the class chain and check JS prototype chains for host-object receivers (`B.prototype instanceof A`). Fixes corpus27 `instanceof-custom-hasinstance` and corpus35 `static-inherit-super`; e2e_esemantics 183/183.


- Batch 75 (2026-12-30): array destructuring now uses `iter_array_n(iterable, limit)` so the guest and standalone hosts stop after the pattern length and call `iterator.return()` while open (rest patterns pass -1). Fixes corpus37 `iterator-early-exit`; e2e_esemantics 184/184.


- Batch 76 (2026-12-30): guest `bigint_binop` now runs QuickJS BigInt operators on full values instead of `JS_ToBigInt64` truncation (fixes corpus39 `bigint-huge`); guest `Reflect.construct` on class values uses `new_dynamic` (fixes corpus28 `reflect-construct-ownkeys`). e2e_esemantics 186/186.


## Timeline

- time: 2026-10-19T18:41:21
  kind: decision
  summary: "Created this page: AOT 跨档语义一致性：闭包/数组/动态类的两档对齐"
  source: created via brain create-page
  affects: [aot-cross-tier-semantics]

- time: 2026-10-19T18:41:58
  kind: decision
  summary: "两档语义必须等价；闭包不可物化、数组方法 C 侧自派发并写回、动态类父链就地改写"
  source: brain update-truth
  affects: [aot-cross-tier-semantics]

- time: 2026-10-19T23:27:44
  kind: note
  summary: "已知静默错值缺口：类表达式的类方法捕获外层**局部**变量（get label(){return lab}）两档都返回 undefined——类 env 建立时机依赖 statics guard/class_value，局部变量捕获未覆盖。改动前后一致，非本轮回归。loud 化需重构 statics 键。"
  affects: [aot-cross-tier-semantics]

- time: 2026-10-20T12:56:07
  kind: decision
  summary: "差分审计引入 unsupported 登记：corpus 条目标 unsupported 后，AOT 必须 loud 报错才算通过（静默错值仍判失败，已用返回 42 的桩验证）。当前登记 3 项固有未实现：generator-function（yield→状态机）、async-function（需 Promise/微任务）、object-fromentries-iter（generator 参与迭代）。AOT 侧无协程/微任务基础设施，属 P2 级工程，不在当前路线。"
  source: "src/qzvm/aot/audit_diff.js:52-57 + audit_corpus7/38 标注"
  affects: [aot-cross-tier-semantics]

- time: 2026-10-21T01:45:51
  kind: note
  summary: "补齐 C 侧可捕获异常通道：新增 qz.take_err（C 侧 g_throw_val 槽 → handle 表 → 产物 __err）。reduce 空数组无初值、冻结对象写入改抛真 TypeError（此前静默返回 undefined），emitter _emitErrCheck 在 in-module 档先轮询 take_err（仅 __err==0 时，避免覆盖用户 throw）。已验：a.reduce(fn) 空数组、throw new TypeError 均被 catch 捕获且 name/message 正确；两档回归 13 项全 PASS。遗留：POJO（wasm 内存布局对象）在 C 侧 qz_tojs 无映射 → Object.keys(freeze 对象) 返回空、冻结写入对 POJO 无效，属既有架构边界，非本轮引入。"
  affects: [aot-cross-tier-semantics]

- time: 2026-10-31T16:59:15
  kind: reversal
  summary: "推翻 2026-10-19 note：类表达式捕获外层局部变量的静默 undefined 缺口已消除。工厂返回的 class 表达式每次求值经 class_expr_value 克隆类元并各建一份 env（class_env_get 按实例 clsId 取），字段初值/方法/构造器共享该 env；方法自有同名局部/形参遮蔽时建子 env（类 env 作 __parent），种子写入用 env_def 落本层，写回不污染共享类 env。剩余形状改为编译期 loud 并给出改法：函数/块内 class 声明（提升到模块级）、const C = class 别名（类值不物化）、静态字段初值/静态块引用非模块级局部（首次静态访问才执行）。附带修 _collectLocals/_collectScopeFnDecls 下探进类体/对象方法体致外层参数槽被同名 let 顶掉（静默读 0）、_capturesOf 类型注解误捕获与嵌套作用域缺失。验证：test_aot ALL PASS、audit_diff 43 批 949/949、glue_audit c43 20/20、stress 3 轮 2847 例 0 diff（峰值 rss 453MiB）、zod 125/125 wasm 5945/21111 基线不变。"
  source: "src/qzvm/aot/audit_corpus43.js + emit/emitter.js collectClasses/_mEnter + emit/compile-ts.js declaredNames"
  affects: [aot-cross-tier-semantics]

- time: 2026-10-31T18:37:17
  kind: decision
  summary: "追加两条硬约束：静态成员捕获 env 必须走 class_env_get_static（self=类值）；super.v 走原型语义 + 动态父 super.m 经 super_method_dyn"
  source: "src/qzvm/aot/audit_corpus44.js + emit/emitter.js/emit/tagged.js + qzvm.js/guest_entry.c"
  affects: [aot-cross-tier-semantics]

- time: 2026-10-31T18:37:22
  kind: decision
  summary: "P4 第 44 批收敛：① 静态方法/getter/setter 捕获工厂局部——self 是类值，env 改由新原语 class_env_get_static 读取（宿主 __qzClsId / C 档类值低 32 位）；_inStaticMethod 须在 _mEnter 前置位/复位；clsMetaBuild 补 staticGetters/staticSetters，宿主档 defineProperty 装到类对象，C.g / C.g=v 动态读写与 JS 一致。② C 档动态类值（class_expr_value 克隆）成员访问统一 loud（qz_dyncls_loud，仅 g_dyncls 克隆 id；静态类值不变）——低 32 位是 clsId 不是实例 offset，此前静默读垃圾。③ super.v 改原型语义（数据字段 undefined，父方法作值 loud），动态父 super.m 新增 super_method_dyn 两档按运行时父链派发。④ 箭头继承 arguments（外层函数把实参数组种进 env）；对象字面量方法/访问器/函数表达式合成闭包沿用原始形参节点（默认值/解构/rest 不再丢）。已知缺口仅剩类表达式静态字段/静态块（不初始化、动态读 NaN）与 const K = class 别名（编译期 loud）。验证：test_aot ALL PASS、audit_diff c44 41/41、glue_audit c44 41/41（C 档 9 例 loud 全按预期报错）、in-module e2e 14 套全 PASS、stress_aot 44 批 990 例 2 轮 1980 例 0 diff（429s，峰值 rss 497MiB）。"
  source: "src/qzvm/aot/audit_corpus44.js + emit/emitter.js _synthArrowWithParams/_inStaticMethod + emit/tagged.js super/arguments + qzvm.js/guest_entry.c class_env_get_static/super_method_dyn/qz_dyncls_loud"
  affects: [aot-cross-tier-semantics]

- time: 2026-10-31T20:08:31
  kind: decision
  summary: "追加静态字段类键/静态 this 接收者/void 方法签名/类表达式静态 loud 四条硬约束"
  source: "src/qzvm/aot/audit_corpus45.js + emit/tagged-core.js _staticClassKey + emit/tagged.js static this + wasm-encoder funcResults"
  affects: [aot-cross-tier-semantics]

- time: 2026-10-31T20:15:45
  kind: decision
  summary: "P4 第 45 批：静态字段类键按档统一（_staticClassKey：C=clsId / 宿主=类名strId），静态方法/访问器内 this=运行期接收者类（读沿父链、写接收者自有 static_set_dyn、私有静态#定义类#名、守卫整条父链），void 方法调用点/蹦床按登记签名（funcResults）补 undefined，类表达式/嵌套类静态 loud（仅模块顶层 const C=class 支持）。验证：test_aot ALL PASS；audit_diff 45 批 1014 例全量 0 diff（c45 23/23）；glue_audit c41–c45 全绿；in-module e2e 14 套+concat 全 PASS；stress_aot 45 批 1014 例 2 轮 2028 例 0 diff（445s，峰值 rss 499MiB）。附带发现：全量 glue_audit 扫 c1–c40 暴露既有 glue 装配路径差异（HEAD 抽样一致，非本批回归），留作后续 P4 目标。"
  source: "src/qzvm/aot/audit_corpus45.js + emit/tagged-core.js/emit/tagged.js + wasm-encoder.js funcResults + e2e_statics"
  affects: [aot-cross-tier-semantics]

- time: 2026-11-03T11:50:47
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "P4 glue 装配对齐批次（c14/c28/c44 修复 + 环境差分类）"
  affects: [aot-cross-tier-semantics]

- time: 2026-11-03T11:50:53
  kind: note
  summary: "旧注（2026-10-19）的类表达式方法捕获外层局部静默 undefined 缺口已变编译期 loud（[tagged] const K = class 捕获外层局部…），仍未实现、未登记 unsupported；c44 修复的是声明期默认值捕获（工厂/类 env 路径），两者不同机制"
  source: "/tmp/labelgap 探针 + emitter 报错文案"
  affects: [aot-cross-tier-semantics]

- time: 2026-11-04T08:52:02
  kind: decision
  summary: "glue_audit 引入 envdiff 登记机制：V8-oracle 与 qzjs/quickjs-ng 生产档的实现相关差（Math.cbrt 精度、Intl 缺失、矛盾 comparator 的 sort 细节、栈容量）仅逐条登记后按 ENV 通过（容量类允许产物抛/基线出值），构建 error 仍 FAIL——登记面=已裁决面，不掩盖装配回归；不引入引擎 polyfill（会破坏 C 档对齐）。c44 补登 cls-alias 方法体/访问器捕获模块顶层局部（编译期 loud，现已入门禁）"
  source: "src/qzvm/aot/glue_audit.js + audit_corpus2/3/7/11/20/22/28/29/33/44"
  affects: [aot-cross-tier-semantics]

- time: 2026-11-04T10:27:49
  kind: decision
  summary: "内建类两档对齐结案：new 走独立原语 qz.new_builtin(nameId,n,a0..a3,ovf)（construct 与 call 在 ABI 上必须可分 + 需要 n），构造结果两档统一 0x7FFD 宿主承载，Map/Set/WeakMap/WeakSet/Proxy 普通调用两档一律可捕获 TypeError（文案对齐 V8）。详见 [[aot-host-builtin-carrier]]。"
  source: "c44 内建宿主承载批次"
  affects: [aot-cross-tier-semantics, aot-host-builtin-carrier]

- time: 2026-11-06T00:19:29
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "sort 自实现批次：数组镜像重灌约束 + c22/c29 sort 差异归类推翻"
  affects: [aot-cross-tier-semantics]

- time: 2026-11-06T00:19:37
  kind: reversal
  summary: "推翻 2026-11-04 的 envdiff 登记：c22/c29 的 sort 差异原判为「宿主引擎差异（V8 TimSort vs quickjs-ng）」，实为**把排序委托给引擎**的后果。现两档各自实现同一确定性稳定归并（趟数/区间/平手取左固定 ⇒ 比较序列仅由长度决定），结果：① 规范已定的 sort 行为（默认 ToString 码元序、稳定性、undefined 落尾且尾部写 present-undefined、comparefn 非可调 → 真 TypeError 文案）两档对 V8 oracle 全等，envdiff 登记撤销；② 规范未定的两支（矛盾 comparator 的结果、比较调用次数）改用新登记的 impldiff+want 钉本实现值（比 envdiff 严：静默改序必失败）。验证：audit_diff c22 20/20、c29 23/23 全 0 diff；glue_audit c22 20/20（1 IMPL）、c29 23/23（2 IMPL）；e2e_cross_tier 38 项跨档一致。"
  source: "src/qzvm/aot/{qzvm.js,guest_entry.c,sortwork.ts,audit_diff.js,glue_audit.js,audit_corpus22.js,audit_corpus29.js} + test/m6b-poc/e2e_cross_tier.mjs"
  affects: [aot-cross-tier-semantics, aot-sort-deterministic-merge]

- time: 2026-11-06T00:19:44
  kind: decision
  summary: "补硬约束：C 侧「arena 块偏移 → JS 数组」镜像缓存**命中也必须重灌**（新增 qz_arr_fill，反向配对 qz_arr_writeback，长度收缩要显式截尾）。该静默错值由 sort 跨档覆盖暴露：sortNumCmp 只在 mix.ts 用例先跑时返回 ——复用块读回更早那个数组的 0 长镜像。"
  source: "src/qzvm/guest_entry.c: qz_arr_fill + qz_tojs 的 0x7FFB 分支"
  affects: [aot-cross-tier-semantics]

- time: 2026-11-06T03:20:44
  kind: decision
  summary: "推翻「C 档动态类值成员访问未实现」条目；补四条硬约束：0x7FFE 一名两值须量级门、接收者当对象的原语必须写内存不写副本、契约面结果类型盲区、g_accs 句柄回收串味"
  source: "src/qzvm/guest_entry.c + src/qzvm/aot/emit/emitter.js + src/qzvm/aot/mix.ts"
  affects: [aot-cross-tier-semantics]

- time: 2026-11-06T03:20:55
  kind: reversal
  summary: "推翻本页旧硬约束「C 档动态类值成员访问未实现 → qz_dyncls_loud 统一抛 TypeError」：类值接收者的静态方法、静态 getter/setter、静态字段读写与字段删除在 in-module 档已按 clsId 反查 classMeta + g_statics 实现，跨档逐位一致（dynwork.ts 9 例）。仍 loud 的是本层无法表达的反射面：下标键 C[k]、k in C、String(C)、展开类值、Object.keys/freeze/assign。"
  source: "src/qzvm/aot/dynwork.ts + test/m6b-poc/e2e_cross_tier.mjs (68 项跨档)"
  affects: [aot-cross-tier-semantics]

- time: 2026-11-06T03:21:24
  kind: note
  summary: "本轮登记的表示边界与欠账（非本轮引入，均已在代码注释/README 标注）：① 恒返回 true 且不调 prot_check（emitter tagged.js 硬编码）→ 非 configurable / 已 freeze 的接收者拒绝不了，两档同；②「已删除/从未赋值」与「显式 = undefined」同形（POJO 槽与数组槽共用），只有 map/forEach 这类跳过洞的遍历可观测；③类值的反射面仍 loud：下标键 C[k]、k in C、String(C)/模板插值、展开类值、Object.keys/freeze/assign；④g_accs 句柄回收串味 → 字面量访问器同一形状第二次调用丢写（delAccessor 探针只钉到摘除访问器）；⑤字面量方法在 C 档无承载 → 构造期 loud；⑥ 别名捕获外层局部（emitter 编译期拒绝）与 C 档闭包内 arguments（宿主写不了产物 __args）仍是欠账。"
  source: "src/qzvm/guest_entry.c (qz_slot_delete/qz_arr_fill/qz_acc_delete_named) + src/qzvm/aot/emit/tagged.js:1416"
  affects: [aot-cross-tier-semantics]

- time: 2026-11-06T03:21:36
  kind: note
  summary: "更正上一条 note（反引号被 shell 吃掉，条目残缺）——本轮登记的表示边界与欠账：(1) delete 恒返回 true 且不调 prot_check（emit/tagged.js:1416 硬编码），非 configurable / 已 freeze 的接收者无从拒绝，两档同；(2) 「已删除/从未赋值」与「显式赋 undefined」同形（POJO 字段槽与数组元素槽共用），只有 map/forEach 这类跳过洞的遍历可观测；(3) 类值的反射面仍 loud：下标键 C[k]、k in C、String(C)/模板插值、展开类值、Object.keys/freeze/assign；(4) g_accs 以对象句柄为键、句柄跨调用回收 → 字面量访问器同一形状第二次调用丢写，delAccessor 探针因此只钉到「摘除访问器」；(5) 字面量方法在 C 档无承载 → object_set_method/object_set_method_key 改构造期 loud；(6) const K = class 别名捕获外层局部（emitter 编译期拒绝）与 C 档闭包内 arguments（宿主写不了产物 __args）仍是欠账。"
  source: "src/qzvm/guest_entry.c (qz_slot_delete/qz_arr_fill/qz_acc_delete_named) + src/qzvm/aot/emit/tagged.js"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-28T20:18:46
  kind: decision
  summary: "推翻旧表示边界②：显式 undefined 自有属性由显式键名单承载（host orderMap / guest 私有 Symbol 隐藏数组，修掉 __qz_keys 反射泄漏）；usesKeyOrder 覆盖 in/hasOwn/descriptor/ownKeys；spread 槽复制跳过 __cls 偏移并补冻结/密封缓存 state+sig；换字段表清 POJO 缓存；e2e_esemantics(16 例) 接入 m6b 与 CI in-module job"
  source: "src/qzvm/aot/qzvm.js + emit/compile-ts.js + emit/tagged.js + guest_entry.c + test/aot-corpus/audit_corpus48.js + test/m6b-poc/e2e_esemantics.mjs"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T09:59:04
  kind: decision
  summary: "非枚举自有属性 / guest defineProperty 值描述符 / Error 子类 name/message/cause 两档对齐"
  source: "src/qzvm/aot/qzvm.js + src/qzvm/guest_entry.c + src/qzvm/aot/emit/{tagged,emitter,compile-ts,consts}.js + test/aot-corpus/audit_corpus48.js"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T09:59:04
  kind: decision
  summary: "Error 子类 message/cause 非枚举自有、name/message 继承回落；guest Object.defineProperty/defineProperties/Reflect.defineProperty 值描述符落块内元数据 extras（attrs/extras + clear_props 全字符串删除 + obj_merge 写内存）；spread 跳过非枚举；audit_corpus48 增两用例，host 全量 corpus/audit + test_aot + m6b e2e + in-module e2e_esemantics(18/18) 全绿"
  source: "src/qzvm/guest_entry.c + src/qzvm/aot/qzvm.js + audit_corpus48 + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T10:32:39
  kind: decision
  summary: "访问器描述符/反射/删除清理双档对齐（dynAcc + qz_pmeta is_acc + Reflect.defineProperty usesDynAcc）"
  source: "src/qzvm/aot/qzvm.js + src/qzvm/guest_entry.c + src/qzvm/aot/emit/compile-ts.js + test/aot-corpus/audit_corpus49.js + test/m6b-poc/e2e_esemantics.mjs"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T10:32:39
  kind: decision
  summary: "访问器描述符双档对齐：host dynAcc 与 guest qz_pmeta_t.is_acc（闭包/宿主函数引用）承载 get/set/enumerable/configurable；defineProperty/defineProperties/Reflect.defineProperty 走元数据并在 prop_get/prop_set/index 分派，getOwnPropertyDescriptor(s) 返回真实函数句柄；通用描述符保留既有种类，数据↔访问器互转清槽，delete 清元数据；Reflect.defineProperty 纳入 usesDynAcc。audit_corpus49 新增 6 例（含实例、动态键、setter-only、Reflect），host 全量 corpus 48/48 与 in-module e2e_esemantics 24/24 全绿；test_aot、test_m6b_e2e、test_inmodule_guest_e2e 全 PASS。已知边界：符号键访问器仍 loud，non-configurable 重定义/非函数 getter 的精确 TypeError 未强制。"
  source: "src/qzvm/aot/qzvm.js + src/qzvm/guest_entry.c + src/qzvm/aot/emit/compile-ts.js + test/aot-corpus/audit_corpus49.js + test/m6b-poc/e2e_esemantics.mjs"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T11:16:44
  kind: decision
  summary: "Error 族实例自有 stack 隐式访问器双档对齐（状态机/墓碑/键序/INST-vs-POJO 门）"
  source: "src/qzvm/aot/qzvm.js + src/qzvm/guest_entry.c + src/qzvm/aot/emit/{emitter,tagged}.js + test/aot-corpus/audit_corpus50.js + test/m6b-poc/e2e_esemantics.mjs"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T11:16:44
  kind: decision
  summary: "Error 族实例自有 stack 访问器双档对齐：隐式 accessor 首次读取按当前 name/message 合成并缓存，赋值保留 accessor，delete 墓碑后重赋值变可枚举数据并排末尾；host errStackState + guest qz_pmeta is_acc 2/3；emitter 静态 stack 读写/++-- 强制 prop_get/prop_set；修复 POJO clsId=0 与首个 Error 类冲突（host 传 inst、guest 校验 INST tag + fill_props is_inst）。audit_corpus50 3/3，corpus48 17/17，corpus49 6/6，全部 extends Error 历史 corpus 串行 0 diff；e2e_esemantics 27/27，test_aot/test_m6b_e2e/test_inmodule_guest_e2e PASS。已知边界：函数内 bare class extends Error 仍 loud。"
  source: "src/qzvm/aot/qzvm.js + src/qzvm/guest_entry.c + src/qzvm/aot/emit/{emitter,tagged}.js + test/aot-corpus/audit_corpus50.js + test/m6b-poc/e2e_esemantics.mjs"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T11:48:42
  kind: decision
  summary: "batch 51 属性描述符/不可配置/扩展性对齐（两档）：Object.defineProperty/defineProperties/Reflect.defineProperty 按 ES ValidateAndApply 校验——Object 在语法错误(混用 data/accessor、非函数 getter/setter)与 Apply 失败(不可扩展新增、non-configurable 冲突)均抛 TypeError，Reflect 语法错误抛 TypeError 而 Apply 失败返回 false；Object.defineProperties 先对全部描述符做 ToPropertyDescriptor 语法校验再落定义。host 新增 hostPropState/validatePropDesc，正确计算 exists/attrs/isAcc 默认值、互转保留 attrs、同值 SameValue 校验；protGuard/markAllProps 覆盖 dynAcc/extras/order/stack，sealed 允许既有可写属性写、nonext 仅拒绝新增、freeze 拒绝写；delete 不可配置/冻结/密封属性抛 TypeError，静态与动态 delete 均 _emitErrCheck，失败不删键序。guest 新增 qz_mem_state + qz_mem_check_write/delete，pmeta 属性与字段槽/显式键名单/标志合并判定；extensibility 标志改位掩码(FROZEN=1|SEALED=2|NONEXT=4, 原 preventExtensions 误映射 SEALED 修正)；materialize 处理 preventExtensions 状态并在清缓存失败时重建且迁移显式键名单；q_mem_define_* 返回 0/1(Apply)/2(语法)/-1，descriptor attrs 正确落 pmeta 并刷新物化缓存；prop_set/set_index/prop_delete/delete_index/prot_check 均执行写删约束，getter-only 写入抛 TypeError。验证：audit_corpus51 10/10、全量 corpus 0 diff、test_aot ALL PASS、test_m6b_e2e/in-module guest e2e 与 e2e_esemantics 37/37 PASS。"
  source: "src/qzvm/aot/qzvm.js + src/qzvm/guest_entry.c + src/qzvm/aot/emit/tagged.js + test/aot-corpus/audit_corpus51.js + test/m6b-poc/e2e_esemantics.mjs"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T13:19:56
  kind: decision
  summary: "batch 52：symbol 键属性描述符/accessor/删除/冻结/spread/assign 两档对齐 + merge_symbols"
  source: qzvm.js guest_entry.c tagged.js consts.js audit_corpus52.js
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T13:19:56
  kind: decision
  summary: "batch 52 完成 symbol-key 属性语义跨档对齐：symProps/qz_symprop_t 描述符表、defineProperty(s)/gOPD(s)、accessor、delete/freeze、in/hasOwn、spread/rest/assign/obj_merge 复制 symbol，新增 qz.merge_symbols；_emitStoreElem 修正 try/catch 块深度；corpus52 9 例 + e2e 46/46 通过"
  source: src/qzvm/aot/qzvm.js src/qzvm/guest_entry.c src/qzvm/aot/emit/tagged.js src/qzvm/aot/emit/consts.js test/aot-corpus/audit_corpus52.js
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T14:09:31
  kind: decision
  summary: "batch 54：Reflect 属性语义跨档对齐（set/delete/get/has/ownKeys/gOPD/extensible + 字面量访问器 + 数组写回）"
  source: "src/qzvm/aot/qzvm.js + src/qzvm/guest_entry.c + src/qzvm/aot/emit/{tagged,compile-ts}.js + test/aot-corpus/audit_corpus54.js + test/m6b-poc/e2e_esemantics.mjs"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T14:09:31
  kind: decision
  summary: "batch 54 完成 Reflect 属性语义跨档对齐：host/guest Reflect.set/deleteProperty/get/has/ownKeys/gOPD/preventExtensions/isExtensible 覆盖 POJO/类实例/类原型/Error/宿主对象字面量访问器、symbol 与字符串键、receiver、frozen/sealed/nonext；guest 字面量访问器补真实 JS accessor + g_accs 字节查找；数组 Reflect.set/deleteProperty 写回；typeof symbol 与 usesKeyOrder/Reflect 覆盖；audit_corpus54 25 例 + e2e_esemantics 71/71 + 全量 corpus 0 diff + test_aot + test_m6b_e2e + test_inmodule_guest_e2e 全 PASS"
  source: "src/qzvm/aot/qzvm.js + src/qzvm/guest_entry.c + src/qzvm/aot/emit/{tagged,compile-ts}.js + test/aot-corpus/audit_corpus54.js + test/m6b-poc/e2e_esemantics.mjs"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T15:09:18
  kind: decision
  summary: "batch 55：类值反射跨档对齐"
  source: batch 55 class value reflection
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T15:09:18
  kind: decision
  summary: "batch 55：类值反射跨档对齐（静态字段/方法/访问器/符号/反射/冻结/删除父链透出/Object.assign/spread），__set_clsmeta 重置 guest 类状态；新增 audit_corpus55.js 18 例"
  source: batch 55
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T15:59:50
  kind: decision
  summary: "batch 56：类值 own-property canonical 表 + Object/Reflect.defineProperty 跨档对齐 + audit_corpus56 17 例"
  source: "src/qzvm/aot/qzvm.js, src/qzvm/guest_entry.c, test/aot-corpus/audit_corpus56.js"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T15:59:50
  kind: decision
  summary: "batch 56 类值 property 表收拢为 canonical own-property 表；host/guest defineProperty/defineProperties/Reflect.defineProperty 对齐 V8，guest 支持动态属性名；audit_corpus56 17/17 + 全量 corpus/e2e/test_aot 通过"
  source: "CHANGELOG.md batch56; test/aot-corpus/audit_corpus56.js"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-29T16:00:20
  kind: decision
  summary: "修复 compiled_truth 误含旧 Timeline；恢复正文并保留 batch 56 canonical own-property 表结论"
  source: "brain read-page snapshot; batch 56 implementation"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T14:05:23
  kind: decision
  summary: "batch 57：派生 isFrozen/isSealed + well-known symbol 读取跨档对齐；audit_corpus57 18/18"
  source: "src/qzvm/aot/qzvm.js + src/qzvm/guest_entry.c + src/qzvm/aot/emit/tagged.js + test/aot-corpus/audit_corpus57.js"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T14:49:07
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "src/qzvm/aot/emit/compile-ts.js + qzvm.js + guest_entry.c + test/aot-corpus/audit_corpus58.js"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T14:49:07
  kind: decision
  summary: "类原型对象与实例原型链跨档对齐（batch 58）：C.prototype 实体化、方法身份共享、原型数据属性/覆写派发、usesProto、隐藏键自有化、Error stack in/Reflect.has 过滤，新增 corpus58 11 例"
  source: "src/qzvm/aot/emit/compile-ts.js + qzvm.js + guest_entry.c + test/aot-corpus/audit_corpus58.js"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T15:15:07
  kind: decision
  summary: "静态初始化先 mark 防重入；guest 闭包 length/name、数组空槽、私有字段反射对齐"
  source: "src/qzvm/aot/emit/tagged-core.js + emit/compile-ts.js + qzc_loader_source.js + guest_entry.c + e2e_esemantics corpus10"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T15:15:07
  kind: decision
  summary: "batch 59：静态初始化守卫提前 statics_mark 修复递归；guest 函数 length/name 元数据、数组回调空槽、私有字段键过滤对齐 V8；e2e corpus10 159/159"
  source: "audit_corpus10 + guest_entry.c + tagged-core.js"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T15:29:03
  kind: decision
  summary: "guest 位运算/位移统一 JS ToInt32，ushr 返回无符号 32 位"
  source: "guest_entry.c qz_bit_i32 + e2e_esemantics p60-bitwise-toint32"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T15:29:03
  kind: decision
  summary: "batch 60：guest bnot/band/bor/bxor/shl/shr/ushr/to_i32 用 ToInt32 替换 C 强转，修正越界/负数位运算；e2e 160/160"
  source: "guest_entry.c + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T15:40:04
  kind: decision
  summary: "guest env 索引 0 预留哨兵，真实环境从 1 开始避免闭包共享"
  source: "guest_entry.c env_new/env_def/env_get/env_set + e2e_esemantics p61-closure-env-isolation"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T15:40:04
  kind: decision
  summary: "batch 61：guest env 0 保留为无环境哨兵，修复不同 make()/makePair() 实例共享父层闭包变量；e2e 161/161"
  source: "guest_entry.c + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T15:53:30
  kind: decision
  summary: "guest instanceof_op 沿 classMeta 父链比对"
  source: "guest_entry.c instanceof_op + e2e_esemantics p62-instanceof-parent"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T15:53:30
  kind: decision
  summary: "batch 62：guest instanceof_op 沿 classMeta 父链查找，修复派生类 instanceof 基类；e2e 162/162"
  source: "guest_entry.c + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T16:04:29
  kind: decision
  summary: "guest lt/gt/le/ge 对字符串按 UTF-16 code unit 比较"
  source: "guest_entry.c qz_js_str_cmp + e2e_esemantics p63-string-relational"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T16:04:29
  kind: decision
  summary: "batch 63：guest 关系运算字符串按 UTF-16 字典序比较；e2e 163/163"
  source: "guest_entry.c + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T16:20:13
  kind: decision
  summary: "guest add/string_concat 实现 JS + ToPrimitive(default) 与数值/字符串分支"
  source: "guest_entry.c qz_to_primitive_default/qz_guest_add/string_concat + e2e_esemantics p64-add-toprimitive"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T16:20:13
  kind: decision
  summary: "batch 64：guest add/string_concat 实现 JS + ToPrimitive 语义，修复 boolean/对象 valueOf 拼接与加法；e2e 164/164"
  source: "guest_entry.c + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T16:30:41
  kind: decision
  summary: "修复 guest handle-table 数组 length 写入与 Object.keysIn/for-in 键枚举"
  source: "tagged.js _emitStoreLength + guest_entry.c Object.keysIn + e2e p65-array-length-forin"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T16:30:41
  kind: decision
  summary: "batch 65：句柄表数组 length 写入走 set_index；guest 实现 Object.keysIn 支持 for-in 自有+继承键；e2e 165/165"
  source: "tagged.js + guest_entry.c + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T16:45:21
  kind: decision
  summary: "guest Symbol.toPrimitive、闭包 arguments provider、静态类值链式方法派发修复"
  source: "guest_entry.c qz_to_primitive_default/method_call + emitter.js _emitClosureCall + e2e p66-p68"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T16:45:21
  kind: decision
  summary: "batch 66：实现 guest Symbol.toPrimitive；闭包包内 arguments 注入；静态类值 method_call 走 clsvalue_of；e2e 168/168"
  source: "guest_entry.c + emitter.js + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T16:57:47
  kind: decision
  summary: "guest POJO 物化注册填充中缓存项，支持自引用对象与 JSON 循环检测"
  source: "guest_entry.c qz_pojo_materialize + e2e p69-json-circular"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T16:57:47
  kind: decision
  summary: "batch 67：POJO 物化使用 state=4 填充中缓存项解决自引用递归，json-circular 通过；e2e 169/169"
  source: "guest_entry.c + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:01:55
  kind: decision
  summary: "guest POJO 自引用物化；typeof 动态类值；可选链调用接收者"
  source: "guest_entry.c + tagged.js + e2e p69-p71"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:01:55
  kind: decision
  summary: "batch 67：POJO 物化 state=4 环处理；typeof 类值 function；可选调用传 recv；e2e 171/171"
  source: "guest_entry.c + tagged.js + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:04:23
  kind: decision
  summary: "guest 支持对象字面量计算键方法（[Symbol.iterator]）"
  source: "guest_entry.c object_set_method_key + e2e p72"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:04:23
  kind: decision
  summary: "batch 67：实现 object_set_method_key，自定义 Symbol.iterator 迭代器通过；e2e 172/172"
  source: "guest_entry.c + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:21:22
  kind: decision
  summary: "对象展开走 obj_merge/键序名单保留/extra 键按名单物化"
  source: "guest_entry.c + tagged.js + e2e p73"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:21:22
  kind: decision
  summary: "batch 68：修复对象展开 getter 与动态键序（spread_order fallback、clear_props 保留键序符号、fill_props 按名单含 extras）；e2e 173/173"
  source: "guest_entry.c + tagged.js + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:33:14
  kind: decision
  summary: "guest 数组回调仅拦截数组接收者，Map.forEach 走宿主方法"
  source: "guest_entry.c qz_array_callback_op + e2e p74"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:33:15
  kind: decision
  summary: "batch 69：qz_array_callback_op 检查 JS_IsArray，Map.forEach 回调生效；e2e 174/174"
  source: "guest_entry.c + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:39:32
  kind: decision
  summary: "qz_ret 回映缓存 POJO/数组句柄保持别名；spread_into 写回"
  source: "guest_entry.c qz_ret/spread_into + e2e p75"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:39:32
  kind: decision
  summary: "batch 70：qz_ret 缓存对象/数组句柄回映，spread_into 写回；Object.assign/Map 数组别名/展开身份修复"
  source: "guest_entry.c + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:56:57
  kind: decision
  summary: "闭包标志位含 rest；动态闭包调用重建 rest 数组"
  source: "guest_entry.c closure_call + tagged.js _emitLambdaNew + e2e p76"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T17:56:57
  kind: decision
  summary: "batch 71：闭包 flags 位域 arrow|rest，closure_call 打包动态 rest 实参；higher-order arities 修复"
  source: "guest_entry.c + tagged.js + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T18:21:19
  kind: decision
  summary: "null/undefined 属性读写抛 TypeError"
  source: "guest_entry.c prop_get/prop_set + e2e p77"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T18:21:19
  kind: decision
  summary: "batch 72：prop_get/prop_set 空值抛 TypeError，错误形状/空值访问矩阵修复"
  source: "guest_entry.c + e2e_esemantics"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T19:02:17
  kind: decision
  summary: "Batch 73: object spread/assign strings & multi-arg assign, dynamic rest <4 args, sparse array spread, live array iterators, missing method TypeError"
  source: PR batch73
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T19:02:17
  kind: decision
  summary: "Align guest object spread/assign primitive sources and >4-arg target writeback; pack rest arrays for small-arity dynamic closures; preserve live array iteration cache; throw TypeError for missing host methods."
  source: "src/qzvm/guest_entry.c, src/qzvm/aot/emit/tagged.js, test/m6b-poc/e2e_esemantics.mjs"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T19:12:03
  kind: decision
  summary: "Batch 74: class Symbol.hasInstance dispatch and prototype-chain instanceof in guest"
  source: PR batch74
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T19:12:04
  kind: decision
  summary: "Dispatch class static @@hasInstance before class-chain checks and fall back to host-object prototype-chain checks in guest instanceof paths."
  source: src/qzvm/guest_entry.c
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T19:23:34
  kind: decision
  summary: "Batch 75: bounded array destructuring iteration and early iterator close"
  source: PR batch75
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T19:23:34
  kind: decision
  summary: "Array destructuring emits iter_array_n with pattern element count (rest = -1) to close partially consumed iterators."
  source: src/qzvm/guest_entry.c
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T19:39:27
  kind: decision
  summary: "Batch 76: arbitrary-precision BigInt ops and Reflect.construct class support"
  source: PR batch76
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T19:39:27
  kind: decision
  summary: "Guest BigInt binop evaluates JS operators via QuickJS helper; Reflect.construct class values delegate to new_dynamic."
  source: src/qzvm/guest_entry.c
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T20:15:41
  kind: decision
  summary: "Batch 77: reserve guest handle slot 2 so array holes do not alias host objects"
  source: CHANGELOG batch77
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T20:15:41
  kind: decision
  summary: "Guest handle allocation starts at 3; 0x7FF9|2 is HOLE (decodes as undefined, excluded from strict-equality table detection)."
  source: src/qzvm/guest_entry.c
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T20:20:26
  kind: decision
  summary: "Batch 77/78: reserve guest handle slot 2; validate instanceof RHS and throw V8 TypeError messages"
  source: "PR #137"
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T20:20:26
  kind: decision
  summary: "Guest instanceof_dyn treats only table/closure/host-function values and class values as valid RHS; non-callable objects throw not callable, primitives throw not an object, and 0x7FFE instances throw not callable."
  source: src/qzvm/guest_entry.c
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T20:22:26
  kind: decision
  summary: "Guest in_op returns a boxed false for 'prototype' in arrow closures instead of raw 0 (corpus47 shadow-in-arrow-prototype)."
  source: src/qzvm/guest_entry.c
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T20:35:32
  kind: decision
  summary: "Batch 79: clear guest closure materialization cache on new lambda table injection; raises restore_handles floor to 3."
  source: src/qzvm/guest_entry.c
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T20:51:04
  kind: decision
  summary: "Batch 80: honor local/captured class-name shadows in in-module tier (_isDynClsBinding no longer returns false for inModuleLink); fixes 24 corpus47 shadow cases."
  source: src/qzvm/aot/emit/tagged-core.js
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T21:10:28
  kind: decision
  summary: "Batch 81: precompute lambda _qzNeedsArgs in emitLambda so collect pass sees provider qz imports; fixes corpus44 nested closure arguments-arrow-in-fn-expr, p92 added."
  source: src/qzvm/aot/emit/emitter.js
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T21:29:14
  kind: decision
  summary: "Batch 82: class methods >4 formal params now work via trampoline overflow slot + qz.method_ovf_get guest global channel (dynamic/JS-callback/bind paths); direct static/instance and arguments provider verified."
  source: src/qzvm/aot/emit/compile-ts.js
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T21:47:16
  kind: decision
  summary: "Batch 83: enabled nested class declaration/expression clones in in-module tier (clsExprSupported without inModuleLink guard; nested class names treated as locals). Fixes 20 corpus30/43/44/45/47 cases incl captures and local/factory static fields/blocks, no sweep regressions."
  source: src/qzvm/aot/emit/emitter.js
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T22:12:11
  kind: decision
  summary: "Batch 84: guest super_prop_get_dyn/set_dyn + method_value; enabled dynamic-parent super read/assign and super.m value in module tier. Fixes 3 corpus44 cases, sweep 56->53, no regressions."
  source: src/qzvm/guest_entry.c
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T22:30:11
  kind: decision
  summary: "Batch 85: guest class_add_method_dyn alias table for runtime computed class method names (instance/static), dispatch skips proto override for aliases. Fixes corpus44 class-expr-computed-method-capture; sweep 53->52, no regressions."
  source: src/qzvm/guest_entry.c
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T22:46:26
  kind: decision
  summary: "Batch 86: guest args_take channel fed by extracted method callbacks and method_spread; method prologue fallback, getter empty arguments. Fixes 3 corpus44 arguments cases; sweep 52->49, no regressions."
  source: src/qzvm/guest_entry.c
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T23:04:48
  kind: decision
  summary: "Batch 87: in-module top-level function values. Emitter allocates shared-table trampolines for tagged/num/void top-level functions and passes slot via fn_value; guest materializes constructable JS function with mutable prototype, this-forwarding, new and instanceof support. Fixes corpus22 prototype-chain-call and corpus47 nonobj-proto instanceof cases; sweep 49->46, no regressions; p99 added."
  source: src/qzvm/aot/emit/emitter.js
  affects: [aot-cross-tier-semantics]

- time: 2026-12-30T23:36:41
  kind: decision
  summary: "Batch 88: setter-only class accessors serialized (union of getters/setters) in clsmeta_ser and qzc loader; qzc loader updated to 52-byte classMeta header with staticOrder; guest setter dispatch fills args_take with assigned value for arguments[0]; p100 added, e2e 200/200, qzc TS e2e pass."
  source: setter accessor fix
  affects: [aot-cross-tier-semantics]

- time: 2026-12-31T00:21:48
  kind: decision
  summary: "Batch 89: lamsynth lambda table rows expanded to 36 bytes with source offset/len in clsmeta_ser and qzc loader; guest closure materialization defines own toString returning stripped lambda source, matching standalone/V8. Fixes corpus27 instanceof-custom-hasinstance; p101 added (e2e 201/201)."
  source: closure toString fix
  affects: [aot-cross-tier-semantics]

- time: 2026-12-31T09:50:13
  kind: decision
  summary: "Batch 90: host qzvm.js iter_close skips iterators with done=true and marks done after close, matching guest semantics; for-of normal completion no longer calls return() after natural done. Fixes corpus37 iterator-early-exit; p102 added (e2e 202/202)."
  source: standalone iterator close fix
  affects: [aot-cross-tier-semantics]

- time: 2026-12-31T13:56:45
  kind: decision
  summary: "Batch 91: guest error propagation + guest-only emitter error checks. Guest raises catchable TypeErrors/propagates exceptions in prop set, iterator creation/array pull/spread, closure_call, new_dynamic, brand_check, BigInt bitwise/shift (excluding canonical NaN 0x7FF8|0). _emitErrCheck(keepValue, guestOnly) polls qz.take_err return value directly so finally blocks with pending __err keep executing. Fixed corpus24/25/30/31/40/47 cases; full in-module sweep 1385 pass/2 known (timezone envdiff, raw POJO harness); e2e_esemantics p103-p107, 207/207."
  source: src/qzvm/guest_entry.c src/qzvm/aot/emit/emitter.js
  affects: [aot-cross-tier-semantics]

- time: 2026-12-31T15:53:26
  kind: decision
  summary: "Batch 92: in-module throw flow bridge. Product trampolines (lambda/class/ctor/fnval) check __err on return, call new qz.wasm_threw(err), and clear __err; guest C take_err returns that handle on direct wasm paths, JS wrappers (closure/class method callbacks) convert it to JS_Throw, and array map/filter/reduce/sort/forEach loops abort on the first callback throw (g_wasm_threw_set||g_throw_set). iter_pull/iter_close propagate next()/return() exceptions. finally bodies save __err to a temp local, clear it, and restore only on normal completion so calls in finally do not swallow pending throws while throw/return/break inside finally still overrides. e2e p108-p111 added (211/211); full corpus sweep unchanged 1385 pass/2 known."
  source: src/qzvm/guest_entry.c src/qzvm/aot/emit/emitter.js src/qzvm/aot/emit/compile-ts.js src/qzvm/aot/emit/tagged.js
  affects: [aot-cross-tier-semantics]
