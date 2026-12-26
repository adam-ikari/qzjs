---
title: Standalone CLI
description: Use qzjs as a standalone WinterTC runtime — run JavaScript scripts, one-liners, or an interactive REPL without embedding or Node.js.
---

# Standalone CLI

qzjs ships a standalone runtime executable (built by default with `QZ_BUILD_CLI=ON`)
that runs the full WinterTC Web API surface directly — no Node.js APIs
(`process`, `require`, `Buffer`) by design.

## Build

The CLI is part of the default build:

```bash
make build      # → build/qzjs build/qzc/ build/qzjs-rt
make build-qzc  # optional TypeScript qzc
```

## Usage

```bash
qzjs script.js [args...]   # run a script file
qzjs -e 'code' [args...]   # evaluate an expression / statement
qzc app.js -o app.bc              # compile JS to bytecode (qzc tool)
qzc --help                        # qzc usage (JS + TypeScript modes)
qzjs --bytecode app.bc [args...]  # run precompiled bytecode
qzjs                       # interactive REPL (Ctrl-D to exit)
qzjs --help                # usage
qzjs --version             # version string
qzjs --seed=42 script.js  # deterministic RNG seed (reproducible Math.random())
qzjs --gc-threshold=0 app.js  # disable the threshold-GC safety net (deterministic GC only)
```

### Script mode

```bash
./build/qzjs hello.js
# hello from qzjs
```

Script args are exposed as `globalThis.arguments` (WinterCG
[proposal-cli-api](https://github.com/wintercg/proposal-cli-api) direction — the
executable name and script path are excluded):

```bash
./build/qzjs -e 'console.log(JSON.stringify(globalThis.arguments))' a b c
# ["a","b","c"]
```

### -e eval mode

```bash
./build/qzjs -e 'const r = await fetch("https://example.com"); console.log(r.status)'
```

### REPL

Run `qzjs` with no arguments for an interactive session:

```text
$ qzjs
qzjs 0.4.0 (WinterTC runtime) — type JS, Ctrl-D to exit
1 + 2
3
```

### TypeScript mode

`qzc` can compile an exported zero-argument `main()` into two files:

```bash
qzc main.ts -o dist/main
cd dist
qzjs main.js
```

`qzc` writes `main.js` and `main.wasm`. The loader reads `main.wasm` from the
current directory; the wasm contains the application, the qzjs runtime, and a
`qzc.meta` custom section. TypeScript compiles inside qzc's embedded qzjs
runtime, so the compiler needs no Node at runtime. Run the loader with qzjs; the
wasm imports `qz_host.*` and is not a WASI module.

`--module-name` and `--module-version` set `qzc.meta` fields without changing
the output prefix. `QZC_TIMEOUT_MS` raises the compiler timeout (milliseconds,
default 300000, maximum 3600000).

Building TypeScript mode (`make build-qzc` or `-DQZ_QZC_TS=ON`) requires
Node/npm, `wamrc`, and clang with a WASI sysroot. qzc runs `wasm-merge` when it
compiles a TypeScript entry. See [TypeScript to Wasm](/qzc/) for
prerequisites, entry-point rules, metadata, deployment, and troubleshooting.
`qzc` output is limited to the loader and wasm; AOT, C, ELF, shared libraries,
directory packages, and metadata sidecars come from other toolchains. For a
native AOT build from TypeScript, see [AOT Compilation](/guide/aot).

### Bytecode mode

Compile once, run many — bytecode skips parsing at startup. Compilation is
its own tool, `qzc`:

```bash
qzc app.js -o app.bc
qzjs --bytecode app.bc arg1 arg2
# hello from bytecode, 1+2 = 3 | args: ["arg1","arg2"]
```

`qzjs --compile` still works as an alias, but `qzc` is the canonical form.

Script args still work (they flow through the CLI bootstrap). Bytecode is
bound to the exact qzjs build — an incompatible file fails with
`SyntaxError: invalid version` on stderr and a nonzero exit. See
[Bytecode Compilation](/guide/bytecode).

## Runtime Behaviour

- **Async exit** — after the top-level script finishes, the runtime keeps
  running until all pending async work (timers, fetch, streams) completes, then
  exits. A 50ms `setTimeout` always fires before the process terminates.
- **Console routing** — `console.log`/`info`/`debug` → stdout;
  `console.warn`/`error` → stderr (aligned with web-runtime console semantics).
- **`globalThis.env`** — the process environment as a plain object.
- **Exit codes** — `0` success; `1` script threw (message on stderr) or the file
  was unreadable; `2` unknown flag / bad `-e` usage.
- **Deterministic RNG** — `--seed=<u64>` pins the seed behind `Math.random()`
  (and the engine's hash seed, which decides property enumeration order for
  hash-backed objects). The same seed gives an identical sequence across runs;
  `0` (the default) seeds from the clock. See
  [Layering](https://github.com/adam-ikari/qzjs/blob/master/docs/architecture/qzvm-qzjs-layering.md) constraint ③.
- **GC safety net** — the library default disables the engine's threshold GC so
  that collection only happens at explicit host points (`qz_gc()` /
  control-plane `"gc"`). The CLI is a long-running host that never drives it,
  so it enables the threshold GC by default (`--gc-threshold`, 16 MiB): cyclic
  garbage from streams, promises and event handlers is then collected under
  allocation pressure instead of accumulating until OOM. Pass
  `--gc-threshold=0` for the deterministic library default.

## Control plane (`qzjs-ctl`)

With `--control-plane=local`, the running runtime exposes a local AF_UNIX
endpoint (0600, peer-uid checked via `SO_PEERCRED`) that accepts one JSON
control command per line and writes back one receipt per command:

```bash
# start a runtime that exposes an endpoint
qzjs --control-plane=local --control-pipe=/tmp/my-qzjs.ctl app.js

# in another shell: send commands, print receipts
qzjs-ctl --pipe /tmp/my-qzjs.ctl eval '1 + 1'
qzjs-ctl --pipe /tmp/my-qzjs.ctl inspect '({a: 1})'
qzjs-ctl --pipe /tmp/my-qzjs.ctl metrics
qzjs-ctl --pipe /tmp/my-qzjs.ctl interrupt

# address another node of the process tree (worker slot id), or send raw JSON
qzjs-ctl --pipe /tmp/my-qzjs.ctl --target 1001 metrics
qzjs-ctl --pipe /tmp/my-qzjs.ctl --json '{"op":"metrics","correl":"c1"}'
```

Commands are `eval` / `inspect` / `metrics` / `interrupt`. `--target N` routes
the command through the process tree (CTL-1): `1` is the main runtime (default),
`>1` is that node's child slot (i.e. a worker process — a `new Worker(...)`
under the isolated build gets slot id 1001, 1002, …). Receipts are paired by
`correl`; the exit code is `0` when the receipt says `ok:true`, `1` otherwise.
The default path when `--control-pipe` is omitted is
`/tmp/qzjs-<pid>-<n>.ctl`. `off` (the default) exposes nothing; `in-proc`
allows in-process commands only.

## No Node.js API

The CLI intentionally exposes **no** Node-style globals — there is no `process`,
no `require`, no `Buffer`, no CommonJS. Scripts use the same WinterTC Web APIs
that embedded qzjs offers (fetch, console, crypto.subtle, ReadableStream,
timers, URL, TextEncoder, …).

## Next Steps

- [TypeScript to Wasm](/qzc/) — compile TypeScript to a loader and wasm module
- [Event Loop](/guide/event-loop) — how the library-owned loop (ISOLATED: the
  `qzjs-rt` process plus the library's host-side thread; THREAD: the
  internal qzjs thread) drives execution — the host drives nothing
- [Embedding](/guide/embedding) — the C API for host applications (mailbox consumption)
