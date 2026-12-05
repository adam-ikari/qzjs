---
title: TypeScript to Wasm
description: Use qzc to compile TypeScript into a thin JavaScript loader plus a self-contained WebAssembly module for qzjs — no Node.js at runtime.
---

# TypeScript to Wasm

`qzc` is qzjs's standalone compiler. It has two modes:

| Input | Output | Run with |
|-------|--------|----------|
| JavaScript (`app.js`) | one QuickJS bytecode file (`app.bc`) | `qzjs --bytecode app.bc` |
| TypeScript (`app.ts`) | exactly `<prefix>.js` + `<prefix>.wasm` | `qzjs app.js` from the output directory |

This page covers the TypeScript mode. The JavaScript bytecode mode is documented
in [Bytecode Compilation](/guide/bytecode).

## What qzc Produces

For a TypeScript entry point, `qzc` emits:

```text
dist/
├── hello.js      # thin loader; reads sibling wasm
└── hello.wasm    # app + qzjs VM + qzc.meta
```

There is **no** directory package, JSON sidecar, AOT file, C file, ELF, or
shared library. The wasm embeds the qzjs runtime, so the generated payload is
self-contained: the loader only supplies the `qz_host.*` imports and starts the
module.

::: warning Runtime contract
The wasm is not a WASI module and is not intended to be launched by an
arbitrary wasm host. It imports the qzjs host surface and is run by the `qzjs`
loader. `qzc` does not generate native code, C, or ELF artifacts.
:::

## Build qzc with TypeScript Support

The default build includes the bytecode compiler. TypeScript mode is optional
because it needs a compiler toolchain at **build time**:

```bash
make build-qzc
```

This configures with `-DQZ_QZC_TS=ON`. The prerequisites are build-time only;
the resulting `qzc` and the generated applications do not need Node.js,
`wamrc`, or `wasm-merge` at runtime.

| Requirement | Used for | Override |
|-------------|----------|----------|
| Node.js + npm | Bundling the compiler driver and polyfill sources | — |
| `wamrc` | AOT-compiling qzc's internal encoder kernel | `WAMRC=/path/to/wamrc` |
| Binaryen `wasm-merge` | Merging the application wasm with the qzjs guest | `WASM_MERGE=/path/to/wasm-merge`; CMake also checks `$EMSDK/upstream/bin` |
| `clang`, `lld`, WASI libc | Building the no-WASI qzjs guest | `WASI_SYSROOT=/path/to/wasi-sysroot` |

Install the JavaScript dependencies first:

```bash
npm ci --prefix src/polyfill
npm ci --prefix src/qzvm/aot
```

Raw CMake equivalent:

```bash
cmake -B build-qzc -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DQZ_QZC_TS=ON
cmake --build build-qzc --target qz_qzc --parallel
```

`make build-qzc` also links the full runtime and CLI. A plain `make build` keeps
working without any of these prerequisites; it produces the bytecode-only
`qzc`.

## Compile and Run

Create `hello.ts`:

```ts
export function main(): void {
    console.log("Hello from TypeScript");
}
```

Compile it:

```bash
build/qzc hello.ts -o dist/hello
```

Run the loader **from the output directory**:

```bash
cd dist
../build/qzjs hello.js
```

Expected output:

```text
Hello from TypeScript
```

The loader reads the sibling wasm by filename, so keep the emitted `.js` and
`.wasm` together and run the loader from the directory containing both. The
filename of the wasm is compiled into the loader; renaming only one file breaks
the pair.

## Entry Point

The entry is an exported `main` function. It must take no arguments; it may
return `void` or a `Promise`:

```ts
export async function main(): Promise<void> {
    await Promise.resolve();
    console.log("async main");
}
```

Only `main` is invoked automatically. Other exported declarations are available
to the application but are not separate command-line entry points.

Relative imports are resolved from the entry file and included in the compiled
graph:

```ts
// src/main.ts
import { greet } from "./greet";

export function main(): void {
    console.log(greet("world"));
}
```

The runtime is qzjs, not Node.js: `require`, `process`, `Buffer`, and Node
built-ins are not available. Use the WinterTC globals documented in the
[JS API reference](/js-api/).

## Options and Metadata

```text
qzc <in.ts> [-o <prefix>] [--module-name <name>] [--module-version <version>]
```

| Option | Meaning |
|--------|---------|
| `-o <prefix>` | Output prefix. `-o dist/hello` writes `dist/hello.js` and `dist/hello.wasm`; a trailing `.js` or `.wasm` is stripped. |
| `--module-name <name>` | Write a module identity into `qzc.meta`; does not change the output prefix. |
| `--module-version <version>` | Write a module version into `qzc.meta`; does not change the output prefix. |

Without `-o`, the entry path minus `.ts` is used (`main.ts` → `main.js` /
`main.wasm`). Parent directories are created as needed.

The generated wasm carries a `qzc.meta` custom section with the entry name,
module identity, import list, and a SHA-256 content hash. The loader verifies the
hash before instantiating the module. Do not edit or patch the generated wasm;
rebuild it with `qzc` instead.

### Environment variables

| Variable | Default | Effect |
|----------|---------|--------|
| `QZC_TIMEOUT_MS` | `300000` | Compiler-driver timeout in milliseconds (maximum `3600000`). |
| `QZC_MERGE_TIMEOUT_MS` | `300000` | `wasm-merge` timeout in milliseconds. |
| `WASM_MERGE` | build-time detection | `wasm-merge` executable used by qzc. |
| `QZC_TRACE_TIMING` | unset | Print compiler phase timings to stderr. |

For unusually large entry points, raise the compiler timeout:

```bash
QZC_TIMEOUT_MS=900000 build/qzc large.ts -o dist/large
```

## AOT, C, and Native Outputs

`qzc` deliberately does **not** produce AOT (`wamrc`), C, ELF, shared-library,
or native launcher artifacts. Those belong to separate downstream toolchains.

If you create a sibling `<name>.aot` yourself with `wamrc`, the generated loader
recognizes it and lets the qzjs runtime use the AOT payload; `qzc` never creates
that file. Without it, the same loader runs the wasm directly.

For C or native integration, consume the wasm with your own wasm toolchain
(for example `wasm2c`) or embed the qzjs C API. `qzc`'s supported runner is the
qzjs runtime.

## Troubleshooting

Build and compile failures are covered in
[Troubleshooting](/guide/troubleshooting). The common cases are:

- `qzc: wasm-merge not found` — install Binaryen or set `WASM_MERGE`.
- `TS entry function 'main' was not emitted` — export a zero-argument `main`.
- `content hash mismatch` — the wasm was modified after compilation; rebuild it.
- `qzc: compiler driver timed out` — raise `QZC_TIMEOUT_MS`.

## See Also

- [Standalone CLI](/guide/cli) — run JavaScript, bytecode, and generated loaders
- [Bytecode Compilation](/guide/bytecode) — the JavaScript bytecode mode
- [Building](/guide/building) — full build options and toolchain prerequisites
