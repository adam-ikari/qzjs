# wasm — executing WebAssembly inside qzjs

qzjs is a dual JS + Wasm engine. The example feeds a hand-written minimal WASM module (exporting
`add(i32, i32) -> i32`) to `WebAssembly.instantiate` and calls it.

## Running

```bash
./build/qzjs examples/wasm/wasm.js
```

## Expected output

```
WebAssembly available: true
wasm add(2, 3) = 5
wasm add(-1, 1) = 0
reinstantiate add(40, 2) = 42
```

## Key points

- The byte array is a complete `.wasm` binary — the `\0asm` magic + version 1, followed by
  four sections: type / func / export / code. Reading it once builds intuition for the WASM binary format.
- Both instantiation forms are demonstrated: `instantiate(bytes)` (an ArrayBuffer view) and
  `instantiate(bytes.buffer)` (a bare ArrayBuffer).
- Pulling a module from the network works the same way: `fetch(url)` → `arrayBuffer()` → `instantiate`; the streaming
  version is `instantiateStreaming` (see the engine switches in [guide/wasm](/guide/build-options)).
- The engine is chosen at build time: WAMR (default, Fast Interp + AOT, lazy loading) or wasm3,
  compiled mutually exclusively.

## Related docs

- [Build Options](/guide/build-options) — engine switches such as `QZ_WITH_WASM3`
