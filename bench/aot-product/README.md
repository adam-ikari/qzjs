# bench/aot-product — AOT product-level acceptance bench

验收口径见 brain `aot-roadmap`（G1–G5）。本测试台只回答一个产品问题：**AOT 让一个真实 JS 应用跑得更快/更稳/更小了吗？**（不是覆盖率。）

## 负载（三组真实形状）

| 负载 | 覆盖 | 说明 |
|---|---|---|
| `computeWork` | 纯计算循环（num 快路径） | 有界 i32 幅度（避免 i32 溢出 trap）；代表热点计算 |
| `jsonWork` | JSON→对象映射 | `JSON.parse` + 对象构造 + 属性读 + 数组索引 |
| `validationWork` | schema 校验（zod 类） | required/type/range/字符串检查 |

工作负载定义在 `workloads/aotp.ts`；解释器基线是同语义纯 JS（`workloads/aotp.interp.js`，`run.js` 与 CI 基线共用，勿偏离）。

## 变体与口径（host 与真机同一口径）

- **wasm**：`build.js compile aotp.ts` + `glue --no-aot`（WAMR 跑 wasm 字节码）。
  真机 AOT（原生 `.aot`）需 wamrc，用 `QZJS=<真机 qzjs>` 跑同一 `run.js` 即可，口径不变。
- **interp**：同语义纯 JS，由 qzjs 解释器直接跑（interp-only 基线）。
- **计时**：每负载预热 1 次，5 次计时取 **p50 / p95**（`performance.now()` 浮点毫秒）。
- **载荷**：wasm 变体 = `wasm + interpJs` 字节数；interp-only 基线 = 负载 JS 源码字节数。

## 用法

```sh
node bench/aot-product/run.js --rebuild   # 编译并测量
node bench/aot-product/run.js             # 用已有 build/aot/aotp.* 测量
QZJS=/path/to/qzjs node bench/aot-product/run.js   # 真机二进制
```

## 真实场景负载（`run_real.cjs`）

`run.js` / `run_wamr.js` 的 `jsonWork` 是常量 JSON，qzc 会在编译期折叠成数值循环，
不能代表真实 JSON。真实场景由 `workloads/real.ts` + `run_real.cjs` 覆盖：

- `jsonIngest`：动态选择 IoT/MQTT JSON payload，逐条 `JSON.parse` + 字段校验；
- `hpackIntDecode`：RFC 7541 §5.1 的 HPACK 前缀 5 整数解码；
- `protobufDecode`：gRPC/telemetry 形态的 protobuf varint / length-delimited wire；
- `policyBatch`：每轮变化的设备策略输入。

同一份 JS-valid 源分别用 node、qzjs 解释器和 qzc JS+wasm loader 跑；qzjs 与 qzc
checksum 必须一致，任一不一致脚本失败。CI 的 real-workload 步骤当前只跑
wasm-interp 档；本地设置 `WAMRC` 会追加 sibling `.aot`。2026-12-05 用 wamrc 2.4.5
实测 AOT 档可运行，先前的 `qz_destroy` OOB 未复现。qzc 本身仍只输出 JS+wasm；
AOT 是 qzjs 加载 sibling `.aot` 的可选档，不是 qzc 产物契约的一部分。

这一档是**运行时对比，不是 qzc 编译质量对比**：qzc wasm 跑在 qzjs 的 WAMR
fast-interp 上，而 qzjs 基线是原生 QuickJS。仓库已有结论“wasm 解释模式无意义，
必须 AOT/JIT”；因此真实负载的 wasm-interp 数字只能说明当前无原生执行路径时
不能与 qzjs 原生解释器比速度。

```sh
QZC=build-qzc/qzc QZJS=build-qzc-release/qzjs \
  node bench/aot-product/run_real.cjs
```

规模当前为每个负载 1000 轮：qzc 的 `qz_destroy` 在更大分配量下会触发已知的
`unreachable`/OOB trap，因此真实负载先固定在这个可复现规模；扩大规模前必须先修
guest teardown。`jsonIngest` 会被 qzc 自动回退到 interp（动态 JSON 结果进宿主
对象表，wasm 热循环访问会在大迭代后静默错值）；这是正确性优先的预期行为，不是
AOT 热点。

分派成本模型现在也把**边界密集且自由值非数值**的循环整函数退到 bytecode：
`splitInterpFragments` 的 per-iteration bridge 只能携带标量，这类循环原先把每次
数组/属性访问都留在 tagged wasm。本地 1000 轮实测 `hpackIntDecode` 82→26 ms，
`protobufDecode` 约 39 ms，`jsonIngest` 约 75 ms。

第二条更关键：**无类型标注的数值字面量数组**（`const wire = [0x1f, ...]`）现在
也进入 num 快路径，`Math.pow` 直接发射 `qz.math_pow`；`wholeInterpFunctions`
不再把已证明为 num 的函数整函数退 bytecode。给 `real.ts` 的四个参数补上
`: number` 后，本地 1000 轮 `hpackIntDecode` 从 26 ms 降到约 **1.4 ms**，
`protobufDecode` 从 39 ms 降到约 **1.85 ms**；checksum 与 qzjs 一致。无类型 JS
仍因形参无法证明为 number 留在 tagged/interp，所以未加标注的基准数字不变。
`jsonIngest`（动态 JSON 对象）和 `policyBatch`（字符串/异构对象）仍受 guest
解释器限制，差距不是分派能消除的。

本地 2026-12-05 用 wamrc 2.4.5 跑 AOT 档（1000 轮，`qzjs` 原生基线）：
未加类型标注的 `real.ts` 为 json 1.7 / hpack 0.85 / protobuf 2.2 / policy 0.05 ms
（qzjs 1.6 / 0.65 / 1.5 / 0.15）；给四个参数补 `: number` 后为
json 2.0 / hpack 0.05 / protobuf 0.05 / policy 0.05 ms。AOT + 数值数组快路径
让 HPACK/protobuf/policy 超过原生 qzjs；`jsonIngest` 仍由 guest 内的动态
`JSON.parse`/对象访问主导，未达标。CI 的 real-workload 步骤尚未传 `WAMRC`。

## 权威 CI 基线

性能/内存基线只取自 CI job `aot-perf-baseline`（`ubuntu-latest`、Release qzjs、Node 22、
wamrc 2.4.5、zod 4.6.5）。本地数值只作开发验证，不得写回基线。

```sh
# 本地 dry-run（不会更新基线）
npm ci --prefix src/qzvm/aot
npm ci --prefix bench/aot-product
QZJS=build/qzjs WAMRC=/path/to/wamrc \
  node bench/aot-product/baseline_ci.mjs --out /tmp/aot-baseline.json
```

CI 产出 JSON artifact；首次产物固化为 `test/perf_baselines/aot.json`（外层键 `aot`），
后续 CI 用 `test/compare_perf.py --section aot` 仅报告 Δ%，不设硬门槛。

## 准入判定（G2/G3）

- **G2**：某模块翻转须带该模块代表性负载前后 p50，≥ **1.5×** 才保留，否则回退。
- **G3**：应用总 JS 载荷（wasm+interpJs）相对 interp-only ≤ **+10%**。

## 2026-11-14 host 首次结果（无 wamrc → wasm 为 WAMR 字节码解释，非原生 AOT）

- `computeWork` 0.6×、`jsonWork` 0.04×、`validationWork` 0.01×（wasm 全部慢于 interp）。
  原因：tagged 路径每次对象/宿主内建操作跨 JS↔wasm 边界（BigInt 解 tag ~µs）。
- 载荷 wasm+interpJs ≫ interp-only 源码（微负载下 +1900%）。
- 纯 num 幅度超 i32 时 wasm `integer overflow` trap（G4 隐患）。

结论：**parse.ts 翻转未达 1.5×（wasm 侧 finalizeIssue 崩溃 + tagged 整体慢）→ 已回退（回 interp）。** AOT 提升必须靠 P2（M4 单模块合并）消除跨界，而非翻更多模块。

## M6b 合并模块路径（`run_inmod.mjs`）

`run_inmod.mjs` 把同一负载编成 `{inModuleLink:true}` 产品 wasm，与 `libqzvm.wasm`（C 侧 qzvm guest）共享 memory + funcref 表链接，`qz.*` 变模块内 `call_indirect`（非 JS shim）。host 跑在 node WebAssembly（V8 JIT ≈ 原生 wasm）。

2026-11-14 host 终值：

| 负载 | N | inmod p50(ms) | qzjs-interp p50(ms) | 比值 | 闸门 |
|---|---|---|---|---|---|
| computeWork | 200000 | 2.73 | 16.68 | **6.11×** | G1 ✓ |
| validationWork | 5000 | 1.28 | 1.54 | 1.20× | G2 ✗ |
| jsonWork | — | — | — | — | 受阻：JSON.parse 返回 host 对象，wasm 读属性 NaN（需 wasm 侧 JSON 解析器） |
| tagLoop（POJO alloc+read） | 1M | 20.4 ns/op | — | — | 边界税 ✓（非内联 qz.* call PoC ~54ns ≤ 100ns） |

载荷字节（产品 wasm）：22531 B。

**洞见（实证原则 #2）**：qzjs 本就是 tagged-value 解释器，tagged 操作它已很快；wasm tagged 每 op 走 `call_indirect` ~54ns，持平/略慢于 qzjs interp。**只有纯 num（f64 内联 vs qzjs num 装箱）大赢（6×）**。结论：AOT = 计算热点专用；tagged/alloc/suspension 代码留 interp。alloc-bearing 负载还受 no-GC bump arena 天花板（16MiB，无 per-call 复位）限制——需 GC（brain `aot-gc-rc-allocator`）才能放开。

用法：
```sh
node bench/aot-product/run_inmod.mjs --merge       # 终态：wasm-merge 静态合并单模块（qz.* 内化，验收口径）
node bench/aot-product/run_inmod.mjs               # 中间态：multi-module 动态链接（量税用途，非交付）
node bench/aot-product/run_inmod.mjs --merge --libqzvm <path>
QZJS=<真机 qzjs> node bench/aot-product/run_inmod.mjs --merge   # 真机同口径
```
**终态 = 静态单模块**（`--merge`）：`wasm-merge`（Binaryen）把 emitter 产物 + libqzvm 编译期合并成一个 wasm，qz.* 变模块内调用（合并后 import 仅剩 `qz_host.*` + WASI，无 qz.*）。multi-module（无 `--merge`）只作量税中间里程碑。

`--merge` 终态 host 结果（2026-11-14，V8 JIT = 机制验证，**非验收**——验收须 WAMR）：computeWork 6.36×、validationWork 0.22×（N=500，tagged 路径慢于 qzjs interp）、tagLoop 15 ns/op、合并单 wasm 1.26 MiB。

**strtab 注入（必修）**：产物 strId→名字须经宿主写共享内存 + `L.__set_strtab(base)`（见 `run_inmod.mjs` 的 `setStrTab`）。未注入则 `qz_str_by_id` 按无表返回 NULL → JSON.parse/属性名/方法名（indexOf）静默 0。注入后 jsonWork/validationWork 正确性修复（jsonWork(50)=2325、validationWork(50)=75 ✓）。

**剩余阻塞（验收前）**：① alloc 负载（jsonWork 每 iter JSON.parse+对象字面量）填满 bump arena + handle table，无 GC → N 受限（jsonWork 500 仍溢出）；需 GC（brain `aot-gc-rc-allocator`）或 per-call 复位。② WAMR 验收路径：libqzvm import WASI，qzjs ext_wamr 是 `LIBC_WASI=0` → 合并/multi-module 经 ext_wamr 加载需 non-WASI libqzvm 或 WASI natives。③ wamrc 未装 → AOT 模式数字待装。

依赖：`cmake -B build-inmod -DQZ_IN_MODULE=ON -DCMAKE_TOOLCHAIN_FILE=cmake/wasm32.cmake && cmake --build build-inmod --target qzvm-guest`；`wasm-merge`（Binaryen，`WASM_MERGE=<path>` 覆盖）。
