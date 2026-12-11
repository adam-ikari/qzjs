# Next-style site on qzjs (TSX + Node build + qzjs SSR)

A Next App Router-shaped site - `app/**/page.ts` and `app/**/route.ts` - built by
`scripts/build.mjs` (route manifest + generated entry, like Next's server entry)
and served by qzjs.

```text
app/
  page.tsx                # GET /  (TSX)         (optional `load(ctx)` for data)
  about/page.tsx          # GET /about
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

## How the pieces split

- **TSX source**: pages are `.tsx`; the JSX factory is `h` from
  `lib/mini-next.ts` (returns HTML strings, no React).
- **Node build**: `scripts/build.mjs` scans `app/`, generates one entry and
  bundles it with esbuild (`--jsx-factory=h --jsx-fragment=Fragment`).
- **qzjs runtime**: executes the bundle, owns the HTTP server (`serve()`) and
  runs SSR per request; SQLite backs the data layer.

`qzc` compiles TypeScript, not TSX, so the TSX step stays in the Node build:
esbuild writes one bundled `build/ssr.ts` (JSX lowered), and `QZC=<qzc>
node scripts/build.mjs` also feeds that single file to qzc.

## Faithful to Next vs not

- Faithful: `app/` file-system convention (`page.ts`, `route.ts`), per-method
  route handlers, SSR data loading, `import * as` route modules.
- Not Next: no React (pages return HTML strings), route handlers return
  `{status, headers, _body}` instead of `Response`, no middleware, no client
  hydration. The real Next server needs the native SWC binary and the full Node
  API, so this keeps the app-level shape instead.
