---
layout: home

hero:
  name: "Qz.js"
  text: "Embed JavaScript in C"
  tagline: A small C library that runs JavaScript with standard Web APIs, on a runtime it owns.
  image:
    light: /logo.svg
    dark: /logo-dark.svg
    alt: Qz.js
  actions:
    - theme: brand
      text: Get Started
      link: /guide/quickstart
    - theme: alt
      text: Host Integration
      link: /guide/host-integration
    - theme: alt
      text: JS API
      link: /js-api/

features:
  - icon: 🧩
    title: Embeddable C API
    details: "Create an opaque runtime (`qz_t`), post JSON in, and drain JSON out. The host never touches JS objects or drives a JS event loop."
  - icon: 🌐
    title: Standard Web APIs
    details: "WinterTC-aligned globals such as fetch, crypto.subtle, streams, timers, URL, TextEncoder, WebSocket, fs, and serve(). Modules ship as precompiled bytecode and initialize on first use."
  - icon: 🔁
    title: Runtime-owned event loop
    details: "qzjs owns its libuv loop and worker threads. In the default ISOLATED model JS runs in a separate main-RT process; THREAD keeps it on an internal thread. The library never calls back into host code."
  - icon: 🪶
    title: Small, source-built footprint
    details: "Strict C99. Runtime and dependencies build from source with CMake. The project reports about 2.45 MiB stripped in the minimal profile and sub-5 ms startup for a simple script."
  - icon: 🔒
    title: Isolated runtimes
    details: "No global runtime state. Multiple independent `qz_t` instances can run in one process, with multi-context and Worker support."
  - icon: 🧰
    title: Native extensions
    details: "Optional compression, crypto, text codec, and WebAssembly engines (WAMR by default, wasm3 optional) are built as compile-time features."
  - icon: 🛠️
    title: TypeScript toolchain
    details: "`qzc` compiles JavaScript to QuickJS bytecode, or TypeScript to a JS loader plus a WebAssembly module that runs on qzjs. Downstream tools can turn the wasm into native AOT or C output."

---

## Why qzjs

If your C application needs to run user scripts, plugins, or business logic in
JavaScript, you usually end up wiring three things yourself: an engine, an event
loop, and a usable API surface.

qzjs packages those pieces as a library:

- **Engine + APIs**: QuickJS-ng (ES2023) with WinterTC-aligned Web APIs exposed as globals.
- **Execution model**: the runtime owns the loop and threads; the host exchanges JSON messages through a mailbox.
- **Integration boundary**: a small C API (`qz_create`, `qz_post_message`, `qz_recv_message`, `qz_destroy`).

It is not a general-purpose application runtime like Node.js or Bun. It is for
embedding JavaScript inside a host program.

## Quick Start

```bash
# Clone with all submodules
git clone --recursive https://github.com/adam-ikari/qzjs.git
cd qzjs

# Configure and build
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

```c
#include <qzjs/qzjs.h>
#include <stdio.h>

int main(void) {
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = "globalThis.onmessage = function (e) { postMessage(e.data); };";
    qz_t *rt = qz_create(&cfg);   /* no callback, no loop injection */
    if (!rt) return 1;

    qz_post_message(rt, "{\"cmd\":\"echo\",\"data\":\"hi\"}", 26);

    for (;;) {
        char *json = NULL;
        size_t len = 0;
        int r = qz_recv_message(rt, &json, &len, 5000);
        if (r != 0) break; /* 1 = timeout, -1 = error */
        printf("received: %.*s\n", (int)len, json);
        qz_free_message(json);
    }

    qz_destroy(rt);
    return 0;
}
```

Full walkthrough: [Quick Start](/guide/quickstart). For the full C boundary, see [Host Integration](/guide/host-integration).

## How It Fits

```mermaid
flowchart LR
    HOST["Host application<br/>your C code"] <-->|"JSON in: qz_post_message<br/>JSON out: qz_recv_message"| RT["qzjs runtime (qz_t)<br/>owns loop + workers"]
    RT --> JS["QuickJS-ng + Web APIs<br/>fetch · crypto · streams · timers · fs · ..."]
    RT --> UV["libuv event loop"]
```

## Toolchain

`qzc` compiles TypeScript to a loader and a wasm module that runs on qzjs.
JavaScript input can also be compiled to QuickJS bytecode.

```bash
# TypeScript -> loader + wasm
build/qzc/ hello.ts -o dist/hello
cd dist && ../build/qzjs hello.js

# JavaScript -> bytecode
build/qzc/ input.js -o output.bc
build/qzjs --bytecode output.bc
```

See [TypeScript to Wasm](/qzc/) and [AOT Compilation](/guide/aot).

## Next Steps

- [Host Integration](/guide/host-integration) — wire the runtime into a real application
- [JS API](/js-api/) — available Web APIs and platform modules
- [TypeScript to Wasm](/qzc/) — compile TypeScript to a loader and wasm module
- [AOT Compilation](/guide/aot) — compile compute-heavy TypeScript to native AOT
