# Extension example

Compile a custom C extension into qzjs and expose a native global function `greet(name)` to JS.

## Building (the extension must be compiled into the qzjs library, not a standalone executable)

Run from the repository root:

```bash
cmake -B build_ext \
  -DCMAKE_BUILD_TYPE=Release \
  -DQZ_EXTRA_SOURCES="$(pwd)/examples/extension/extension.c" \
  -DQZ_EXTRA_HEADERS="$(pwd)/examples/extension/greet_ext.h" \
  -DQZ_EXTENSIONS='QZ_DEFAULT_EXTENSIONS &greet_ext'
cmake --build build_ext --parallel
```

- `QZ_EXTRA_SOURCES`: adds `extension.c` to the compilation of the `qzjs` library
- `QZ_EXTRA_HEADERS`: pre-includes `greet_ext.h` into the qzjs library compilation — when
  `context.c` expands the `QZ_EXTENSIONS` table it needs to see the `extern qz_ext_t greet_ext` declaration
- `QZ_EXTENSIONS`: adds `greet_ext` (`qz_ext_t`) to the compile-time extension table

## Running

```bash
./build_ext/qzjs -e 'console.log(greet("qzjs")); console.log(greet(42))'
# Hello, qzjs!
# Hello, 42!
```

`-e` discards the expression value after evaluation, so you must call `console.log` yourself to see output.

## Key points

- The `init` hook of `qz_ext_t` runs when the context is created (inside `qz_create`); at that point
  `qz_get_active_jsctx(rt)` returns the active `JSContext*` (an internal helper declared in
  `src/base/qz_rt.h`, available only to extensions compiled into qzjs).
- Register the global with the QuickJS API (`JS_NewCFunction`/`JS_SetPropertyStr`).
- The extension is compiled together with the qzjs library; the `init`/`destroy`/`suspend`/`resume` hooks correspond to
  the context lifecycle (see the [Extensions guide](/guide/extensions)).
