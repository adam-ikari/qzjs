# qzjs HTTPServer Example

A **complete HTTP server** example (application-layer implementation) built on qzjs capabilities.

## Architecture

qzjs provides only three kinds of capabilities; everything else is implemented in the application layer:

| Capability | qzjs API | Used in this example |
|---|---|---|
| Listen + respond | `serve({port}, handler)` | receive requests, return `Response` |
| Read files | `qzjs.fs.readFileBinary(path)` | read static files (binary-safe) |
| Compression | `CompressionStream('gzip')` | gzip large text responses |

> Routing, caching, MIME, compression policy, ETag negotiation, 404/500 and all
> the other logic an HTTP server needs are written entirely in `server.js` — exactly the
> demonstration that "qzjs provides only primitives, the application layer builds
> the protocol".

## Features

- **Routing**: manual path matching
  - `GET  /api/hello` — JSON response
  - `POST /api/echo` — echoes the request body
  - `GET  /api/cache` — inspect cache state
  - `GET  /api/close` — shut down the server
  - anything else → static files
- **Static files**: MIME type table, `/` → `index.html`, directory default page,
  binary files returned as raw bytes
- **Cache**:
  - in-memory **LRU** (`Map`, capped at `CACHE_MAX`, hits refresh order)
  - **ETag** negotiation: `If-None-Match` → `304 Not Modified`
  - `Cache-Control: public, max-age=3600`
- **Compression**: gzip for large text responses
  - conditions: client `Accept-Encoding: gzip` + compressible type + size ≥ `GZIP_MIN`
  - outputs `Content-Encoding: gzip` + `Vary: Accept-Encoding`
- **Security**: path traversal protection (`..` / `\` / NUL rejected → 403)
- **Error handling**: 404 / 403 / 500

## Running

```bash
# from the repository root
./build/qzjs examples/httpserver/server.js
```

Change the port and static directory at the top of `server.js`:

```js
var PORT = 18080;                     // listening port
var STATIC_ROOT = 'examples/httpserver/public';  // static directory
```

## Testing

```bash
# home page (static file)
curl -i http://127.0.0.1:18080/

# gzip compression (request header Accept-Encoding: gzip)
curl -i -H 'Accept-Encoding: gzip' http://127.0.0.1:18080/style.css | head

# API routes
curl http://127.0.0.1:18080/api/hello
curl -X POST -d 'hello qzjs' http://127.0.0.1:18080/api/echo

# ETag cache negotiation
curl -i http://127.0.0.1:18080/style.css | grep -i etag
curl -i -H 'If-None-Match: <etag from above>' http://127.0.0.1:18080/style.css

# path traversal protection (curl normalizes ../ locally; use --path-as-is or percent-encoding)
curl -i --path-as-is http://127.0.0.1:18080/../server.js        # → 403
curl -i http://127.0.0.1:18080/%2e%2e/server.js                  # → 403

# 404
curl -i http://127.0.0.1:18080/nope

# shut down the server
curl http://127.0.0.1:18080/api/close
```

## Files

```
examples/httpserver/
├── server.js        # complete server implementation (routing/static/cache/compression)
├── README.md        # this document
└── public/          # example static assets
    ├── index.html
    ├── style.css
    └── app.js
```
