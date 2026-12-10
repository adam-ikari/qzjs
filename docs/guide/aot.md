---
title: AOT Compilation
description: Compile compute-heavy TypeScript to WebAssembly and native AOT with wamrc, then run the result with qzjs.
---

# AOT Compilation

::: warning Experimental
AOT is a targeted optimization for compute-heavy TypeScript, not a drop-in
replacement for the interpreter. Code with async/generator semantics stays on
the interpreter path. Measure your own workload before adopting it.
:::

The `build.js` tool compiles a TypeScript entry point to WebAssembly. A second
step can turn that wasm into a native AOT file with `wamrc`. The generated
`glue.js` loader runs the result on qzjs.

This page covers the standalone AOT toolchain. If you only want a wasm module
plus a loader, see [TypeScript to Wasm](/qzc/) — `qzc` does not create AOT
files.

## When AOT Helps

The table below is the CI AOT performance matrix (run `48344978439`,
2026-12-10, ubuntu-latest, WAMR + wamrc 2.4.5, p50 ms; lower is better). See
[Performance Benchmarks](/guide/benchmarking) for how to reproduce it and
brain `aot-perf-memory-baseline` for the latest run.

| Workload (N) | AOT (qzjs) | Interpreter (qzjs) |
|--------------|------------|--------------------|
| `computeWork(200000)` | 2.5 ms | 20.06 ms |
| `jsonWork(50000)` | 0.14 ms | 100.686 ms |
| `validationWork(20000)` | 0.06 ms | 6.687 ms |
| `mixedWork(200000)` | 2.5 ms | 19.927 ms |
| `hpackIntBatch(200000)` | 0.55 ms | 42.556 ms |
| `varintBatch(200000)` | 2.261 ms | 49.653 ms |
| `hashBatch(200000)` | 2.5 ms | 12.312 ms |
| `policyGate(20000)` | 0.06 ms | 3.146 ms |

AOT is faster than the interpreter on every workload in this run. Keep
functions on the interpreter when AOT is not a win for them (see
[`--interp`](#keeping-functions-on-the-interpreter)).

## Prerequisites

- Node.js and npm — used by the compiler driver at build time.
- `wamrc` — the WAMR AOT compiler. It is found through `WAMRC`, then `PATH`.
- qzjs built with WAMR (`QZ_WITH_WAMR=ON`, the default).

Install the JavaScript dependencies once:

```bash
npm ci --prefix src/qzvm/aot
```

## Compile and Run

```bash
# TypeScript -> wasm -> native AOT -> glue loader
node src/qzvm/aot/build.js build src.ts myapp

# Output goes to build/aot/ by default; override with AOT_OUT_DIR.
cd build/aot
qzjs myapp.glue.js
```

Use the optional `[name]` argument to set the output prefix. The build also
accepts `--main "fn(a); fn2(b)"` to declare entry calls and `--mem <MiB>` to
change the linear-memory size.

To compile only, without `wamrc`:

```bash
node src/qzvm/aot/build.js compile src.ts myapp
```

This writes `.wasm`, `.wat`, `.strings.json`, and `.meta.json`. The `.wat` file
is a readable disassembly for inspection; the tool emits binary wasm directly,
so `.wat` is not part of the compile chain.

## Output Files

```text
build/aot/
├── myapp.glue.js   # loader; reads the sibling wasm and aot files
├── myapp.wasm      # compiled application
└── myapp.aot       # native AOT artifact, bound to the host architecture
```

Keep the three files together. The loader reads them from its own directory.
The `.aot` file is a native artifact for one architecture — compile it on the
target or cross-compile it for the target.

### Cross-compiling

`wamrc` can produce `.aot` for a 32-bit target. Pass its options through the
build:

```bash
node src/qzvm/aot/build.js build src.ts myapp --target armv7 --target-abi gnueabihf
node src/qzvm/aot/build.js build src.ts myapp --target riscv32 --target-abi ilp32d
node src/qzvm/aot/build.js build src.ts myapp --target i386 --target-abi gnu
```

The numeric value model is the same on 32-bit and 64-bit hosts, so integers
larger than 2^31 keep their value.

## Keeping Functions on the Interpreter

Use `--interp` to move named functions out of wasm and back to the qzjs
interpreter:

```bash
node src/qzvm/aot/build.js build src.ts myapp --interp formatName,buildReport
```

Callers stay in wasm; only the listed functions run in the interpreter. This is
useful for string-heavy or side-effect-heavy functions that do not benefit from
AOT. The `compile` subcommand accepts the same option and also writes
`<name>.interp.js`.

## Debugging

- `--debug` emits a wasm name section, so disassembly shows function and local
  names instead of numeric indices.
- With `--debug`, DWARF sections are added for source-level breakpoints in a
  DWARF-aware debugger.
- `--no-aot` makes the loader use only the `.wasm` file. Use it when a debugger
  cannot attach to an AOT instance.

## Limits

- AOT uses a TypeScript subset implemented by a dedicated emitter, not the
  full TypeScript language. Check the emitted diagnostics for unsupported
  constructs.
- The static part of the heap has no garbage collector. The default linear
  memory is 40 MiB; raise it with `--mem <MiB>` for long-running allocations.
- Numbers are represented as IEEE-754 doubles (53-bit integer precision).
- Async and generator code is not AOT-compiled.
- The `.aot` artifact is architecture-specific; the `.wasm` file is not.

## See Also

- [TypeScript to Wasm](/qzc/): the `qzc` two-file output and its runtime contract
- [Bytecode Compilation](/guide/bytecode): the JavaScript bytecode mode
- [Performance Benchmarks](/guide/benchmarking): current CI performance numbers
