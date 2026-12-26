---
title: Build Options
description: Complete reference of qzjs CMake options — QZ_WITH_* feature toggles and QZ_BUILD_* build targets.
---

# Build Options

qzjs's CMake options live on **two separate levels**: `QZ_WITH_*` toggles
**optional features** (native extensions layered on top of the runtime), while
`QZ_BUILD_*` controls what gets built (tests, examples, debugger). libuv is a
**hard dependency** — it is always built from the `deps/libuv` submodule and
there is no option to disable it. Defaults are sensible for a full-featured
Linux build.

## Feature Toggles (`QZ_WITH_*`)

These toggle optional native extensions on top of the WinterTC-compatible
runtime.

| Option | Default | Description |
|--------|---------|-------------|
| `QZ_WITH_TLS` | ON | mbedTLS for HTTPS. Forces `QZ_WITH_CRYPTO_EXT=ON` — a TLS client without `crypto.subtle` (no cert hashing, no WebCrypto key derivation) is not a complete WinterTC runtime. Disable to remove mbedTLS entirely. |
| `QZ_WITH_COMPRESS` | ON | miniz compression extension. Adds gzip/zlib/deflate to the JS API. |
| `QZ_WITH_CRYPTO_EXT` | ON | `crypto.subtle` extension: SHA-256/384/512, HMAC, PBKDF2, AES-GCM via mbedTLS. May be used without TLS (HTTP-only); required by `QZ_WITH_TLS`. When OFF, `crypto.subtle` is `undefined` (no JS fallback). |
| `QZ_WITH_TEXTCODEC` | ON | Native UTF-8/Base64 helpers (`pal.nativeEncodeUtf8`/`nativeBtoa`/`nativeAtob`). TextEncoder/TextDecoder themselves are always native C. |
| `QZ_WITH_NONUTF_ENCODINGS` | ON | Enable all WHATWG legacy encodings (single-byte, GBK/gb18030, Big5, EUC-JP, ISO-2022-JP, Shift_JIS, EUC-KR, x-user-defined) in native TextDecoder. OFF trims to UTF-8/UTF-16. |
| `QZ_WITH_WAMR` | ON | WAMR WebAssembly engine (Fast Interpreter + AOT). Default WASM engine. See [AOT Compilation](/guide/aot) for the TypeScript AOT toolchain. |
| `QZ_WITH_WASM3` | OFF | wasm3 WebAssembly interpreter (alternative, more portable). |
| `QZ_WITH_SQLITE` | ON | Native SQLite extension (`sqlite` global). The official amalgamation is downloaded at configure time (or taken from `QZ_SQLITE_DIR`); configure fails when it cannot be obtained. |

**Note:** `QZ_WITH_WAMR` and `QZ_WITH_WASM3` are mutually exclusive — both register the `WebAssembly` global.

### SQLite (`QZ_WITH_SQLITE`)

| Option | Default | Description |
|--------|---------|-------------|
| `QZ_SQLITE_DIR` | empty | Local directory with the amalgamation (`sqlite3.c`, `sqlite3.h`); when set, no download happens. |
| `QZ_SQLITE_VERSION` | `3510100` | SQLite version to download (`3510100` = 3.51.1). |
| `QZ_SQLITE_URL` | `https://sqlite.org/2025/sqlite-amalgamation-<version>.zip` | Download URL, overridable for mirrors or a pinned copy. |

The amalgamation is built as its own static library, without qzjs's `-Werror`.

The extension exposes `sqlite.open(path)` with `exec`, `run`, `all`, `get` and
`close`; errors are catchable `SqliteError` values.

## WAMR Options

| Option | Default | Description |
|--------|---------|-------------|
| `QZ_WAMR_MULTI_MODULE` | OFF | WAMR multi-module support (PoC: link the emitter product with `libqzvm.wasm`). |
| `QZ_WITH_WAMR_DEBUG_INTERP` | OFF | WAMR source-level debug-interp (GDB RSP on a TCP port). Forces the classic interpreter and disables Fast Interp. |

## Build Profiles (`QZ_PROFILE`)

`QZ_PROFILE` is a preset bundle of the `QZ_WITH_*` feature toggles. It
**only changes options not explicitly given** on the command line:
`-DQZ_PROFILE=minimal -DQZ_WITH_TLS=ON` keeps the explicit `TLS=ON`.
Empty (default) behaves bit-for-bit like the historical per-option defaults.
Any other value fails configure.

| Profile | Macro effect | qzjs size (stripped, measured) | ECMA-429 WinterTC |
|---------|--------------|-------------------------------|-------------------|
| `standard` (equivalent to empty) | Same as historical defaults: WAMR/TLS/COMPRESS/CRYPTO_EXT/TEXTCODEC=ON | Same as default build | ✅ full mandatory set met |
| `minimal` | Same as standard but **TLS=OFF** (fetch degrades to http-only; ECMA-429 has no HTTPS requirement) | **2.45 MiB** (Release/-O3); 1.81 MiB (MinSizeRel/-Os) | ✅ still met: atob/btoa, WebAssembly (WAMR), crypto.subtle, CompressionStream all present |

Re-running configure in the **same build directory** with a different
`QZ_PROFILE` recalculates the five `QZ_WITH_*` cache entries to the new
profile's defaults (status message `QZ_PROFILE changed: ...`). Explicit
`-DQZ_WITH_X` values do **not** survive a profile switch — prefer a fresh
build directory when mixing presets with explicit overrides.

## gRPC Stack (`QZ_WITH_GRPC`)

| Option | Default | Description |
|--------|---------|-------------|
| `QZ_WITH_GRPC` | ON | Embed the gRPC/HTTP2 stack (h2 + HPACK + protobuf + grpc, ~3.5k lines JS) in the polyfill bundle. Needs npm + esbuild + qjsc (same prerequisites as the polyfill rebuild); warns and skips when the toolchain is missing. |

## Build Targets

| Option | Default | Description |
|--------|---------|-------------|
| `QZ_BUILD_TESTS` | OFF | Build the test suite. Enables FetchContent for GoogleTest. |
| `QZ_BUILD_EXAMPLES` | OFF | Build the examples in `examples/` (httpserver, grpc-hello, stream-pipeline, worker orchestration). |
| `QZ_BUILD_CLI` | ON | Build the `qzjs` CLI (`build/qzjs`, `build/qzjs-ctl`, `build/qzjs-rt`) and `qzc`. |
| `QZ_BUILD_DEBUGGER` | OFF | Build the DAP step-debugger (adds `src/qzvm/debugger.c` + `src/qzvm/debugger_dap.c` to `libqzjs.a`). |
| `QZ_QZC_TS` | ON | Add TypeScript-to-wasm mode to `qzc`. Needs Node/npm, `wamrc`, and clang with a WASI sysroot; when any of them is missing, configure warns and builds `qzc` without TypeScript support instead of failing. `qzc` runs Binaryen `wasm-merge` when compiling TypeScript. See [TypeScript to Wasm](/qzc/). |
| `QZ_QZJS_GUEST` | OFF | Build the no-WASI qzjs guest used by `qzc`. |

> **Note:** `QZ_BUILD_DEBUGGER` and `QZ_WITH_NONUTF_ENCODINGS` are gate-checked
> by the `QZ_WITH_*` feature matrix in CI — see `.github/workflows/ci.yml`.

## Application Model (`QZ_PROCESS_MODEL`)

| Option | Default | Description |
|--------|---------|-------------|
| `QZ_PROCESS_MODEL` | ISOLATED | `ISOLATED`: host and main runtime run in separate processes (default, target shape). `THREAD`: single process, one internal thread per runtime (fallback). |

## JS Stack Budget (`QZ_JS_STACK_SIZE`)

| Option | Default | Description |
|--------|---------|-------------|
| `QZ_JS_STACK_SIZE` | empty | QuickJS JS stack budget in bytes. Empty keeps the engine default (1MB, about 1064 recursion frames). Raise it for deep recursion (e.g. Next's render pipeline): 4MB reaches about 4341 frames. The budget must stay clearly below the thread stack, which libuv sizes from `RLIMIT_STACK`. It is a check limit, not a reservation: idle-thread RSS does not change. |

## Polyfill Embedding (`QZ_POLYFILL_MODE`)

How the WinterTC polyfill bytecode is embedded; default `rodata`.

| Mode | Description |
|------|-------------|
| `rodata` | const `.rodata` array (default). |
| `compressed` | lz4-compressed `.rodata`, decompressed to the heap at load. |
| `external` | external `.polyfill` file, path from the `QZ_POLYFILL_FILE` environment variable; the loader rejects any file whose SHA-256 differs from the hash embedded at build time. |
| `host` | host hook `qz_polyfill_load_custom()`. |

## qzc TypeScript Mode (`QZ_QZC_TS`)

`QZ_QZC_TS=ON` builds the optional TypeScript path into `qzc`: an exported
`main()` becomes a JavaScript loader and a wasm module. It is ON by default;
configure switches it off with a warning when the toolchain above is
incomplete. `QZ_QZC_TS=OFF` still builds `qzc` with JS-to-bytecode support.

```bash
make build-qzc
# or:
cmake -B build-qzc -G Ninja -DCMAKE_BUILD_TYPE=Release -DQZ_QZC_TS=ON
cmake --build build-qzc --target qz_qzc --parallel
```

Build prerequisites are Node/npm, `wamrc`, and clang with WASI libc. qzc runs
`wasm-merge` when it compiles a TypeScript entry; the generated application
needs only qzjs. See [TypeScript to Wasm](/qzc/) for installation,
environment variables, and the output contract.

## Common Configurations

### Development (full debug, all features)

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Debug \
      -DQZ_BUILD_TESTS=ON -DQZ_WITH_TLS=ON \
      -DQZ_WITH_COMPRESS=ON -DQZ_WITH_CRYPTO_EXT=ON \
      -DQZ_WITH_TEXTCODEC=ON -DQZ_WITH_WAMR=ON
```

### Minimal (embedded, no networking)

```bash
cmake -B build -DCMAKE_BUILD_TYPE=MinSizeRel \
      -DQZ_WITH_TLS=OFF -DQZ_WITH_COMPRESS=OFF \
      -DQZ_WITH_CRYPTO_EXT=OFF -DQZ_WITH_TEXTCODEC=OFF \
      -DQZ_WITH_WAMR=OFF
```

### Release (production, all features)

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release \
      -DQZ_WITH_TLS=ON -DQZ_WITH_COMPRESS=ON \
      -DQZ_WITH_CRYPTO_EXT=ON -DQZ_WITH_TEXTCODEC=ON \
      -DQZ_WITH_WAMR=ON
```

## Compiler Flags

qzjs and all dependencies compile under `-std=c99 -Wall -Wextra -Werror` (enforced via `qz_enable_warnings`).

### Suppressing Unused Parameter Warnings

Engine callbacks have fixed signatures that may include unused parameters. Use `QZ_UNUSED(x)`:

```c
#include <quickjs.h>
#include "base/qz_types.h" /* QZ_UNUSED */

static JSValue my_callback(JSContext *ctx, JSValue this_val,
                           int argc, JSValue *argv) {
    QZ_UNUSED(this_val);  // suppresses -Wunused-parameter
    return JS_UNDEFINED;
}
```

## Output

| File | Description |
|------|-------------|
| `build/libqzjs.a` | Core runtime library (static, does not link libuv) |
| `build/libqz_full.a` | Aggregator: qzjs + libuv + mbedTLS + miniz + WAMR + pthread/dl/rt |
| `build/qzjs` | Standalone CLI |
| `build/qzc/` | Compiler; TypeScript mode when `QZ_QZC_TS=ON` |
| `build/test/test_*` | Test binaries (when `QZ_BUILD_TESTS=ON`) |
