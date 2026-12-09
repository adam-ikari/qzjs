---
title: TypeScript to Wasm
description: Use qzc to compile a TypeScript entry point into a JavaScript loader and a WebAssembly module that runs on qzjs without Node.js.
---

# TypeScript to Wasm

`qzc` picks the output by mode. Without a flag, `.ts` input produces a loader
plus a wasm module and any other input produces QuickJS bytecode; `--wasm` and
`--bytecode` choose explicitly:

| Input | Default output | Run with |
|-------|----------------|----------|
| TypeScript (`app.ts`) | `<prefix>.js` and `<prefix>.wasm` | `qzjs app.js` from the output directory |
| JavaScript (`app.js`) | one QuickJS bytecode file (`app.bc`) | `qzjs --bytecode app.bc` |
| any input, `--wasm` | `<prefix>.js` and `<prefix>.wasm` | `qzjs app.js` from the output directory |
| any input, `--bytecode` | one QuickJS bytecode file | `qzjs --bytecode app.bc` |

`--bytecode` strips TypeScript types first (single-file transpile). The output
is one global script, so `export` modifiers are dropped and value `import`s or
re-exports are rejected (type-only imports are erased) - bundle first or use
`--wasm` for multi-file programs. `--wasm` also
accepts plain JavaScript (parsed as TypeScript), but untyped code mostly stays
on the tagged interpreter path, so the speedup is limited.

This page covers the TypeScript mode. The bytecode mode is described in
[Bytecode Compilation](/guide/bytecode).

## What qzc Produces

For a TypeScript entry point, `qzc` writes two files:

```text
dist/
├── hello.js      # loader; reads sibling wasm
└── hello.wasm    # application + qzjs runtime + qzc.meta
```

`hello.js` reads `hello.wasm` from the directory where the loader runs. The
wasm contains the compiled application, the qzjs runtime, and the `qzc.meta`
custom section.

If you need AOT, C, ELF, or shared-library output, use a downstream toolchain.
The wasm imports at most `qz_host.*`, so any host that supplies those imports
and drives the lifecycle exports can run it: `qzjs` is the reference host, and
the generated loader targets it.

::: warning Runtime contract
The wasm imports `qz_host.*` and is not a WASI module. Run it with the generated
`qzjs` loader, which supplies those imports.
:::

## Build qzc with TypeScript Support

Bytecode compilation is included in the default build. TypeScript mode is
optional because it needs additional tools:

```bash
make build-qzc
```

This configures qzc with `-DQZ_QZC_TS=ON`. Node.js and `wamrc` are used only
while building qzc. qzc runs `wasm-merge` when it compiles a TypeScript entry,
so that binary must be available at compile time. The generated application
needs only qzjs.

| Requirement | Used for | Override |
|-------------|----------|----------|
| Node.js + npm | Bundling the compiler driver and polyfill sources | None |
| `wamrc` | AOT-compiling qzc's internal encoder kernel at build time | `WAMRC=/path/to/wamrc` |
| Binaryen `wasm-merge` | Merging the application wasm with the qzjs guest when qzc compiles an entry | `WASM_MERGE=/path/to/wasm-merge`; CMake also checks `$EMSDK/upstream/bin` |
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

`make build-qzc` also builds the full runtime and CLI. A plain `make build`
still produces the bytecode-only `qzc`.

## Compile and Run

Create `hello.ts`:

```ts
export function main(): void {
    console.log("Hello from TypeScript");
}
```

Compile it:

```bash
build/qzc/ hello.ts -o dist/hello
```

Run the loader from the output directory:

```bash
cd dist
../build/qzjs hello.js
```

Expected output:

```text
Hello from TypeScript
```

The loader looks for `<name>.wasm` in the current directory. Keep the emitted
`.js` and `.wasm` files together and run `qzjs` from that directory. The wasm
filename is compiled into the loader, so renaming one file without the other
causes the load to fail.

## Entry Point

The entry is an exported `main` function with no arguments. It may return
`void` or a `Promise`:

```ts
export async function main(): Promise<void> {
    await Promise.resolve();
    console.log("async main");
}
```

Only `main` is called automatically. Other exports are available to the
compiled application but are not command-line entry points.

Relative imports are resolved from the entry file and included in the compiled
graph:

```ts
// src/main.ts
import { greet } from "./greet";

export function main(): void {
    console.log(greet("world"));
}
```

The runtime is qzjs and provides the WinterTC globals documented in the
[JS API reference](/js-api/). `require`, `process`, `Buffer`, and Node built-ins
are not available.

## Options and Metadata

```text
qzc <input> [-o <output>] [--wasm | --bytecode] [--module-name <name>] [--module-version <version>]
```

| Option | Meaning |
|--------|---------|
| `-o <prefix>` | Output prefix. `-o dist/hello` writes `dist/hello.js` and `dist/hello.wasm`; a trailing `.js` or `.wasm` is stripped. In bytecode mode it is the output file. |
| `--wasm` | Compile to `<prefix>.js` + `<prefix>.wasm` whatever the input extension. |
| `--bytecode` | Compile to QuickJS bytecode whatever the input extension (TypeScript is type-stripped first). |
| `--module-name <name>` | Write a module identity into `qzc.meta`; the output prefix does not change. |
| `--module-version <version>` | Write a module version into `qzc.meta`; the output prefix does not change. |

Without `-o`, wasm mode uses the entry path with `.ts` removed (`main.ts`
becomes `main.js` and `main.wasm`); bytecode mode writes `<input>.bc`
(`main.ts` becomes `main.bc`). It creates missing parent directories.

The wasm has a `qzc.meta` custom section with the entry name, module identity,
import list, and a SHA-256 content hash. The loader checks the hash before
instantiating the module. Rebuild with `qzc` instead of editing the wasm.

### Environment variables

| Variable | Default | Effect |
|----------|---------|--------|
| `QZC_TIMEOUT_MS` | `300000` | Compiler-driver timeout in milliseconds (maximum `3600000`). |
| `QZC_MERGE_TIMEOUT_MS` | `300000` | `wasm-merge` timeout in milliseconds. |
| `WASM_MERGE` | Detected at build time | `wasm-merge` executable used by qzc. |
| `QZC_TRACE_TIMING` | Unset | Print compiler phase timings to stderr. |

Raise the compiler timeout for very large entry points:

```bash
QZC_TIMEOUT_MS=900000 build/qzc/ large.ts -o dist/large
```

## AOT, C, and Native Outputs

`qzc` does not produce AOT (`wamrc`), C, ELF, shared-library, or native-launcher
artifacts. Those belong to downstream toolchains.

If a sibling `<name>.aot` already exists, the generated loader lets the qzjs
runtime use it. `qzc` does not create that file; without it, the loader runs the
wasm directly. To build an AOT file from TypeScript, use the
[AOT toolchain](/guide/aot).

For C or native integration, consume the wasm with a tool such as `wasm2c`, or
embed the qzjs C API. The supported runner for qzc output is qzjs.

## Troubleshooting

Build and compile failures are covered in
[Troubleshooting](/guide/troubleshooting). Common cases:

- `qzc: wasm-merge not found`: install Binaryen or set `WASM_MERGE`.
- `TS entry function 'main' was not emitted`: export a zero-argument `main`.
- `content hash mismatch`: the wasm was modified after compilation; rebuild it.
- `qzc: compiler driver timed out`: raise `QZC_TIMEOUT_MS`.

## See Also

- [Standalone CLI](/guide/cli): run JavaScript, bytecode, and generated loaders
- [Bytecode Compilation](/guide/bytecode): the JavaScript bytecode mode
- [AOT Compilation](/guide/aot): build a native AOT file from TypeScript
- [Building](/guide/building): build options and toolchain prerequisites
