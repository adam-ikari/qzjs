# pi-port

Runs the pi coding agent (`@mariozechner/pi` 0.73.1, `badlogic/pi-mono`) on qzjs
through the Node compat layer.

See `docs/dev/pi-port.md` (or `docs/zh/dev/pi-port.md`) for the dependency
matrix, the gaps found and the AOT results.

## Requirements

- the pi packages installed in a `node_modules` (`PI_ROOT`, default
  `/home/gem/.omp/plugins/node_modules`)
- a built qzjs (`QZJS`, default `build/qzjs`; a real-I/O build such as
  `build-modes/qzjs` is needed for the CLI)
- esbuild (`src/polyfill/node_modules`, or `ESBUILD=...`)

## Usage

```sh
node run.mjs cli --version   # pi --version
node run.mjs cli --help      # pi --help
node run.mjs cli list        # pi list (no network)
node run.mjs agent          # one agent turn on pi's faux provider
node run.mjs aot            # qzc --wasm the agent entry, then run the loader
```

`run.mjs` writes the generated entries and bundles to `.build/` (gitignored).
