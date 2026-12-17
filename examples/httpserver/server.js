/* qzjs example: full-featured HTTP server
 *
 * Demonstrates building a complete HTTP server in the application layer on
 * the capabilities qzjs provides (qzjs only provides listen/respond, file
 * reading and compression; everything else is implemented by the app):
 *
 *   1. routing     — manual path matching (/api/* JSON routes + static files)
 *   2. static files — MIME type table + reading files from STATIC_ROOT + index.html default page
 *   3. caching     — in-memory LRU cache + ETag negotiation (304 Not Modified)
 *   4. compression — gzip for large text responses (Content-Encoding: gzip + Vary)
 *   5. security    — path traversal protection + 404 / 500 handling
 *
 * Run:
 *   ./build/qzjs examples/httpserver/server.js
 *
 * Required capabilities (built into qzjs):
 *   serve({port}, handler)            — HTTP listen + respond
 *   qzjs.fs.readFileBinary(path)      — binary file reading
 *   CompressionStream('gzip')         — compression
 */

var PORT = 18080;
var STATIC_ROOT = 'examples/httpserver/public';   // static directory (relative to process cwd)
var CACHE_MAX = 128;      // max LRU cache entries
var GZIP_MIN = 1024;      // responses below this size are not compressed
var GZIP_TYPES = ['text/', 'application/json', 'application/javascript',
                  'application/xml', 'image/svg+xml'];

/* ── MIME type table ── */
var MIME = {
  '.html': 'text/html; charset=utf-8',
  '.htm':  'text/html; charset=utf-8',
  '.js':   'application/javascript',
  '.mjs':  'application/javascript',
  '.css':  'text/css',
  '.json': 'application/json',
  '.xml':  'application/xml',
  '.txt':  'text/plain; charset=utf-8',
  '.md':   'text/markdown; charset=utf-8',
  '.png':  'image/png',
  '.jpg':  'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.gif':  'image/gif',
  '.svg':  'image/svg+xml',
  '.webp': 'image/webp',
  '.ico':  'image/x-icon',
  '.woff': 'font/woff',
  '.woff2':'font/woff2',
  '.wasm': 'application/wasm',
  '.mp4':  'video/mp4',
  '.pdf':  'application/pdf',
  '.zip':  'application/zip',
  '.bin':  'application/octet-stream',
};

/* ── in-memory LRU cache: path -> {data, gz: Uint8Array|null, type, etag} ── */
var cache = new Map();

function cacheGet(path) {
  var entry = cache.get(path);
  if (entry) {
    /* LRU: on hit, refresh to the end (Map iteration order = insertion order) */
    cache.delete(path);
    cache.set(path, entry);
  }
  return entry;
}

function cachePut(path, entry) {
  cache.delete(path);
  cache.set(path, entry);
  while (cache.size > CACHE_MAX) {
    /* evict the earliest inserted (LRU oldest) */
    var oldest = cache.keys().next().value;
    cache.delete(oldest);
  }
}

function cacheClear() { cache.clear(); }

/* ── gzip compression (standard CompressionStream API) ── */
function gzipBytes(data) {
  return new Promise(function(resolve, reject) {
    var cs = new CompressionStream('gzip');
    var writer = cs.writable.getWriter();
    var reader = cs.readable.getReader();
    var chunks = [];
    var total = 0;

    reader.read().then(function pump(r) {
      if (r.done) {
        var out = new Uint8Array(total);
        var off = 0;
        for (var i = 0; i < chunks.length; i++) {
          out.set(chunks[i], off);
          off += chunks[i].length;
        }
        resolve(out);
        return;
      }
      chunks.push(r.value);
      total += r.value.length;
      return reader.read().then(pump);
    }).catch(reject);

    writer.write(data).then(function() { return writer.close(); }).catch(reject);
  });
}

/* ── ETag: simple FNV-1a hash (for cache negotiation, not cryptographic) ── */
function etagFor(data) {
  var h = 0x811c9dc5;
  for (var i = 0; i < data.length; i++) {
    h ^= data[i];
    h = (h * 0x01000193) >>> 0;
  }
  return '"' + h.toString(16) + '-' + data.length + '"';
}

/* ── extension → MIME ── */
function extname(path) {
  var i = path.lastIndexOf('.');
  return i < 0 ? '' : path.substring(i).toLowerCase();
}

/* ── read a file (with LRU cache) ── */
function loadFile(filePath) {
  var cached = cacheGet(filePath);
  if (cached) return Promise.resolve(cached);

  return qzjs.fs.readFileBinary(filePath).then(function(ab) {
    var data = new Uint8Array(ab);
    var entry = {
      data: data,
      type: MIME[extname(filePath)] || 'application/octet-stream',
      etag: etagFor(data),
    };
    cachePut(filePath, entry);
    return entry;
  });
}

/* ── JSON response helper ── */
function jsonResponse(obj, status) {
  return new Response(JSON.stringify(obj), {
    status: status || 200,
    headers: { 'Content-Type': 'application/json; charset=utf-8' },
  });
}

/* ── path traversal protection ── */
function safePath(pathname) {
  /* reject paths containing .. or a backslash, normalize duplicate slashes */
  if (pathname.indexOf('..') !== -1) return null;
  if (pathname.indexOf('\\') !== -1) return null;
  if (pathname.indexOf('\0') !== -1) return null;
  var parts = pathname.split('/').filter(function(p) { return p.length > 0; });
  return parts.join('/');
}

/* ── static file serving ── */
function serveStatic(pathname, req) {
  var rel = safePath(pathname);
  if (rel === null) {
    return jsonResponse({ error: 'forbidden' }, 403);
  }
  if (rel === '') rel = 'index.html';       // '/' → index.html
  if (rel.indexOf('.') === -1) rel += '/index.html';  // directory → index.html

  var filePath = STATIC_ROOT + '/' + rel;
  return loadFile(filePath).then(function(entry) {
    var hdrs = {
      'Content-Type': entry.type,
      'Cache-Control': 'public, max-age=3600',
      'ETag': entry.etag,
    };

    /* cache negotiation: If-None-Match → 304 */
    if (req.headers['if-none-match'] === entry.etag) {
      return new Response(null, { status: 304, headers: { 'ETag': entry.etag } });
    }

    /* compression: client accepts gzip + compressible type + large enough;
     * the result is cached in entry.gz so repeated requests are not recompressed
     * (C3 compression cache) */
    var body = entry.data;
    var acceptEnc = (req.headers['accept-encoding'] || '').toLowerCase();
    if (acceptEnc.indexOf('gzip') !== -1 &&
        body.length >= GZIP_MIN &&
        isCompressible(entry.type)) {
      var done = function(gz) {
        hdrs['Content-Encoding'] = 'gzip';
        hdrs['Vary'] = 'Accept-Encoding';
        return new Response(gz, { headers: hdrs });
      };
      if (entry.gz) return done(entry.gz);
      return gzipBytes(body).then(function(gz) {
        entry.gz = gz;
        return done(gz);
      });
    }

    return new Response(body, { headers: hdrs });
  }).catch(function() {
    return jsonResponse({ error: 'not found' }, 404);
  });
}

function isCompressible(type) {
  for (var i = 0; i < GZIP_TYPES.length; i++) {
    if (type.indexOf(GZIP_TYPES[i]) === 0) return true;
  }
  return false;
}

/* ── startup ── */
console.log('qzjs example http server starting on http://127.0.0.1:' + PORT);
console.log('  static root : ' + STATIC_ROOT);
console.log('  try:  curl http://127.0.0.1:' + PORT + '/');
console.log('        curl http://127.0.0.1:' + PORT + '/api/hello');
console.log('        curl -X POST -d "hi" http://127.0.0.1:' + PORT + '/api/echo');

var srv = serve({ port: PORT }, async function(req) {
  var u = new URL(req.url, 'http://x');
  var pathname = decodeURIComponent(u.pathname);

  /* ── routing: API ── */
  if (pathname === '/api/hello') {
    return jsonResponse({ message: 'hello from qzjs', method: req.method });
  }

  if (pathname === '/api/echo') {
    return jsonResponse({ method: req.method, echo: await req.text() });
  }

  if (pathname === '/api/cache') {
    return jsonResponse({
      cacheSize: cache.size,
      cacheMax: CACHE_MAX,
      hit: cache.get(STATIC_ROOT + '/' + 'index.html') ? true : false,
    });
  }

  if (pathname === '/api/close') {
    console.log('closing server...');
    try {
      srv.close();
      return jsonResponse({ ok: 'closing' });
    } catch (e) {
      return jsonResponse({ error: 'close failed: ' + e }, 500);
    }
  }

  /* ── routing: static files (routing, caching, compression) ── */
  return serveStatic(pathname, req);
});
