# Next-style site on qzjs

A Next App Router-shaped site - `app/**/page.ts` and `app/**/route.ts` - built by
`scripts/build.mjs` (route manifest + generated entry, like Next's server entry)
and served by qzjs.

```text
app/
  page.ts                 # GET /
  about/page.ts           # GET /about          (optional `load(ctx)` for data)
  api/hello/route.ts      # GET /api/hello      (exported GET/POST/... handlers)
  api/stats/route.ts
lib/
  mini-next.ts            # html/json/layout/notFound/parseQuery helpers
  node-compat.ts          # Node.js API polyfill on qzjs globals (process, path,
                          # Buffer, TextEncoder/Decoder, os, crypto.randomUUID)
scripts/build.mjs         # scans app/, writes build/entry.ts, bundles
```

There is one entry, `main()` in the generated `build/entry.ts`:
- qzjs (JS host) calls it at the end of the bundle;
- qzc's loader calls it after instantiating the wasm.

When `serve()` exists the entry starts the HTTP server; in the qzc wasm guest
(no HTTP host) it executes a few routes directly to prove the compiled code path.

## Run with qzjs

```bash
node scripts/build.mjs
qzjs build/server.js
# curl localhost:18080/ ; curl localhost:18080/about ; curl 'localhost:18080/api/stats?n=1000'
```

## Compile with qzc

```bash
QZC=/path/to/build/qzc node scripts/build.mjs
cd build && /path/to/build/qzjs entry.js
```

## Faithful to Next vs not

- Faithful: `app/` file-system convention (`page.ts`, `route.ts`), per-method
  route handlers, SSR data loading, `import * as` route modules.
- Not Next: no React (pages return HTML strings), route handlers return
  `{status, headers, _body}` instead of `Response`, no middleware, no client
  hydration. The real Next server needs the native SWC binary and the full Node
  API, so this keeps the app-level shape instead.
