---
title: Architecture Design
description: qzjs architecture design document — C99 runtime layering, component relationships, data flow, and extension model.
---

# qzjs Architecture Design

> **Note**: this document is in English. The Chinese translation is kept at `docs/zh/qwrt-architecture-design.md`.
>
> **Status**: deprecated (after the 2026-08-12 libuv-native migration)
>
> **This file describes the pre-2026-08-12 PAL architecture (0.1.0) and is obsolete.** After the migration qzjs
> dropped PAL and is based only on libuv (Linux/macOS): qzjs runs the libuv event loop in its own internal thread,
> the public API is reduced to 6 functions (`qz_create`/`qz_destroy`/`qz_post_message`/
> `qz_get_runtime_data`/`qz_set_runtime_data`/`qz_free`), and host and runtime communicate through
> JSON messages; the `platform/` tree, `qz_pal.h`, the `QZ_PAL_*` options and old APIs such as
> `qz_eval`/`qz_tick` were all deleted. For the current design see
> the old libuv-native plan in git history; tests use mock_libuv.
> Sections §3, §4, §7, §8, §9 and §12 below are old-architecture content kept only for historical reference.

## 1. Overview

qzjs is a lightweight QuickJS-ng runtime wrapper that provides a platform abstraction layer (PAL) and a WinterTC-compatible JS polyfill for embedding a JavaScript runtime in C applications.

### Design goals

- **Minimal dependencies**: the core depends only on QuickJS-ng + C11; PAL and extensions are enabled on demand
- **Portable**: I/O abstracted behind the PAL interface, with libuv (Linux/macOS), FreeRTOS (ESP32) and mock (tests) backends
- **WinterTC compatible**: the JS polyfill provides Web APIs such as fetch, console, crypto, streams and timers
- **Extensible**: native extensions (compression, crypto, WASM, ...) registered through qz_ext_t hooks
- **Single-threaded model**: a JSContext is bound to its creating thread, and the event loop is driven through PAL `run_cycle`

### Not included

- LLM/Agent logic
- Higher-level application frameworks (qzjs provides a runtime, not business logic)

## 2. Architecture

```
┌─────────────────────────────────────────────────────┐
│                    qzjs                              │
│                                                      │
│  ┌─────────────┐  ┌───────────┐  ┌───────────────┐ │
│  │  qzjs.c     │  │ context.c │  │ extension.c   │ │
│  │  (core API) │  │ (multi-ctx)│ │ (ext registry)│ │
│  └──────┬──────┘  └─────┬─────┘  └───────┬───────┘ │
│         │               │                │          │
│  ┌──────┴───────────────┴────────────────┴───────┐  │
│  │              bridge.c (JS↔PAL bridge)         │  │
│  └──────────────────────┬────────────────────────┘  │
│                         │                            │
│  ┌──────────────────────┴────────────────────────┐  │
│  │              qz_pal_t (PAL interface)         │  │
│  │  http | fs | storage | timer | time | run_cycle│  │
│  └──────────────────────┬────────────────────────┘  │
│                         │                            │
│  ┌──────────┬───────────┼───────────┬──────────────┐│
│  │ pal_uv   │pal_freertos│ pal_mock │  (new PAL)    ││
│  │ (libuv)  │(ESP-IDF)   │ (tests)  │              ││
│  └──────────┴───────────┴───────────┴──────────────┘│
│                                                      │
│  ┌──────────────────────────────────────────────┐   │
│  │  JS Polyfill (WinterTC)                      │   │
│  │  fetch | console | crypto | streams | timers │   │
│  │  fs | storage | url | encoding | ...         │   │
│  └──────────────────────────────────────────────┘   │
│                                                      │
│  ┌──────────────────────────────────────────────┐   │
│  │  extensions (qz_ext_t)                      │   │
│  │  compress | crypto | textcodec | WAMR  │   │
│  └──────────────────────────────────────────────┘   │
└─────────────────────────────────────────────────────┘

dependencies:
  QuickJS-ng (JS engine)
  mbedTLS (TLS/crypto, optional)
  miniz (compression, optional)
```

## 3. Core API

### 3.1 Lifecycle

```c
// config
typedef struct qz_config_t {
    const qz_pal_t *pal;          // PAL instance (required)
    int debug;                       // debug output
    const qz_ext_t **extensions;  // extension array (NULL-terminated, may be NULL)
} qz_config_t;

// create/destroy
qz_t *qz_create(const qz_config_t *config);
void qz_destroy(qz_t *rt);

// reset (keep the PAL, rebuild the JS runtime)
int qz_reset(qz_t *rt, const qz_config_t *config);
```

### 3.2 JS execution

```c
// run JS code, return the result string (caller frees with qz_free)
int qz_eval(qz_t *rt, const char *code, char **result);

// run QuickJS bytecode (for precompiled bundles)
int qz_eval_bytecode(qz_t *rt, const uint8_t *bytecode, size_t len, char **result);

// call a global function
int qz_call(qz_t *rt, const char *func, const char *args_json, char **result);

// process pending JS microtasks (Promise callbacks etc.)
int qz_tick(qz_t *rt);

// free memory returned by qz_eval/qz_call
void qz_free(void *ptr);
```

### 3.3 Multiple contexts

qzjs can create several JS contexts in one runtime to isolate execution environments:

```c
// derive a new context from the current one, return context_id
int qz_spawn(qz_t *rt, const qz_config_t *config);

// suspend the current context and switch to the given one
int qz_suspend(qz_t *rt);
int qz_resume(qz_t *rt, int context_id);

// destroy the given context
int qz_destroy_ctx(qz_t *rt, int context_id);

// get the id of the active context
int qz_get_active_ctx_id(qz_t *rt);
```

### 3.4 Extension registration

```c
// register an extension on an already created runtime
int qz_register_ext(qz_t *rt, const qz_ext_t *ext);
```

## 4. PAL interface

The PAL (Platform Abstraction Layer) sits between qzjs and platform I/O. All asynchronous operations are reported through callbacks.

### 4.1 PAL vtable

```c
struct qz_pal_t {
    void *user_data;

    // HTTP
    void (*http_request)(qz_pal_t*, const char *url, const char *method,
                         const char *headers, const char *body, size_t body_len,
                         qz_pal_cb_t cb, void *cb_data);
    void (*http_request_stream)(qz_pal_t*, const char *url, const char *method,
                                const char *headers, const char *body, size_t body_len,
                                qz_pal_stream_ops_t *ops);
    void (*http_abort)(qz_pal_t*);                    // optional: cancel the active stream

    // filesystem
    void (*fs_read)(qz_pal_t*, const char *path, qz_pal_cb_t, void*);
    void (*fs_write)(qz_pal_t*, const char *path, const char *data, size_t, qz_pal_cb_t, void*);
    void (*fs_exists)(qz_pal_t*, const char *path, qz_pal_cb_t, void*);
    void (*fs_remove)(qz_pal_t*, const char *path, qz_pal_cb_t, void*);
    void (*fs_list)(qz_pal_t*, const char *path, qz_pal_cb_t, void*);

    // key-value storage
    void (*storage_get)(qz_pal_t*, const char *key, qz_pal_cb_t, void*);
    void (*storage_set)(qz_pal_t*, const char *key, const char *value, size_t, qz_pal_cb_t, void*);
    void (*storage_del)(qz_pal_t*, const char *key, qz_pal_cb_t, void*);

    // timers
    void *(*timer_start)(qz_pal_t*, uint64_t delay_ms, int repeat, qz_pal_cb_t, void*);
    void (*timer_stop)(qz_pal_t*, void *handle);

    // time
    uint64_t (*time_now)(qz_pal_t*);    // milliseconds
    uint64_t (*hrtime)(qz_pal_t*);       // nanoseconds

    // log/memory/random
    void (*log)(qz_pal_t*, int level, const char *msg);
    void *(*mem_alloc)(qz_pal_t*, size_t);
    void (*mem_free)(qz_pal_t*, void*);
    void (*random_bytes)(qz_pal_t*, uint8_t *buf, size_t len);

    // event-loop drive (optional, NULL = no event loop)
    int (*run_cycle)(qz_pal_t*, int timeout_ms);
};
```

### 4.2 Streaming HTTP callbacks

```c
typedef struct qz_pal_stream_ops {
    void (*on_headers)(void *user_data, int status, const char *headers_json);
    void (*on_data)(void *user_data, const char *data, size_t len);
    void (*on_end)(void *user_data, int error_status, const char *error_msg);  // 0=success, negative=error; error_msg is non-NULL only when error_status != 0 and lives only for the callback
    void *user_data;
} qz_pal_stream_ops_t;
```

### 4.3 PAL callback conventions

- All callbacks fire on the PAL's event-loop thread
- `qz_pal_cb_t` signature: `void (*)(void *user_data, int status, const char *data, size_t data_len)`
- Inside a callback you may safely call `qz_defer_callback` to post work to the JS thread
- `run_cycle` drives the event loop: `timeout_ms < 0` blocks until an event, `0` is non-blocking, `> 0` blocks at most N milliseconds

### 4.4 PAL implementations

| PAL | Platform | Event loop | HTTP | TLS | FS | Storage |
|-----|------|---------|------|-----|-----|---------|
| pal_uv | Linux/macOS | libuv | libuv TCP + mbedTLS | mbedTLS | POSIX | memory |
| pal_freertos | ESP32-S3 | FreeRTOS event group | lwIP + mbedTLS | mbedTLS + cert bundle | LittleFS/SPIFFS | NVS |
| pal_mock | tests | synchronous | mock responses | — | in-memory KV | in-memory KV |

## 5. Extension system

### 5.1 Extension interface

```c
typedef struct qz_ext_t {
    const char *name;
    int version;
    int (*init)(qz_ext_t *ext, qz_t *rt);     // register JS global functions
    void (*destroy)(qz_ext_t *ext, qz_t *rt);
    int (*suspend)(qz_ext_t *ext, qz_t *rt);   // when a context is suspended
    int (*resume)(qz_ext_t *ext, qz_t *rt);    // when a context resumes
    void *user_data;
} qz_ext_t;
```

### 5.2 Built-in extensions

| Extension | Build option | Function |
|------|---------|------|
| ext_compress | QZ_WITH_COMPRESS | DEFLATE/gzip compression and decompression (miniz) |
| ext_crypto | QZ_WITH_CRYPTO_EXT | crypto.subtle (mbedTLS: AES-GCM, PBKDF2, SHA, HMAC) |
| ext_textcodec | QZ_WITH_TEXTCODEC | UTF-8/Base64 codec |
| ext_WAMR | QZ_WITH_WAMR | WebAssembly execution (WAMR engine) |

## 6. JS Polyfill

The polyfill provides WinterTC-compatible Web APIs, compiled to QuickJS bytecode and embedded in the binary.

### 6.1 Module list

| Module | Globals | Depends on PAL |
|------|---------|---------|
| fetch | `fetch`, `Headers`, `Request`, `Response` | http_request_stream |
| console | `console` | log |
| crypto | `crypto`, `crypto.subtle` | random_bytes + ext_crypto |
| streams | `ReadableStream`, `WritableStream` | — |
| timers | `setTimeout`, `setInterval`, `clearTimeout` | timer_start/stop |
| fs | `fs.read`, `fs.write` etc. | fs_* |
| storage | `storage.get/set/delete` | storage_* |
| encoding | `TextEncoder`, `TextDecoder` | ext_textcodec |
| url | `URL`, `URLSearchParams` | — |
| abort | `AbortController`, `AbortSignal` | — |
| performance | `performance.now()` | hrtime |
| event-target | `EventTarget`, `Event`, `CustomEvent` | — |
| blob | `Blob`, `File`, `FormData` | — |
| message-channel | `MessageChannel`, `MessagePort` | — |
| navigator | `navigator` | — |
| structured-clone | `structuredClone` | — |
| error-events | `ErrorEvent` | — |

### 6.2 Build process

The polyfill sources (`src/polyfill/src/*.js`) are bundled by `src/polyfill/build.js` with esbuild into a single `polyfill.js`, then compiled with `qjsc -C` into a C byte array (`build/<bin>/generated/polyfill/polyfill_default.c`, intermediate artifacts do not land in src/), and linked into the qzjs binary.

## 7. Build system

### 7.1 CMake options

| Option | Default | Meaning |
|------|------|------|
| QZ_WITH_LIBUV | ON | libuv PAL (Linux/macOS) |
| QZ_WITH_TLS | ON | mbedTLS (HTTPS + crypto extension) |
| QZ_WITH_COMPRESS | ON | miniz compression extension |
| QZ_WITH_CRYPTO_EXT | ON | crypto.subtle extension |
| QZ_WITH_TEXTCODEC | ON | UTF-8/Base64 extension |
| QZ_WITH_WAMR | ON | WAMR WASM engine |
| QZ_WITH_GRPC | OFF | embed the gRPC/HTTP2 stack in the polyfill (h2 + HPACK + protobuf + grpc, needs the polyfill rebuild toolchain) |
| QZ_BUILD_TESTS | OFF | build tests |
| QZ_BUILD_EXAMPLES | OFF | build examples |

### 7.2 Dependencies

| Dependency | Source | Purpose |
|------|------|------|
| QuickJS-ng | third_party/quickjs-ng | JS engine |
| mbedTLS | third_party/mbedtls | TLS/crypto |
| miniz | third_party/miniz | compression |
| libuv | system install | pal_uv event loop |
| WAMR | third_party/WAMR | WASM extension |

### 7.3 Build targets

| Target | Type | Meaning |
|------|------|------|
| qzjs | static library | core + default extensions |
| qz_uv | static library | pal_uv |
| qz_mock | static library | pal_mock (for tests) |
| qz_full | static library | everything merged (single-library link) |

## 8. Thread model

- **JSContext thread binding**: QuickJS's JSContext is not thread-safe. All later qz_eval/qz_tick/qz_destroy calls must happen on the same thread as qz_create.
- **Event-loop driving**: the caller drives the PAL event loop with `pal->run_cycle(timeout_ms)`. The PAL fires callbacks on the event-loop thread, and callbacks post to the JS thread with `qz_defer_callback`.
- **Simple single-thread model**: most embedders alternate `qz_tick` + `pal->run_cycle(0)` on one thread.
- **Worker thread model**: an embedder can run the event loop in a dedicated pthread for non-blocking calls.

## 9. Completing existing documents

### 9.1 PAL design document (2026-05-29-pal-design.md, 868 lines)

To add:
- the `run_cycle` interface (new; decouples the event loop from a specific library)
- the `http_abort` interface (cancel an active HTTP stream)
- `qz_pal_stream_ops_t` streaming callbacks (on_headers/on_data/on_end)
- pal_freertos streaming HTTP + TLS implementation status
- pal_uv teardown_started idempotence guard

### 9.2 ESP32 port document (2026-06-29-qzjs-esp32s3-design.md, 492 lines)

To add:
- ESP32-S3 port completion status (PAL decoupling, ESP-IDF build, streaming HTTP + TLS)
- TLS certificate verification (esp_crt_bundle_attach + VERIFY_REQUIRED)
- WiFi initialization (Kconfig setup + waiting for an IP)
- FreeRTOS PAL's http_request_stream implementation details

## 10. Roadmap

### 10.1 Short term (0.2.0)

- **Unify WASM engines**: evaluate WAMR vs WAMR, pick the default engine, remove the non-default build path
- **Windows PAL**: IOCP-based pal_win for Windows embedding
- **Independent version number**: CMake `project(qzjs VERSION 0.2.0)`, independent version management
- **install target**: `cmake --install` installs headers + static library + pkg-config file

### 10.2 Mid term (0.3.0)

- **bytecode cache**: cache compiled JS bundle bytecode on the filesystem to speed up cold start
- **lazy polyfill loading**: load polyfill modules on demand to reduce initial memory (important for ESP32)
- **WASI PAL**: a PAL backend for browser/WASM environments
- **Performance benchmarks**: a standardized benchmark suite (compared with Node.js/QuickJS)

### 10.3 Long term (1.0.0)

- **Multi-threading**: track QuickJS-ng's thread support and evaluate concurrent execution of multiple contexts
- **JS module system**: native ES module support (import/export) without bundling
- **Debugger integration**: QuickJS debugger protocol support, remote breakpoints/stepping
- **ABI stability**: freeze the ABI of qz_pal_t and qz_ext_t

## 11. Test strategy

### 11.1 Unit tests

| Test | Coverage |
|------|------|
| test_am | core API, eval, utilities, timers, storage, FS, memory |
| test_context_gtest | multi-context lifecycle, spawn/suspend/resume |
| test_extension_gtest | extension register/destroy, compress, crypto |
| test_robustness_gtest | error handling, OOM, boundary conditions |
| test_compress | compression/decompression consistency |
| test_polyfill | JS polyfill functionality |
| test_net / test_tls / test_stream | HTTP/TLS/streaming (needs network) |

### 11.2 CI

- Linux: cmake build + ctest + valgrind
- Coverage: gcov + 65% statement-coverage threshold
- ESP32: idf.py build (nightly)

## 12. File structure

```
qzjs/
├── CMakeLists.txt          # top-level CMake
├── README.md
├── .gitignore
├── include/qzjs/
│   ├── qzjs.h              # public API
│   ├── ext_compress.h
│   ├── ext_crypto.h
│   ├── ext_textcodec.h
│   ├── ext_WAMR.h
│   
├── src/
│   ├── qzjs.c              # core API implementation
│   ├── qz_internal.h     # internal header
│   ├── bridge.c            # JS↔PAL bridge
│   ├── context.c           # multiple contexts
│   ├── extension.c         # extension management
│   ├── polyfill_default.c  # compiled polyfill bytecode
│   ├── ext_compress.c
│   ├── ext_crypto.c
│   ├── ext_textcodec.c
│   ├── ext_WAMR.c
│   
├── platform/
│   ├── uv/                 # libuv PAL
│   │   ├── pal_uv.c
│   │   └── pal_uv.h
│   ├── freertos/           # FreeRTOS PAL
│   │   ├── pal_freertos.c
│   │   └── pal_freertos.h
│   └── mock/               # test mock PAL
│       ├── pal_mock.c
│       └── pal_mock.h
├── src/polyfill/
│   ├── src/                # JS polyfill sources (21 modules)
│   ├── build.js            # esbuild bundling script
│   └── package.json
├── test/
│   ├── CMakeLists.txt
│   ├── test_am.c
│   ├── test_context_gtest.cpp
│   ├── test_extension_gtest.cpp
│   ├── test_robustness_gtest.cpp
│   └── ... (other tests)
├── third_party/
│   ├── quickjs-ng/         # QuickJS-ng engine
│   ├── mbedtls/            # mbedTLS
│   └── miniz/              # miniz compression library
└── docs/
    └── ... (design documents)
```

**Note**: the tests for upper-layer tool extensions and upper-layer applications belong to the application framework, not the qzjs repository.
