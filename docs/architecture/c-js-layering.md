# C/JS layering principles and standards

> Status: architecture-level standard (active)
> Date: 2026-09-09
> Scope: the qzjs runtime (QuickJS-ng embedded/edge) -- the single authority for "does this go into C or JS", referenced when classifying every new module/capability.
> Background: user instruction -- **C and JS layering needs principles and standards**. This document derives from first principles + the existing implementation (protocol-stack precedent, spawn layering, envelope/queue classification), expanding the single statement in ROADMAP §2.1 ("capability primitives vs protocol policy") into criteria that can be cited one by one, a grey-area decision procedure and a full module classification list.
> Basis: ROADMAP §2.1; commit `606acb81` (spawn layering); `src/polyfill/src/*.js`; `src/msg/msgq.c`, `src/ipc/ipc_envelope.c`; brain `[[oss-library-policy]]`, `[[qzjs-positioning]]`, `[[httpserver-ws-fixes]]`, `[[wpt-runner-removed]]`.
> Conflicts: when this file conflicts with a brain decision page, the brain wins and this file is revised (same SSOT split as ROADMAP §2.9).

**Core conclusions (TL;DR)**

1. **C layer = capability primitive layer**: only primitives where "one call does one thing" -- stateless single calls, byte-level transport/crypto/compression, performance-critical with a long-stable interface, system capabilities the engine/runtime cannot exist without (criteria §2).
2. **JS layer = programmable logic layer**: everything stateful, decision-making, or that must follow standard evolution -- protocol state machines, policy/routing/application logic, the WinterTC standard API surface, things that must be auditable/hot-swappable/upgradable with the polyfill (criteria §3).
3. **No gut calls in grey areas**: follow the "four boundary questions" (procedure §4) -- Q1 protocol/policy semantics→JS; Q2 byte-level single call→C; Q3 performance bottleneck + stable interface→only then consider dropping into C (JS interface unchanged); Q4 cross-implementation interoperability/standard following→JS. Default is JS; dropping into C needs extra evidence.
4. **Already decided**: HPACK is not dropped into C in the first version (D-HPACK, decide after observing server scenarios); the FlatBuffers envelope is C-only and JS is unaware of it; spawn primitives generalized + JS wraps Worker; nghttp2 rejected; msgq goes to C. The cost already paid: the uvhttp C server introduced and then removed (§7 warning).

---

# 1. Why layer (first principles)

## 1.1 Role definitions

- **C layer = host layer**: the application linking libqzjs is device firmware/edge services (C99 host, embedded target platforms FreeRTOS/ESP32 etc., ROADMAP §2.6). The C layer contains the engine core (QuickJS-ng/libuv/wasm) and capability primitives (tcp/fs/crypto/compress).
- **JS layer = programmable logic layer**: the polyfill bundle (bytecode injected into JSRuntime) + application code. Upgradable (swap the bundle), replaceable (trim composition via switches like `QZ_WITH_GRPC`), auditable (the source is the specification surface).

## 1.2 The four first-principles constraints of layering

Layering is not a style preference; it follows necessarily from these constraints:

1. **Host ownership (C does not depend on the JS layer)**: the C layer cannot depend on the JS layer existing -- **engine/system capabilities must be provided by C**, because the JS layer itself runs on the engine and libuv and cannot create an engine or event loop by itself. ~~Device firmware can initialize without polyfill/application JS~~ **that premise is discarded**: qzjs always owns a JS engine, and context creation **always** goes through polyfill injection (`src/host/ctx_orchestrate.c:66`, failure means `goto fail`; see `docs/architecture/qzvm-qzjs-layering.md` §4). Small memory/fast startup are still a moat ([[qzjs-positioning]]); the **determinism moat now lands on qzvm's reproducible GC/randomness** (`qzvm-qzjs-layering.md` constraint ③) and is no longer phrased as "the C layer can run independently of JS". → Engine and system capabilities can only go into C.
2. **Policy can evolve without holding the host hostage**: routing, caching, compression choice, retry/backoff are **decision points** that change with business and requirements; if they go into C, every policy change means editing C/recompiling/updating firmware -- holding the host hostage. JS-layer policy just upgrades with the bundle, zero host changes.
3. **The protocol surface follows standard evolution**: HTTP/1.1, WS (RFC 6455), h2 (RFC 7540), HPACK (RFC 7541), gRPC semantics keep being revised. Upgrading in JS costs far less than in C (no rebase, no ABI, no vendored-patch conflict surface).
4. **Risk isolation**: memory errors (UAF/double-free) are this project's number one defect class (ROADMAP §2.3). Protocol state machines have many boundary branches; putting them in C directly widens the C defect surface; defects in JS are contained logic errors that do not corrupt C-level memory.

## 1.3 One-sentence summary

> **C only answers "how to get/send bytes", JS answers "what these bytes mean and what to do with them".** State machines, decisions and standard semantics go to JS; transport, encryption/decryption, (de)compression and engine capabilities go to C.

---

# 2. Criteria -- what goes into C (capability primitive standard)

Four criteria, checked in order; any one satisfied means C. 1/2 are hard ownership, 3 is a dedicated "performance drop-down" gate (the JS interface stays unchanged), 4 is host necessity.

## Criterion C1: stateless single-call semantics

One call does one thing and keeps no protocol/session state across calls.

| Example | Note |
|---|---|
| `tcpWrite` / `tcpClose` (tcp_io.c) | write once, close once, no connection semantics |
| `fsRead` / `fsReadBinary` (uv_io.c) | read once, bytes written straight into an ArrayBuffer, zero copy |
| `nativeCompress` / `deflatePush` (ext_compress.c) | one-shot compression / streaming (de)compression primitive, no protocol state |

**Counterexample warning**: frame parsing, handshakes and multiplexing are stateful semantics -- even if "simple" to implement, once they need cross-call memory they belong to JS (see criterion JS1 and §4 Q1).

## Criterion C2: byte-level transport / crypto / compression (without protocol semantics)

C moves, encrypts/decrypts and (de)compresses bytes but **does not interpret their meaning**. Where protocol semantics start ("is this byte a header or the body") is where JS starts.

| Example | Note |
|---|---|
| `tcp_io.c` | bind/connect/read/write/close + mbedTLS handshake/encrypted transport; no application-layer parsing |
| `uv_io.c` | async file/HTTP transport primitives + TLS client template; `httpRequestStream` only provides a byte stream |
| `ext_crypto.c` (mbedTLS binding) | digest/HMAC/AES/ECDSA etc., algorithms only, no protocol |
| `ext_compress.c` (miniz binding) | gzip/deflate (de)compression, no "when to compress" policy |
| `ext_textcodec.c` | UTF-8/Base64 helpers, pure byte transformation |
| `qz_text_encoding.c` | Native TextEncoder/TextDecoder (full WHATWG encoding set; QZ_WITH_NONUTF_ENCODINGS=OFF trims to UTF-8/UTF-16) |

## Criterion C3: performance-critical with a long-stable interface (dedicated drop-down gate)

This criterion is the only channel by which "already in JS" modules may fall back to C. Conditions:

1. **The performance bottleneck is measured**, not predicted (benchmark discipline: wrk/gtest baselines, see ROADMAP §5);
2. **The interface has entered its stable period** -- once the cross-layer interface (the PAL primitive surface) is settled it does not change for a long time (same origin as ROADMAP §2.3 ownership/interface discipline);
3. **The JS interface surface is unchanged after the drop** -- dropping only swaps the implementation layer, the JS side is unaware (e.g. HPACK candidate: `pal.hpackEncode/hpackDecode` can replace hpack.js internals without changing the http2.js call surface).

| Example | Reason |
|---|---|
| `msgq.c` (lock-free MPSC) | one ACQ_REL exchange per message, precise memory-order control; the four-symbol `qz_msg_push/pop/has_pending/free` interface is stable. Thread safety is something only C can do (JS cannot express memory order) |
| `ipc_envelope.c` (FlatBuffers envelope) | byte-level vtable/offset codec + zero-copy payload slices; a C-internal format, JS is unaware (decision record §6.2) |

## Criterion C4: system capabilities the engine/runtime requires

Host-level capabilities that JS cannot create, or whose creation would mean rewriting the engine.

| Example | Note |
|---|---|
| libuv | event loop, async I/O, threads, processes -- qzjs's lifeline |
| quickjs-ng | the JS engine itself (ES2023, C99 patch build) |
| WAMR / wasm3 | wasm engines (Fast Interp + AOT / alternative) |
| qzjs.c / context.c / thread.c / bridge.c etc. | runtime lifecycle, contexts, internal threads, C↔JS bridge -- preconditions for the JS layer to exist |

---

# 3. Criteria -- what goes into JS (programmable logic layer standard)

Any one satisfied means JS. Default: **when a new capability satisfies none of C1-C4, it defaults to JS** (dropping needs extra evidence, isomorphic to the spirit of [[oss-library-policy]] "build by default, one-way evidence to bring in a library").

## Criterion JS1: protocol state machines

All semantics with connection/stream/frame-level cross-call state. Putting them in C means building another C↔JS event bridge (bridge cost ≈ the protocol itself, see §6.4 nghttp2 rejection).

| Example | Protocol | Transport uses only |
|---|---|---|
| `http-server.js` | HTTP/1.1 parsing/routing/response serialization + WS server | `pal.tcpListen/tcpWrite/tcpClose` |
| `websocket.js` | RFC 6455: handshake/masking/frames/close/ping-pong all JS | `pal.tcpConnect/tcpWrite/tcpClose` |
| `http2.js` | RFC 7540 client: frame layer + stream state machine + dual-window flow control + CONTINUATION | `pal.tcpConnect` (TLS/ALPN gives byte streams in C) |
| `http2-server.js` | RFC 7540 server (Phase 3 in progress): preface validation + request streams + response/flow control/GOAWAY | same as above |
| `hpack.js` | RFC 7541: 61-entry static table + 257-entry Huffman + dynamic table, all JS | no `pal` (pure algorithm) |
| `grpc.js` / `grpc-server.js` | gRPC unary semantics: 5-byte prefix, trailers, grpc-status, deadline | on top of the h2 engine |
| `protobuf.js` | proto3 dynamic parsing + wire codec | none |

## Criterion JS2: policy / routing / application logic

Decision points go to JS: auditable (policy in black and white), replaceable (swap the bundle/script to swap policy), does not hold the host hostage.

| Example | Decision point |
|---|---|
| serve routing (http-server.js) | route mapping, static files, middleware order |
| Service Worker interception (service-worker.js) | SW registration policy, fetch interception/caching policy |
| Compression policy choice | serve does not compress automatically, the application decides Content-Encoding (ROADMAP B1) |
| worker backend choice (worker.js) | `workerBackend()` dispatches THREAD/PROCESS, semantics in the JS wrapper |

## Criterion JS3: standard API surface (WinterTC)

Interfaces with normative text to compare against, that must follow standard evolution and are verified by harness tests -- naturally the JS way of working (gtest + e2e against WHATWG/RFC).

fetch / cache-storage / streams / service-worker / worker / worker-boot / message-channel / broadcast-channel / structured-clone / url / url-pattern / encoding / blob-file-formdata / event-target / event-source / abort / timers / performance / navigator / error-events / console / crypto / crypto-subtle / local-storage / storage / fs etc. (full list in §5). TextEncoder/TextDecoder are native C (`src/ext/qz_text_encoding.c`), not JS.

## Criterion JS4: must be auditable / hot-swappable / upgradable with the polyfill

The polyfill bundle is a **single replacement unit** (`build.js` packaging + composition controlled by switches like `QZ_WITH_GRPC`, bytecode embedded in `polyfill_default.c`). In JS = upgrades do not touch C or recompile firmware; in C every revision is a vendored patch + rebase debt (see the uvhttp cost in §7).

---

# 4. Boundary criteria (four grey-area questions) -- classification procedure for a new module

When a new capability request appears, answer the four questions in order:

```
new capability request
 │
 ├─ Q1 protocol/policy semantics (state machine/decision points/semantic interpretation)? ──yes──▶ JS
 │    no
 ├─ Q2 byte-level single-call primitive (no cross-call state)? ──────────yes──▶ C
 │    no
 ├─ Q3 performance bottleneck (measured) and long-stable interface? ──────────────yes──▶ consider dropping into C;
 │    (continue to Q4 either way)                               │   JS interface unchanged
 │    no
 ├─ Q4 cross-implementation interop / follow standard evolution? ────────────────yes──▶ JS
 │    no
 └─ default to JS (programmable logic layer first; dropping needs extra evidence)
```

**Rules for using the four questions**:

- **Q1 takes precedence over Q2**: semantics decide ownership. Frame parsing only makes sense in a stream context; splitting "frame parsing" and "stream state machine" into C/JS halves serves neither side (grpc design §2.3 option C frame-primitive form explicitly not recommended).
- **Q3 is the only gate back to C**, and requires all three: measured bottleneck (not predicted) + stable interface period + unchanged JS interface after the drop. A drop is itself a boundary decision and must be recorded per §6.
- **Q4 reinforces "stays in JS"**: cross-implementation parity (grpc-go / nghttp2 / Node http2 comparison) and standard following depend on normative-text comparison + harness tests -- exactly how the JS layer already works; going to C loses this verification path.
- **The burden of proof for C is on the proposer**: if you cannot say which of C1-C4 holds, do not drop (cf. the one-way evidence structure of "build by default" in [[oss-library-policy]]).

---

# 5. Standard list (full classification of existing modules)

## 5.1 C layer (src/*.c)

| Module | Class | Reason (criterion) |
|---|---|---|
| qzjs.c | C | runtime lifecycle (C4) |
| context.c | C | context/JSRuntime management, extension table (C4) |
| thread.c | C | internal thread + event loop (C4) |
| worker.c | C | THREAD backend worker management; PROCESS dispatch removed, wrapped by JS worker.js (C4 + JS1/JS2, commit `606acb81`) |
| ipc_process.c | C | PROCESS backend process worker / spawn primitives (C4 + C1) |
| ipc_envelope.c | C | FlatBuffers envelope codec: byte-level + zero-copy, C-internal format (C2/C3) |
| msgq.c | C | lock-free MPSC: performance-critical + stable interface (C3) |
| tcp_io.c | C | TCP/TLS primitives: transport + crypto, no protocol semantics (C2) |
| uv_io.c | C | libuv I/O primitives + TLS client template (C2) |
| bridge.c | C | C↔JS bridge: pal registration, message dispatch (C4) |
| polyfill_load.c / polyfill_default.c | C | polyfill bytecode loading (C4) |
| worker_boot_default.c | C | worker boot bytecode embedding (C4) |
| ext_crypto.c | C | mbedTLS binding, algorithm primitives (C2) |
| ext_compress.c | C | miniz binding, (de)compression primitives (C2) |
| ext_textcodec.c | C | UTF-8/Base64 byte helpers (C2) |
| qz_text_encoding.c | C | Native TextEncoder/TextDecoder (C2; full WHATWG encoding set, legacy tables trimmed by macro) |
| ext_wamr.c / ext_wasm3.c | C | wasm engine bindings (C4) |
| extension.c | C | extension registry (C4) |
| control.c | C | control plane (C4) |
| debugger.c / debugger_dap.c | C | DAP debugger (C4; debugging is a tool surface, not an application protocol) |
| cli.c | C | CLI entry (C4) |
| rt_main.c | C | `qzjs-rt` process entry (C4) |

## 5.2 JS layer (src/polyfill/src/*.js)

| Module | Class | Reason (criterion) |
|---|---|---|
| index.js / pal.js / grpc-stack.js / grpc-stack-stub.js | JS | bundle wiring layer (polyfill internal orchestration) |
| host-messaging.js | JS | host message boundary: W3C worker message contract (JS3) |
| worker.js | JS | Worker parent-side wrapper + backend choice policy (JS2/JS3; the underlying processSpawn is a C primitive) |
| worker-boot.js | JS | worker startup shim (JS3) |
| service-worker.js | JS | SW registration/lifecycle + fetch interception policy (JS2/JS3) |
| context.js | JS | multi-context + soft-suspend JS surface (JS3 auxiliary surface) |
| http-server.js | JS | HTTP/1.1 + WS server state machine (JS1) |
| websocket.js | JS | full RFC 6455 state machine (JS1) |
| http2.js | JS | RFC 7540 client frame layer + stream state machine (JS1) |
| http2-server.js | JS | RFC 7540 server engine (JS1, Phase 3 in progress) |
| hpack.js | JS | RFC 7541 codec (JS1; drop-down candidate, see D-HPACK §6.1) |
| grpc.js / grpc-server.js | JS | gRPC unary/server semantics (JS1, server Phase 3 in progress) |
| protobuf.js | JS | proto3 dynamic parsing + wire codec (JS1/JS3) |
| fetch.js | JS | fetch API surface + request semantics (JS3; transport bytes via pal.httpRequestStream) |
| cache-storage.js / local-storage.js / storage.js | JS | storage API surface + persistence policy (JS3) |
| streams.js | JS | stream primitives (JS3, standard semantics) |
| structured-clone.js | JS | structuredClone serialization (JS3; bytes into the envelope pass through C) |
| blob-file-formdata.js / encoding.js / url.js / url-pattern.js / event-target.js / event-source.js / abort.js / timers.js / performance.js / navigator.js / error-events.js / console.js / message-channel.js / broadcast-channel.js / crypto.js / crypto-subtle.js / fs.js | JS | WinterTC standard API surface (JS3; the underlying byte I/O of fs.js is in uv_io.c) |

> Note: `http2-server.js`/`grpc-server.js` were being written for H4 (Phase 3) (2026-09-09); their entry in the table above reflects their state when landed. They match this standard's prediction: the server-side h2/gRPC semantic layer is still pure JS, C only adds the TLS/ALPN byte surface.

---

# 6. Boundary decision records

Every decision on "drop into C / does the protocol go into C" leaves a trace here. New decisions are appended, history is not overwritten.

## 6.1 HPACK (D-HPACK): not dropped in the first version, decide after observing server scenarios

- **Conclusion**: HPACK codec fully in JS (hpack.js 566 lines, static table 61 + Huffman 257 + dynamic table), no drop for client scenarios; re-evaluate before Phase 3 server work (grpc design §2.4 D-HPACK).
- **Basis (grey-area Q3)**: the three conditions for a performance drop do not hold yet -- the first client version has no **measured** bottleneck (RFC 7541 Appendix C official vectors + cross-check against python hpack 14/14 green); the interface has not reached the stability point that would justify a C replacement.
- **Trigger condition**: HPACK codec becomes a **measured** drag in server concurrency/large-message scenarios → drop `pal.hpackEncode/hpackDecode` (reusing the miniz extension pattern, ~150-250 lines of C), **JS interface unchanged** (the http2.js call surface is unaware).
- **Reference**: grpc design §2.4; an observation object of [[oss-library-policy]] (same origin as the hpack.js retention decision).

## 6.2 FlatBuffers envelope: C-only, JS unaware

- **Conclusion**: the IPC envelope uses FlatBuffers, codec entirely in C (ipc_envelope.c); the JS layer is completely unaware (multi-process-model §4.2).
- **Basis**: the envelope is a **process-boundary C↔C internal format**; the JS-layer payload stays structured-clone bytes passed through unchanged; zero-copy only holds in C -- eager decoding in JS has no performance advantage (same origin as the retirement rationale of ROADMAP H5 flatbuffers.js). Cross-implementation interop (Q4) only holds for the fb normative wire format, guaranteed by the handwritten C codec (cross-validated with Python flatbuffers).
- **Counter-evidence**: JS-layer flatbuffers.js was retired for "no performance advantage + not a cross-process scenario" (H5); both sides prove: if the format is only used internally in C, it does not go into JS.

## 6.3 spawn: generalized C primitive + JS wrapper

- **Conclusion**: the C layer `qz_proc_spawn` is a general "launch any executable" primitive (exe + caller-assembled argv + fixed child channel fd=3 + skippable `require_handshake`); polyfill worker.js wraps the W3C Worker interface with it (commit `606acb81`, generality smoke-tested with `/usr/bin/echo`).
- **Basis**: process launch is a **stateless single-call system capability** (C1 + C4); Worker is a **standard API surface** (JS3) + backend choice policy (JS2). After layering, the PROCESS-specific dispatch in C was removed (worker.c), and the primitive is reusable for any child-process scenario.

## 6.4 nghttp2: rejected (a complete counterexample of a protocol library in C)

- **Conclusion**: do not vendor nghttp2, h2/HPACK all in JS (grpc design §2.2).
- **Reasons for rejection**:
  1. It breaks the architectural iron rule -- protocol policy into C would make h2 the only exception, split off from the pure-JS pattern of WS/serve();
  2. **Bridge cost ≈ building it yourself** -- nghttp2 is a C callback-style session API; bridging frame events back to JS amounts to building another h2 event interface, with engineering effort and bug surface close to a pure-JS solution;
  3. Using a sledgehammer on a nut -- the library itself is ~20k lines of C, pulling a whole engine for a well-defined gRPC h2 subset;
  4. The gRPC layer still has to be written anyway; nghttp2 only saves frames/HPACK.

## 6.5 msgq: C

- **Conclusion**: the lock-free MPSC message queue goes to C (src/msg/msgq.c).
- **Basis**: performance-critical (one ACQ_REL exchange per message + fine memory-order control, avoiding the unreliable futex wakeup on PVE 6.17) + stable interface (`qz_msg_push/pop/has_pending/free`, four symbols unchanged long-term). Thread safety is a capability only C can express (C3 + C4).

## 6.6 The three C-layer JSON sites: unified on vendored cJSON (user instruction: do not hand-write)

- **Conclusion** (changed 2026-09-11, a user instruction overturning the same-day "hand-written shared copy" decision): C-layer JSON
  always uses the vendored open-source library **cJSON** (deps/cjson/, v1.7.19, MIT,
  single-file cJSON.c + cJSON.h, strict C99, a verbatim upstream snapshot) -- do not reinvent the wheel.
  The decision that the C layer itself belongs to C is unchanged; only the implementation source changed: all hand-written JSON infrastructure was deleted.
  1. `debugger_dap.c` (originally json_parser/json_parse_string/json_get/
     json_get_int/json_emit/json_emit_string, ~280 lines): **replaced by cJSON**.
     The timing argument for C still holds -- the parse point `dap_on_stopped` handles the paused state inside a JS breakpoint,
     the world is frozen and the engine stack is at the breakpoint, so `JS_ParseJSON` would be engine reentry. But DAP is
     Content-Length framed and parses only once the whole frame has arrived (`dap_read_message`), with no incremental
     parsing need, so `cJSON_Parse` can be used directly; serialization moves to `cJSON_CreateObject` +
     `Add*` building + `cJSON_PrintUnformatted`. Behaviour is locked by `test_dap_gtest`
     (9 cases, 8 scenarios, all pass).
  2. `control.c` (call sites of the shared qz_json_get_str/get_int): **replaced
     by cJSON**. `qz_control` runs on the producer thread with no JSContext (JSRuntime is owned by
     the qzjs thread), and interrupt must be able to enqueue effectively even while the runtime is
     paused/uninitialized -- the C-layer timing is unchanged; field extraction moves to `cJSON_Parse` +
     `cJSON_GetObjectItemCaseSensitive` (correl/timeout_ms/op, three fields,
     the missing-field failure path unchanged). Full parsing still happens in dispatch (qzjs thread) via
     `JS_ParseJSON`.
  3. `ipc_process.c` (call sites of the shared copy): **replaced by cJSON**. Both call sites sit in
     a window where the JS context does not exist yet -- parent spawn synchronous handshake, child rt_main
     startup order handshake/ack (step 2) before qz_t init (step 3). Moving to
     JS would invert the startup order, so the timing argument is unchanged; handshake/ack extraction (v/role/id,
     ok/v) moves to `cJSON_IsNumber` + `valueint`, missing-field semantics unchanged.
  4. `cli.c` (json_escape/json_unescape): **kept hand-written, unchanged**. The escape
     call site builds bootstrap before `qz_create` (no engine exists, circular dependency);
     cli.c deliberately includes only the public header `qzjs/qzjs.h`, as the dogfood
     host of libqzjs -- cJSON is a library-internal dependency (not exposed in the public interface), and bringing it into the host example violates
     the dogfood boundary. The minimal escape functions stay on the host side.
- **Replacement implementation**: the `qz_json_find_val/get_str/get_int`
  static inline shared copies in `qz_internal.h` are deleted; `deps/cjson/` (cJSON.c/cJSON.h/LICENSE/
  SNAPSHOT) is vendored per the current deps mechanism, `add_library(cjson STATIC)` is linked
  into libqzjs, not installed and not exporting a public header.
- **Common premise** (unchanged): the JSON each site reads is trusted/self-produced (IDE client,
  this process's reply envelope, self-produced handshake, self-produced eval envelope), not an attack surface; cJSON's
  correctness benefit under this premise is semantic completeness (escape decoding, nested traversal), not security hardening.

---

# 7. Violation case warning: uvhttp (the real cost of a protocol in C)

The C-layer HTTP server was introduced and then entirely removed in git history -- the **negative textbook** for this standard.

**Timeline**:

| Date | commit | Event |
|---|---|---|
| 2026-08-17/18 | f9e29f4a / 0f66729f | introduce uvhttp: C-layer `serve()` extension (HTTP/HTTPS/WS/static/gzip) |
| 2026-08-23 | fc7c19ff | WS client first moved to JS RFC 6455 over raw TCP -- "C provides transport (TCP), JS provides protocol (WS)", aligned with the fetch pattern |
| 2026-08-24 | 007ca25d / a81e553b | serve() entirely replaced by pure JS (http-server.js), ext_http_server.c (uvhttp bridge) deleted |
| 2026-09-01 | 33781e86 | docs cleaned of uvhttp references, pure-JS serve() is the current architecture |

**The actual bill** (four lessons from a protocol in C):

1. **Protocol fixes = editing vendored library source**: the uvhttp low-level fixes recorded in [[httpserver-ws-fixes]] (`HPE_PAUSED_UPGRADE` pause not resumed, uvhttp state corrupted after WS 101) are all deps/uvhttp source patches -- each creates an upgrade conflict surface (rebase debt, same origin as [[quickjs-upstream-merge-strategy]]). The bug-dense part of a protocol state machine is exactly where C is hardest to iterate.
2. **The bridge surface is bug surface**: ext_http_server.c bridged uvhttp callback events back to JS (onRequest/onWSConnection...), and the bridge itself needed fixes (C boundary fixes like the `b9f5a0dc` code review findings).
3. **The feature surface is bound by C**: at removal, e2e was 6 PASS + 3 SKIP, and the SKIPs were all gzip/static/TLS -- those capabilities were lost with uvhttp; after going pure JS everything came back stronger (streaming body, backpressure, compression policy choice, ROADMAP D1-D5).
4. **Evolution stalled**: the C server form could not carry the details of WinterTC `serve()` semantics (streaming `req.body`, W3C-style connection lifecycle, permessage-deflate negotiation) and was eventually rewritten in JS.

**Current red line** (ROADMAP §6): **do not revive the uvhttp C server, it has been replaced by pure-JS serve(); re-evaluate only if performance cannot be met in JS**. "Re-evaluate" here means the §4 Q3 procedure, requiring all three: measured + stable interface + unchanged JS interface, and must first pass through a §6 decision record.

---

# 8. References

- ROADMAP §2.1 (capability primitives vs protocol policy) -- this document is its expansion and operationalization.
- commit `606acb81` -- the spawn layering example.
- brain `[[oss-library-policy]]` -- the "build by default + one-way evidence" gate pattern; this document's grey-area default to JS is isomorphic.
- brain `[[qzjs-positioning]]` -- the IoT connectivity hub positioning, constrains the capability surface boundary.
- brain `[[httpserver-ws-fixes]]` / `[[wpt-runner-removed]]` -- evidence for the uvhttp cost and the test verification boundary.
