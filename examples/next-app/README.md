# next-app

Example source in the shape of a Next scaffold: app router (`layout.tsx` / `page.tsx` / `route.ts`), all TSX/TS components.

## Building in Node

```sh
npm install
npx next build
```

The output is in `.next/`; the server-side chunks are webpack modules that depend on Next's server runtime (`next/dist/compiled/next-server/app-page.runtime`, async_hooks, streams, etc.).

## Relation to qzjs

- This project is a **source reference**: Next's directory conventions and TSX component style.
- Runtime verification goes through `examples/node-compat/`: pre-bundle `.next/standalone/server.js` with esbuild and run the same artifact on qzjs. The Next standalone server can currently start on qzjs and serve requests; the rendering path is still being filled in item by item (see `docs/dev/node-compat.md`).
