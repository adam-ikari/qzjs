# qzvm / qzjs layering design

> Status: architecture-level DESIGN (active)
> Date: 2026-10-14
> Scope: define the three layers "host / qzjs runtime / qzvm" and establish qzvm's three hard constraints.
> Basis: user decision (2026-10-14); the state of `src/qzvm/`; `docs/architecture/c-js-layering.md` (C/JS layering, another dimension); brain `[[qzjs-positioning]]` `[[release-artifact-topology]]`.
> Conflicts: this document is the SSOT for the qzvm/qzjs boundary. When it conflicts with older documents (including the first wording of `IN_MODULE_DESIGN.md`), this document wins and the older ones must be fixed.

---

## 0. Terms (fixed first to avoid ambiguity -- the source of the first design's mistakes)

| Term | Definition | **Does not include** |
| --- | --- | --- |
| **host** | **The user of qzjs**: an application that links `libqzjs` / loads the qzjs wasm -- a user C program, a node process, device firmware | ❌ libuv, ❌ WAMR/wasm3, ❌ QuickJS |
| **qzjs runtime** | **All** implementations shipped by the qzjs project: engine hosting + IO primitives + process orchestration + polyfill + control plane. **Includes libuv and the wasm engine backend** | ❌ application business logic |
| **qzvm** | The **VM library** inside qzjs: JS engine + `qz.*` primitives + debug core (engine hooks) + extension registration mechanism + wasm engine binding (depends on the build form, see §3.3) | ❌ libuv, ❌ host IO orchestration, ❌ DAP transport layer (stdio/timer) |
| **wasm** | Three distinct things that must never be conflated (see §3.4): ① qzjs's WebAssembly engine/API (native-form `ext_wamr`/`ext_wasm3`, the JS `WebAssembly` global); ② qzvm's wasm build form (`libqzvm.wasm` / `libqzvm-qzjs.wasm` guest); ③ AOT compiler output (generic TS→wasm from `emitter.js`, `qzc`) | ② has no wasm engine, no polyfill, no Node compat layer; ③ does not bind qzjs/qzvm |
| **Node compatibility layer (node-polyfill / node-compat)** | Optional replaceable consumer on top of qzjs's public JS API; seed implementation `examples/node-compat/index.ts`, contract `docs/dev/node-compat.md` | ❌ qzjs kernel, ❌ `src/polyfill` WinterTC bundle, ❌ `src/qzvm` / `libqzvm*.wasm` guest, ❌ native addons / N-API |

**Key correction**: libuv and the wasm backend are **qzjs's own responsibility**, not provided by the host. The first `IN_MODULE_DESIGN.md` said "the host is only libuv + WAMR" and "the host does not link QuickJS", mislabelling qzjs's own C layer as "host" and implying "the runtime has no JS" -- a conceptual error, now discarded.

---

## 1. The three layers

```
host (user: C program / node / firmware)
   │  public API: include/qzjs/qzjs.h (qz_create / qz_destroy / qz_post_message /
   │           qz_recv_message / qz_compile / qz_control / qz_wait_idle ...)
┌──▼──────────────────────────────────────────────────────┐
│ qzjs runtime (the deliverable)                              │
│   ├─ IO primitive layer   uv_io_* / qz_proc_* / qz_ipc_*   │
│   ├─ event-loop host      libuv (loop / thread / msg queue) │
│   ├─ process/control      spawn / DAP attach / control / storage │
│   ├─ polyfill injection   WinterTC surface + pal.* wiring   │
│   └─ wasm engine backend  WAMR / wasm3 (AOT execution backend) │
│  ┌──▼────────────────────────────────────────────────┐   │
│  │ qzvm (VM library, usable standalone)                 │   │
│  │   engine (QuickJS-ng) + qz.* primitives + realm lifecycle │   │
│  │   + debug core (engine hooks) + extension registration │   │
│  │   ⟂ zero libuv (hard constraint ①)                   │   │
│  │   ⟂ usable standalone (hard constraint ②)            │   │
│  │   ⟂ deterministic GC (hard constraint ③)             │   │
│  └───────────────────────────────────────────────────┘   │
└──────────────────────────────────────────────────────────┘
```

**The dependency direction is one-way**: host → qzjs → qzvm. qzvm **must not** depend on qzjs or libuv in reverse.

---

## 2. qzvm's three hard constraints

### Constraint ①: qzvm has zero libuv

**Meaning**: within qzvm's compilation units, `uv_*` types and functions are **unreachable at compile time** (not stubs -- they may simply not exist).

**Root cause (verified)**: `qz_t` (`src/base/qz_core.h:82`) **embeds by value** `uv_loop_t loop` / `uv_thread_t thread` / `uv_async_t wake` / `uv_timer_t dap_timer`, and `qz_types.h:26-30` unconditionally does `#include <uv.h>`. Mixing engine state with host thread/loop **in one struct** is the only root cause of the libuv leak.

**Residual list (places touching libuv inside qzvm)**:

| File | `uv_` occurrences | Nature | Disposition |
| --- | --- | --- | --- |
| `debugger_dap.c` | 10 | `dap_timer` (`uv_timer_*`) drives DAP polling | **Move the whole file out of qzvm** → host (see below) |
| `vm_core.c` | 1 | comment | none |
| other qzvm sources | 0 | — | — |

→ **The only substantial residual is the DAP transport layer.** Decision (2026-10-14 second narrowing + first-principles convergence):

**DAP is not a requirement, it is a protocol carrier.** The real requirements are ① location mapping (execution point ↔ source file:line) ② stop control (breakpoint/step/pause) ③ state inspection (stack frames/variables/eval). **stdio / timer / poll / Content-Length framing are all carriers, and all OS-dependent** -- since the timer is OS-dependent and was expelled from qzvm, the same logic necessarily expels **stdio too**: not "move the timer", but **the whole transport layer leaves qzvm**.

Current split (verified):

| Unit | Content | OS dependency | Engine dependency |
| --- | --- | --- | --- |
| `qzvm/debugger.c` | `qz_debug_*`: breakpoint table/stepping/pause, callback-driven | **zero** (only `snprintf`) | **tightly bound to QuickJS** (the debugger patch qzjs applies) |
| `qzvm/debugger_dap.c` | DAP protocol + stdin/stdout + poll + `uv_timer` | **all of it** | none |

**Disposition**:

- **qzvm keeps only `debugger.c`** (callback-driven, zero OS; under in-module the engine is in the guest, and the debug core can go into the guest too).
- **`debugger_dap.c` belongs entirely to the host (qzjs)** -- stdio and timer are both OS dependencies, **not split**.
- The `qz_t.dap_timer`/`dap_timer_active` fields move out of the qzvm core with the transport layer.
- DAP exists only under `#ifdef QZ_DEBUG_SUPPORT` (debug build mode).

**Debugging the AOT execution form (running WAMR)**: there is **no** QuickJS debug hook, and TS line numbers are lost at compile time → `qz_debug_*` **does not apply at all**. Debug info is a **requirement-driven artifact contract** (same principle as the AOT import surface) -- the compiler (a general tool) encodes location mapping into the wasm standard **DWARF** custom sections (`.debug_line`/`.debug_info`), so any DWARF-capable wasm engine + any DAP frontend can debug it, **without binding qzjs**. AOT debugging **does not go through qzvm**; it is a compiler + standard wasm toolchain matter. See brain `[[debugging-layering]]`.

**Principle**: qzvm owns only **CPU/memory** (portable across any host); **every OS capability (timer, files, network, threads, processes, stdio) is injected or driven by the host**. The debug form is not exempt.

### Constraint ②: qzvm is usable standalone

**Meaning**: qzvm can be used directly by a third-party C program without qzjs (no polyfill, no IO orchestration, no control plane) -- create a runtime, run a script, tick.

**Current gap (verified)**: qzvm is **not an independent build unit** -- `src/qzvm/CMakeLists.txt` hands `QZVM_SOURCES` back to the top level, merged into `libqzjs` (to avoid circular linking). There is no independent `libqzvm` target and no independent public header.

**Needed**:
1. An independent build unit `libqzvm` (native form) that qzjs links.
2. An independent public header (VM-level API: create/destroy realm, eval/compile, tick, extension registration) -- **separate from `qzjs.h`**.
3. Unload every implicit dependency on qzjs: extension registration content, polyfill injection, pal wiring (these belong to qzjs, see §3.2).

### Constraint ③: qzvm GC determinism (user decision 2026-10-15)

**Meaning**: given the same input and the same explicit drive sequence, qzvm's GC behaviour (**when it triggers, what it reclaims, how long it pauses**) must be reproducible -- running the same script twice gives the same memory trajectory and the same GC trigger points. This is where the **determinism moat** for embedded/edge targets lands inside qzvm.

**Why it lands on qzvm rather than qzjs's C layer**: determinism used to be recorded under C/JS layering constraint ① as "host ownership (the C layer can run independently of JS)" (`docs/architecture/c-js-layering.md` §1.2). That wording is **discarded** -- qzjs always owns a JS engine (see §4), and context creation **always** passes through polyfill injection (`ctx_orchestrate.c:66`, failure means `goto fail`). So determinism cannot come from "C without JS"; it can only be a property required of **the engine (qzvm) itself**.

**Current gaps (verified, `deps/quickjs-ng/quickjs.c`)**:

1. ✅ **Random source seeded from the clock (solved, see "Landing status" ④)**: originally `random_state = js__gettimeofday_us()` (`:2942`, with the upstream `TODO use getrandom()`), `hash_seed` derived from it (`:2946`) → `Math.random()` (`:49550`) and object property enumeration order (hash_seed participates in hashing) differed run to run. Now injected via `qz_config_t.random_seed` + the engine patch's `JS_SetRandomSeed`.
2. ✅ **GC triggering by allocation pressure (solved, see "Landing status" ①)**: initial threshold `malloc_gc_threshold = 256*1024` (`:2343`); `js_trigger_gc` (`:1689`) runs `JS_RunGC` when `malloc_size > threshold` and raises the threshold to 1.5×. → This path is now off by default (`JS_SetGCThreshold((size_t)-1)`), and the cycle is reclaimed at host-driven explicit points.
3. ✅ **Deterministic control surface (completed)**: `qz_config_t` now has `gc_threshold`/`random_seed`/`memory_limit` (see "Landing status" ①/④/⑤). The engine public surface has no seed API (`quickjs.h` only exports `JS_SetGCThreshold`/`JS_GetGCThreshold`/`JS_RunGC`/`JS_SetMemoryLimit`), so `JS_SetRandomSeed` is provided by an engine patch -- **this is exactly where the "must go through a patch" criterion lands**.

**Landing status**:
1. ✅ **Explicit GC drive points (done 2026-10-15)**: by default (`qz_config_t.gc_threshold == 0`) **threshold-implicit GC is off** (`JS_SetGCThreshold(rt, (size_t)-1)`), and cycles are reclaimed only at two deterministic points -- host `qz_gc()` or control-plane `{"op":"gc"}`. Both land on **WAKE_SAFEPOINT** (`rt_main.c` child_wake_cb / `thread.c` qz_wake_cb `QZ_MSG_FLAG_GC_RUN` branch) and run `JS_RunGC` in place, so position and timing are uniquely determined by the host drive sequence. Cross-process (ISOLATED) form: the host sends CONTROL `{"qzjs":1,"gc":1}` → the mainRT read callback forwards to msgq (**not via control-plane routing**, so it is orthogonal to the `control_plane` setting and still works when OFF). `gc_threshold > 0` keeps the threshold path as a safety net (an explicit choice accepts non-deterministic trigger points).
2. ✅ **Wire the threshold API**: `JS_SetGCThreshold` passed through from `qz_config_t.gc_threshold` (`qzjs.c` runtime_init); under ISOLATED it is passed to the mainRT child process via `rt_host.c`'s `--gc-threshold` argv (otherwise the value the host sets through config silently has no effect -- the same gap as the debug path).
3. ✅ **Observability**: the control-plane `"gc"` op reply carries `reclaimed_bytes`/`heap_bytes` (`control.c` ctl_gc: `JS_ComputeMemoryUsage` difference); the `metrics` op already has `heap_bytes`. A host checking reproducibility can compare heap values before and after the same drive sequence.
4. ✅ **Seed injection (done 2026-10-15, requires an engine patch)**: quickjs-ng's public surface has no seed API, so a new engine patch `src/qzvm/patches/engine-seed.patch` was added (same approach as `src/qzvm/patches/*` for DAP/bc-reader; CMake orders it #3 in `QZVM_PATCHES`, context depends on the first two): `struct JSRuntime` gets a `random_seed` field + an exported `JS_SetRandomSeed(rt, uint64_t)`; in `JS_NewContextRaw`, if `random_seed != 0` it becomes `ctx->random_state` (`hash_seed` derived from it), otherwise upstream clock seeding is kept. `qz_config_t` gains a trailing `random_seed` (0 = clock, compatible with old behaviour) + `QZ_ABI_VERSION` 1→2. Host chain: `qz_runtime_init` calls `JS_SetRandomSeed` **before** creating the context; under ISOLATED it is passed to the mainRT via `rt_host.c`'s `--seed` argv (otherwise it silently has no effect -- same gap as gc/debug); a worker is a separate `qz_t` (config zeroed) and derives `parent_seed + slot + 1` from its slot -- without inheritance the worker's random stream is not reproducible, so this is **partial** determinism. CLI: `qzjs --seed=<u64>`. Guards: `test/test_qzjs_gtest.cpp`'s `qz_config.random_seed_makes_math_random_reproducible` (same/different seeds, THREAD direct) + `test/test_seed_determinism_e2e.sh` (**ISOLATED cross-process argv chain**, including a negative control). Measured: with `--seed=12345` two runs give bit-identical `Math.random()` sequences; `--seed=99999` differs; without `--seed` the two runs differ.
5. ✅ **Wire the hard limit API (done 2026-10-15)**: `JS_SetMemoryLimit` passed through from `qz_config_t.memory_limit` (`qzjs.c` runtime_init); under ISOLATED it is passed to the mainRT child process via `rt_host.c`'s `--memory-limit` argv. Orthogonal to `gc_threshold`: the threshold is a "lazy trigger point", the hard limit makes allocation fail outright. **The over-limit error is uncatchable** (quickjs-ng `is_uncatchable_error`, same class as stack overflow) -- script try/catch cannot catch it, the exception goes straight to `JS_Call` in `qz_dispatch_message`. **Inbound dispatch no longer swallows it silently**: after `JS_Call`, `qz_dispatch_message` detects `JS_IsException` → takes the exception's `toString()` → posts a `{"type":"error","error":"dispatch-failed","detail":"..."}` error frame to the host mailbox (following the bad-json precedent); a double failure on OOM (the envelope object cannot be built) falls back to a static `{"type":"error","error":"out-of-memory"}` frame. A worker inherits the same absolute value from its parent (each runtime has its own limit).
6. ✅ **GC drive count/pause duration (done 2026-10-15)**: all explicit drive points funnel into the single entry `qz_gc_drive()` (`qzjs.c`, JS_RunGC + accounting), with three call sites -- `rt_main.c child_wake_cb` (where `qz_gc()`'s msgq GC_RUN lands) / `thread.c qz_wake_cb` / control-plane `ctl_gc` -- all going through it. Counters live in `rt->gc_runs/gc_last_us/gc_total_us` (host-only), and both the `"gc"` op reply and the `metrics` op carry the three fields. **Semantic boundary**: `gc_runs` counts **only explicit drives**; the engine's own implicit GC (`gc_threshold > 0` / the OOM path) does not go through `qz_gc_drive`, so it is **not** a detector of "did the engine GC behind our back" (that would need an engine-side GC hook); its real use is cross-process reconciliation (the host drove N times → how many times did the RT actually run -- a drive lost in flight shows up). Pause duration is a wall-clock diagnostic, not part of the reproducibility assertion.

**Measured (2026-10-15, `build-dbg` ISOLATED + `build-thread` THREAD)**: the control plane creates 3000 self-referencing cycles → `heap_bytes` 809KB→13.67MB → `{"op":"gc"}` replies `reclaimed_bytes:12864088` → `heap_bytes` falls back to 809KB; host `qz_gc(rt)` returns 0 and the mainRT child RSS goes 26084→5448 kB (`qz_gc(NULL)` = -1). In the default mode with no host drive the heap stays at 13.67MB and does not fall back (implicit GC is indeed off), which confirms the control.
**Random source measured (2026-10-15, `build-dbg` ISOLATED)**: `qzjs --seed=12345 <script>` run twice, the 8-call `Math.random()` sequence is **bit-identical**; `--seed=99999` differs; without `--seed` the two runs differ (the default is still clock seeding). The e2e also has a negative control: temporarily disconnect the `--seed` argv pass-through in `rt_host.c` → the same seed immediately gives different runs (proving the e2e really guards this chain rather than being always green).
**GC counter measured (2026-10-15, `build-dbg` ISOLATED)**: on an empty-script rt (`--control-plane=local`) sending `metrics` → `{"op":"gc"}`×2 → `metrics`: `gc_runs` 0→1→2, `gc_last_us` 160/155, `gc_total_us` 160→315 (=160+155), metrics and the gc reply agreeing from the same source. The gtest `control_.gc_counters_track_explicit_drives` separately verifies that `qz_gc()` (C API, msgq GC_RUN path) is accounted the same way, so all three explicit drive paths are counted with no hole.

**Boundary**: determinism is qzvm's **mechanism** (whether it can be reproduced inside the engine); "whether to use it and which seed to play" is host **policy** (injected through `qz_config_t`). Same division of labour as `[[c-js-layering]]`.

---

## 3. Boundary ownership

### 3.1 What qzvm contains (user decision)

| Content | Location | Note |
| --- | --- | --- |
| JS engine | QuickJS-ng (submodule) | no engine, no JS |
| realm lifecycle + eval/compile + tick | `context.c` `vm_core.c` `ext_lifecycle.c` | the core |
| `qz.*` primitives | `src/qzvm/aot/qzvm.js` (AOT runtime) + `emitter.js`/`wasm-encoder.js` | AOT value primitives (f64 NaN-box; i64/BigInt crossing), the surface the compiled artifact imports |
| debug core | `debugger.c` (1145 lines, `qz_debug_*`) | **engine debugging capability**: breakpoints/stepping/pause, callback-driven, zero OS, tightly bound to QuickJS engine hooks |
| extension registration **mechanism** | `ext_lifecycle.c` + `qz_ext_registry.h` | walking a constant table and calling hooks = mechanism |
| engine patches | `src/qzvm/patches/*.patch` (DAP debugger + bc-reader hardening) | changes to QuickJS-ng, bound to the VM |
| wasm engine binding | `ext_wamr.c` (2083 lines) `ext_wasm3.c` (2170 lines) | **depends on build form**, see §3.3 |

### 3.2 What qzjs contains (not in qzvm)

| Content | Location | Why not qzvm |
| --- | --- | --- |
| palette wiring (`js_pal_*`, 43 of them) | `host/bridge.c` | wrappers that take `JSValue`; **serve host IO**, belong to the qzjs boundary |
| polyfill injection | `host/polyfill_load.c` | host loader + WinterTC bundle |
| Web API extension content | `src/ext/ext_compress.c` `ext_crypto.c` `ext_textcodec.c` `qz_text_encoding.c` (+ generated `qz_text_encoding_tables.h`) | **Web API capabilities** (CompressionStream/SubtleCrypto/TextCodec, TextEncoder/TextDecoder), not VM capabilities -- loaded through the registration mechanism, but **the content does not belong to qzvm** (the one guest-shared exception is noted below) |
| IO primitives | `io/uv_io.c` | OS capabilities |
| process orchestration | `host/worker.c` `ctx_orchestrate.c` | host boundary |
| control plane / DAP transport | `control/control.c` `host/qzjs.c` `debugger_dap.c` | host infrastructure; **both stdio and timer are OS dependencies**, see constraint ① |
| libuv event loop | `host/thread.c` | host thread/loop |

**Correction of the old §2.2 claim**: the old document said "`ext_*` has zero uv and can move into the guest painlessly" -- **wrong**. They are not in qzvm, and they are Web API capabilities that should not be mixed into the VM core. They are loaded through the `qz_ext_registry` **registration mechanism** (which belongs to qzvm).

**Shared standard-encoding exception**: `src/ext/qz_text_encoding.c` + generated `src/ext/qz_text_encoding_tables.h` are the only `src/ext` code compiled into the guest source sets. It is a pure QuickJS + libc WHATWG Encoding implementation (no host IO, no libuv, no polyfill JS); each environment calls `qz_text_encoding_init(ctx)` to install the `TextEncoder`/`TextDecoder` globals. It is compiled into both guests so the AOT guest's Encoding API matches the host's full WHATWG coverage (see §4).

### 3.3 Build form × wasm engine binding

User decision: **under the in-module profile qzvm contains no wasm**.

| Form | wasm engine binding (`ext_wamr`/`ext_wasm3`) | Reason |
| --- | --- | --- |
| native (standard/minimal) | **yes** | AOT backend: qzjs needs to execute wasm artifacts on the native side |
| **in-module** | **no** | qzvm itself is wasm (`libqzvm.wasm`); the host is already outside wasm and cannot embed another wasm engine |

That is, with `QZ_PROFILE=in-module`, `QZ_WITH_WAMR=QZ_WITH_WASM3=OFF` (already landed at `CMakeLists.txt:43-48`), and `ext_wamr.c`/`ext_wasm3.c` **do not enter the guest source set**.

### 3.4 "wasm" has three meanings (never interchangeable)

| Meaning | Where it lives | Boundary |
| --- | --- | --- |
| **① WebAssembly engine / API exposed to JS** | qzjs native form: `ext_wamr.c` or `ext_wasm3.c` (selected by `QZ_WITH_WAMR`/`QZ_WITH_WASM3`), registering the `WebAssembly` global | User-visible WinterTC/WebAssembly capability of qzjs; not part of the minimal standalone qzvm core; **absent** from the in-module guest |
| **② qzvm compiled to wasm (guest form)** | `QZ_PROFILE=in-module`: `libqzvm.wasm` (WASI guest) and `libqzvm-qzjs.wasm` (no-WASI, imports only `qz_host.*`) | qzvm's own wasm build form. Contains the VM core + guest entry + shared `qz_text_encoding.c`; contains **no** wasm engine, **no** polyfill, **no** Node compatibility layer; the guest/host boundary is `qz_host.*` imports + exported lifecycle/eval ABI |
| **③ AOT compiler output** | `src/qzvm/aot/emitter.js` TS→wasm; `qzc` emits JS + wasm | A generic compilation target: the artifact declares standard-wasm imports and does not bind qzjs/qzvm. The host fulfils imports (`qz.*` JS shim or guest internals when in-module merged). DWARF debugging is the compiler/toolchain contract, not a qzvm feature |

### 3.5 Node compatibility layer (`node-polyfill` / `node-compat`) boundary

- **What it is**: an optional, replaceable consumer on top of qzjs — "qzjs + compatibility layer" produces Node compatibility. The seed implementation lives in `examples/node-compat/index.ts`; the contract is `docs/dev/node-compat.md`.
- **Where it must not live**: **not** in qzjs's kernel (`src/host`, `src/io`, `src/control`, `src/ext`), **not** in the WinterTC polyfill bundle (`src/polyfill/src/**`), **not** in qzvm (`src/qzvm/**`), **not** compiled into `libqzvm.wasm` / `libqzvm-qzjs.wasm`, and **not** an AOT target.
- **Contract**: uses only qzjs's public JS API (`globalThis.qzjs` such as `fs`/`storage`/`http2`/`evalScript`/`asyncContext`, WinterTC globals, `Worker`, timers, W3C fs); never reads internal `__native__`/PAL objects or internal headers. It adds no C code and does not load `.node`/N-API addons. Node-shaped semantics (arguments, error codes, module resolution) belong to this layer, not qzjs.
- **Relation to wasm/AOT**: node-compat runs only where qzjs's public JS API surface exists; the AOT guest (which has no WinterTC polyfill) is out of scope unless that public surface is provided.
- **Known deviation (audit 2026-12-24)**: `examples/node-compat/index.ts` currently reads `g.__native__` directly for `pid`/`ppid`/`execPath`/`kill`/`getuid`/`getgid`/`cwd`, `os.*` host facts (`cpuCount`/`freemem`/`totalmem`/`uptime`/`machine`/`version`), `memoryUsage`/`cpuUsage`/`resourceUsage`, `writeStdout`/`writeStderr`, and `execSync`. This violates the public-JS-API-only contract. The fix is to expose the needed host capabilities as public `qzjs` JS API (or degrade in the layer); `__native__` must not be promoted to a public contract.

---

## 4. The correct definition of the in-module profile

**in-module = the qzjs build form that compiles qzvm into a wasm32 module (`libqzvm.wasm`).**

**Key correction**: in-module is **not** "qzjs layered against an external host", it is **layering between the two halves inside qzjs**:

```
qzjs runtime
  ├─ C layer outside wasm: libuv event loop + IO primitives + control plane + process orchestration
  │                  (qzjs's native part, still qzjs's responsibility)
  └─ qzvm inside wasm: engine + qz.* (no wasm engine, no libuv, no DAP transport)
```

**DAP is not inside the in-module wasm** (verified): the WASI guest source set is `context.c`/`vm_core.c`/`ext_lifecycle.c`/`guest_entry.c` + the shared standard encoding implementation `../ext/qz_text_encoding.c`; it does **not include `debugger.c`/`debugger_dap.c`, `ext_wamr.c`/`ext_wasm3.c`, any `src/polyfill` JS bundle, or the Node compatibility layer**. The no-WASI `qzvm-qzjs-guest` (`libqzvm-qzjs.wasm`) additionally includes `guest_qzjs_host.c`. `QZ_BUILD_DEBUGGER` defaults to OFF, so the in-module form (and even the native default) **has no debugging capability** -- the debug core `debugger.c` is zero-OS and could go into the guest, so this is pending (§6 item #6).

- qzjs **still owns a JS runtime** -- that `libqzvm.wasm`. A runtime necessarily has a JS engine and is never "without JS".
- The C layer outside wasm does **not directly** hold a `JSContext` (it lives inside wasm), but it drives JS through `libqzvm.wasm`'s exports -- the JS runtime **belongs to** this process.
- The bridge: native IO outside wasm completes → `qz_host.*` import → qzvm inside wasm pulls via `qz_tick` → `JS_Call` resolves (return-flow model).

---

## 5. Relationship to other documents

| Document | Dimension | Relationship |
| --- | --- | --- |
| `docs/architecture/c-js-layering.md` | **C vs JS** (what goes into C, what into JS) | orthogonal; this document governs **qzvm vs qzjs** (both on the C side) |
| `src/qzvm/aot/IN_MODULE_DESIGN.md` | in-module build details | this document is its **foundation**; old wording must be fixed against it |
| `docs/qwrt-architecture-design.md` | old PAL architecture | **deprecated** (after the 2026-08-12 libuv-native migration) |
| brain `[[release-artifact-topology]]` | release artifact topology | this document is the basis for "qzvm as a standalone library" |

---

## 6. TODO (derived from this document)

1. **Move the DAP transport out of qzvm** (the only substantial residual of constraint ①): `debugger_dap.c` → `src/host/`; qzvm keeps only `debugger.c`; `qz_t.dap_timer*` moves out of the core with the transport layer.
2. **Create an independent qzvm build unit** (constraint ②): `libqzvm` target + an independent public header.
3. **Fix older documents** (done): `IN_MODULE_DESIGN.md` terms/title/§2.2/§10.5; brain `in-module-design` gains a reversal.
4. **Split the qz_t struct**: separate core fields (magic/jsrt/config/contexts) from host fields (loop/thread/msgq/proc/ctl) so uv types are unreachable at qzvm compile time.
5. **AOT debugging capability (landed, 2026-10-15)**: ① compiler side -- the emitter produces a wasm **DWARF** line table (`.debug_abbrev/.debug_info/.debug_line/.debug_str`, `aot/wasm-dwarf.js`, `--debug` also enables the name section). ② consumer side -- WAMR enables `WASM_ENABLE_DEBUG_INTERP` (GDB RSP, CMake `QZ_WITH_WAMR_DEBUG_INTERP`, default OFF). **The DWARF consumer is a custom lldb with `lldb_wasm.patch`, not WAMR** -- debug-engine has no DWARF parser at all and only reports wasm offset PCs. The pure qzvm debug core (`qz_debug_*`) is **completely inapplicable** to AOT. The compiler side is the general tool's job, not qzvm's. See brain `[[debugging-layering]]`.
6. **in-module debug core**: the guest source set (context/vm_core/ext_lifecycle/guest_entry) **does not include `debugger.c`** → the in-module form has no debugging capability at all; the debug core is zero-OS and could go into the guest.
7. **Debugging the wasm execution side** (whom to debug when qzjs runs wasm): qzjs has **three** executables -- native QuickJS, guest QuickJS (in-module), the WAMR **wasm module** (AOT/interp). Their debug channels are **mutually incompatible**:
   - **JS inside the guest** (in-module, debug target = JS in wasm): the **only feasible** channel = the debug core in the guest source set + commands flowing back through the `qz_host.*` import surface to a host that speaks DAP (isomorphic to the existing `qz_host_drain` return flow). WAMR debug-interp **cannot** be used -- that debugs wasm **instructions**, not the JS inside the guest.
   - **The wasm module itself** (TS→wasm, debug target = wasm instructions): WAMR `WASM_ENABLE_DEBUG_INTERP` (debug-engine/gdbserver, GDB RSP) -- CMake `QZ_WITH_WAMR_DEBUG_INTERP` (default OFF) is already wired; debug-engine **does not understand DWARF** (no parser at all, only PC offsets), so line mapping is produced by the compiler as DWARF and consumed by the custom lldb.
   - **JS in native**: `debugger.c` + DAP (current state).
8. **AOT cannot be source-level debugged**: WAMR `WASM_ENABLE_DEBUG_AOT` (`aot/debug/jit_debug.c`) **only produces jitdump/perf map** (for `perf record`), **no line table, no source mapping** → the **AOT execution form** cannot be stepped. Source-level debugging must use the **bytecode/interp form** + the DWARF sections from #5 + debug-interp (an AOT instance is rejected outright by WAMR when binding a debug instance).
9. **GC determinism landed (derived from constraint ③, all done)**: ① random seed injection ✅ (engine patch `engine-seed.patch` + `qz_config_t.random_seed` + `QZ_ABI_VERSION` 2 + host argv/CLI wiring + worker derivation), ② explicit GC drive points ✅, ③ wire `JS_SetGCThreshold` ✅, ④ observability (`reclaimed_bytes`/`heap_bytes`) ✅, ⑤ wire `JS_SetMemoryLimit` ✅ (`qz_config_t.memory_limit` + `rt_host` argv + worker inheritance + e2e `test/test_mem_limit_e2e.sh`, `QZ_ABI_VERSION` 2→3), ⑥ GC drive count/pause duration ✅ (single entry `qz_gc_drive` funnels the three call sites; `rt->gc_runs/gc_last_us/gc_total_us` exposed via the `"gc"` op reply and `metrics`) -- see §2 constraint ③ "Landing status". **Incidental finding (fixed)**: engine OOM is an uncatchable error (scripts cannot catch it); previously `qz_js_call_cleanup` silently swallowed unhandled exceptions in inbound dispatch → on over-limit the host only saw a timeout. Now `qz_dispatch_message` detects `JS_IsException` after `JS_Call` → posts a `{"type":"error","error":"dispatch-failed","detail":"..."}` frame (a double failure on OOM falls back to a static `out-of-memory` frame).
10. **Remove the Node compat layer's internal `__native__` access**: `examples/node-compat/index.ts` reads `g.__native__` for host facts (`pid`/`ppid`/`execPath`/`kill`/`getuid`/`getgid`/`cwd`, `os.*`, `memoryUsage`/`cpuUsage`/`resourceUsage`, `writeStdout`/`writeStderr`, `execSync`), violating the public-JS-API-only contract (§3.5). Promote those capabilities to public `qzjs` JS API (or degrade in the layer); `__native__` stays internal.
11. **Keep the guest source-set list current**: update §4 whenever guest inputs change (today: the four VM/guest sources + `../ext/qz_text_encoding.c`; no-WASI adds `guest_qzjs_host.c`).
