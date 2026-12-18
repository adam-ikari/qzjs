/**
 * qzjs Polyfill - fetch API
 *
 * Implements WHATWG Fetch standard: Headers, Request, Response, fetch()
 * Uses pal.httpRequestStream(url, method, headers_json, body, onHeaders, onData, onEnd)
 * for streaming HTTP responses via ReadableStream.
 *
 * PAL httpRequestStream callbacks:
 *   onHeaders(status, headersJson) — called once with response status and headers
 *   onData(arrayBuffer)            — called for each chunk of response body
 *   onEnd(errorStatus, errorMsg)   — response completes (0 = success);
 *                                     errorMsg = diagnostic or null
 *
 * Depends on: DOMException (from abort.js)
 */

export function setupFetch(pal) {
  'use strict';

  // ================================================================
  // Status text mapping for common HTTP status codes
  // PAL doesn't return status text, so we map it ourselves.
  // ================================================================

  var STATUS_TEXTS = {
    100: 'Continue',
    101: 'Switching Protocols',
    200: 'OK',
    201: 'Created',
    202: 'Accepted',
    203: 'Non-Authoritative Information',
    204: 'No Content',
    205: 'Reset Content',
    206: 'Partial Content',
    300: 'Multiple Choices',
    301: 'Moved Permanently',
    302: 'Found',
    303: 'See Other',
    304: 'Not Modified',
    307: 'Temporary Redirect',
    308: 'Permanent Redirect',
    400: 'Bad Request',
    401: 'Unauthorized',
    402: 'Payment Required',
    403: 'Forbidden',
    404: 'Not Found',
    405: 'Method Not Allowed',
    406: 'Not Acceptable',
    407: 'Proxy Authentication Required',
    408: 'Request Timeout',
    409: 'Conflict',
    410: 'Gone',
    411: 'Length Required',
    412: 'Precondition Failed',
    413: 'Payload Too Large',
    414: 'URI Too Long',
    415: 'Unsupported Media Type',
    416: 'Range Not Satisfiable',
    417: 'Expectation Failed',
    418: "I'm a Teapot",
    422: 'Unprocessable Entity',
    425: 'Too Early',
    426: 'Upgrade Required',
    428: 'Precondition Required',
    429: 'Too Many Requests',
    431: 'Request Header Fields Too Large',
    451: 'Unavailable For Legal Reasons',
    500: 'Internal Server Error',
    501: 'Not Implemented',
    502: 'Bad Gateway',
    503: 'Service Unavailable',
    504: 'Gateway Timeout',
    505: 'HTTP Version Not Supported',
    506: 'Variant Also Negotiates',
    507: 'Insufficient Storage',
    508: 'Loop Detected',
    510: 'Not Extended',
    511: 'Network Authentication Required'
  };

  // ================================================================
  // Helpers
  // ================================================================

  function normalizeName(name) {
    if (typeof name !== 'string') {
      name = String(name);
    }
    var normalized = name.toLowerCase();
    if (/[^a-z0-9\-!#$%&'*+.^_`|~]/.test(normalized)) {
      throw new TypeError('Invalid header name: ' + name);
    }
    return normalized;
  }

  function normalizeValue(value) {
    if (value === undefined || value === null) {
      throw new TypeError('Invalid header value');
    }
    var str = String(value);
    if (/[^\t\x20-\x7e\x80-\xff]/.test(str)) {
      throw new TypeError('Invalid header value: ' + str);
    }
    return str;
  }

  /* WHATWG method: a valid HTTP token, normalized (uppercase). Compared with
   * /^[A-Z]+$/ this accepts the full token character set (e.g. 'PATCH', 'MKCOL'),
   * and rejects invalid values such as the empty string or strings with spaces. */
  function normalizeMethod(method) {
    var m = String(method);
    if (!/^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/.test(m)) {
      throw new TypeError('Invalid HTTP method: ' + m);
    }
    return m.toUpperCase();
  }

  /* Status validation for the Response constructor: an integer in 200-599 (WHATWG Response constructor).
   * Response.error()/opaqueredirect go through an internal path that bypasses this (status 0). */
  function validateStatus(status) {
    if (!Number.isInteger(status) || status < 200 || status > 599) {
      throw new RangeError('Invalid status code: ' + status);
    }
    return status;
  }

  /* Build the normalized URL href; an invalid URL throws TypeError (WHATWG fetch requires an absolute URL). */
  function normalizeUrl(url) {
    return new URL(String(url)).href;
  }

  // String-to-Uint8Array using TextEncoder for proper UTF-8 support
  function stringToUint8Array(str) {
    return new TextEncoder().encode(str);
  }

  // Serialize a Request body to bytes: returns a Uint8Array (or null) when
  // the body is available synchronously, or a Promise<Uint8Array> when it is
  // a stream that must be read asynchronously.
  function serializeBody(body) {
    if (body == null) {
      return null;
    }
    if (typeof body === 'string') {
      return new TextEncoder().encode(body);
    }
    if (body instanceof Uint8Array) {
      return body;
    }
    if (body instanceof ArrayBuffer) {
      return new Uint8Array(body);
    }
    if (typeof body.getReader === 'function') {
      var reader = body.getReader();
      var chunks = [];
      var total = 0;
      function pump() {
        return reader.read().then(function(result) {
          if (result.done) {
            reader.releaseLock();
            var out = new Uint8Array(total);
            var off = 0;
            for (var i = 0; i < chunks.length; i++) {
              out.set(chunks[i], off);
              off += chunks[i].length;
            }
            return out;
          }
          var chunk = result.value;
          if (!(chunk instanceof Uint8Array)) {
            chunk = stringToUint8Array(String(chunk));
          }
          chunks.push(chunk);
          total += chunk.length;
          return pump();
        });
      }
      return pump();
    }
    return new TextEncoder().encode(String(body));
  }

  // ================================================================
  // Headers class
  // WHATWG Headers interface with case-insensitive header names.
  // ================================================================

  function Headers(init) {
    this._map = new Map();
    // The spec keeps set-cookie entries separately: get() returns them joined,
    // getSetCookie() and iteration return each one.
    this._setCookie = [];

    if (init === null) {
      throw new TypeError('Headers init must not be null');
    }
    if (init !== undefined) {
      if (init instanceof Headers) {
        init._map.forEach(function(value, key) {
          this._map.set(key, value);
        }.bind(this));
        this._setCookie = init._setCookie.slice();
      } else if (typeof init === 'object') {
        if (Symbol && Symbol.iterator && init[Symbol.iterator]) {
          // Iterable of [name, value] pairs
          var items = Array.from(init);
          for (var i = 0; i < items.length; i++) {
            var pair = items[i];
            if (!Array.isArray(pair) || pair.length !== 2) {
              throw new TypeError('Headers init: each header must be a [name, value] pair');
            }
            this.append(pair[0], pair[1]);
          }
        } else {
          // Plain object
          var keys = Object.keys(init);
          for (var j = 0; j < keys.length; j++) {
            this.append(keys[j], init[keys[j]]);
          }
        }
      } else {
        throw new TypeError('Headers init must be Headers, object, or iterable');
      }
    }
  }

  Headers.prototype.get = function(name) {
    var value = this._map.get(normalizeName(name));
    /* A hit with an empty-string value returns '', only a miss returns null */
    return value === undefined ? null : value;
  };

  Headers.prototype.set = function(name, value) {
    var key = normalizeName(name);
    var val = normalizeValue(value);
    if (key === 'set-cookie') this._setCookie = [val];
    this._map.set(key, val);
  };

  Headers.prototype.has = function(name) {
    return this._map.has(normalizeName(name));
  };

  Headers.prototype.delete = function(name) {
    var key = normalizeName(name);
    if (key === 'set-cookie') this._setCookie = [];
    this._map.delete(key);
  };

  Headers.prototype.append = function(name, value) {
    var key = normalizeName(name);
    var val = normalizeValue(value);
    var existing = this._map.get(key);
    if (key === 'set-cookie') this._setCookie.push(val);
    if (existing) {
      this._map.set(key, existing + ', ' + val);
    } else {
      this._map.set(key, val);
    }
  };

  Headers.prototype.getSetCookie = function() {
    return this._setCookie.slice();
  };

  // Iteration yields one pair per set-cookie value (Node and the spec do),
  // while _map keeps the combined value for get().
  Headers.prototype._pairs = function() {
    var pairs = [];
    this._map.forEach(function(value, key) {
      if (key === 'set-cookie' && this._setCookie.length) {
        for (var i = 0; i < this._setCookie.length; i++) pairs.push([key, this._setCookie[i]]);
      } else {
        pairs.push([key, value]);
      }
    }, this);
    return pairs;
  };

  Headers.prototype.forEach = function(callback, thisArg) {
    var pairs = this._pairs();
    for (var i = 0; i < pairs.length; i++) callback.call(thisArg, pairs[i][1], pairs[i][0], this);
  };

  Headers.prototype.entries = function() {
    return this._pairs()[Symbol.iterator]();
  };

  Headers.prototype.keys = function() {
    return this._pairs().map(function(p) { return p[0]; })[Symbol.iterator]();
  };

  Headers.prototype.values = function() {
    return this._pairs().map(function(p) { return p[1]; })[Symbol.iterator]();
  };

  if (Symbol) {
    Headers.prototype[Symbol.iterator] = function() {
      return this.entries();
    };
  }

  // ================================================================
  // Body mixin helper
  // Shared body consumption logic for Request and Response.
  // ================================================================

  function consumeBody(body) {
    if (typeof body === 'string') {
      return body;
    }
    if (body === null || body === undefined) {
      return '';
    }
    /* Byte bodies (the Response rebuilt from an SW reply / non-streaming network fallback) are
     * decoded as UTF-8, not as String(Uint8Array)'s comma-separated byte list */
    if (body instanceof Uint8Array || body instanceof ArrayBuffer) {
      return new TextDecoder().decode(body);
    }
    return String(body);
  }

  // ================================================================
  // Request class
  // ================================================================

  function Request(input, init) {
    init = init || {};

    // input can be a string URL or another Request
    if (input instanceof Request) {
      this._method = normalizeMethod(init.method || input.method);
      this._url = input.url;
      this._headers = new Headers(init.headers || input.headers);
      this._body = init.body !== undefined ? init.body : input._body;
      this._signal = init.signal || input.signal;
      this._redirect = init.redirect || input.redirect || 'follow';
      this._keepalive = init.keepalive !== undefined ? !!init.keepalive : input.keepalive;
      this._cache = init.cache || input.cache || 'default';
      this._mode = init.mode || input.mode || 'cors';
      this._credentials = init.credentials || input.credentials || 'same-origin';
    } else {
      this._method = normalizeMethod(init.method || 'GET');
      this._url = normalizeUrl(input);
      this._headers = new Headers(init.headers);
      this._body = init.body !== undefined ? init.body : null;
      this._signal = init.signal || null;
      this._redirect = init.redirect || 'follow';
      this._keepalive = !!init.keepalive;
      this._cache = init.cache || 'default';
      this._mode = init.mode || 'cors';
      this._credentials = init.credentials || 'same-origin';
    }

    this._bodyUsed = false;

  }

  Object.defineProperty(Request.prototype, 'method', {
    get: function() { return this._method; }
  });

  Object.defineProperty(Request.prototype, 'url', {
    get: function() { return this._url; }
  });

  Object.defineProperty(Request.prototype, 'headers', {
    get: function() { return this._headers; }
  });

  Object.defineProperty(Request.prototype, 'body', {
    get: function() { return this._body; }
  });

  Object.defineProperty(Request.prototype, 'bodyUsed', {
    get: function() { return this._bodyUsed; }
  });

  Object.defineProperty(Request.prototype, 'signal', {
    get: function() { return this._signal; }
  });

  Object.defineProperty(Request.prototype, 'redirect', {
    get: function() { return this._redirect; }
  });

  Object.defineProperty(Request.prototype, 'keepalive', {
    get: function() { return this._keepalive; }
  });

  Object.defineProperty(Request.prototype, 'cache', {
    get: function() { return this._cache; }
  });

  Object.defineProperty(Request.prototype, 'mode', {
    get: function() { return this._mode; }
  });

  Object.defineProperty(Request.prototype, 'credentials', {
    get: function() { return this._credentials; }
  });

  Request.prototype.clone = function() {
    if (this._bodyUsed) {
      throw new TypeError('Cannot clone a Request whose body has been used');
    }
    return new Request(this);
  };

  // Read any stream-like body to bytes: a ReadableStream (getReader) or a
  // generic async iterable (a Node Readable passed through the compat layer).
  function readBodyStream(body) {
    if (typeof body.getReader === 'function') {
      var reader = body.getReader();
      return pumpReader(reader);
    }
    var it = body[Symbol.asyncIterator]();
    return pumpIterator(it);
  }
  function pumpReader(reader) {
    var chunks = [];
    function pump() {
      return reader.read().then(function(result) {
        if (result.done) return concatChunks(chunks);
        chunks.push(toBodyBytes(result.value));
        return pump();
      });
    }
    return pump();
  }
  function pumpIterator(it) {
    var chunks = [];
    function pump() {
      return it.next().then(function(result) {
        if (result.done) return concatChunks(chunks);
        chunks.push(toBodyBytes(result.value));
        return pump();
      });
    }
    return pump();
  }
  function toBodyBytes(chunk) {
    if (typeof chunk === 'string') return new TextEncoder().encode(chunk);
    if (chunk instanceof ArrayBuffer) return new Uint8Array(chunk);
    return chunk;
  }

  // ── Body.formData() ────────────────────────────────────────────────────
  // urlencoded is a URLSearchParams round-trip; multipart is parsed on the
  // latin1 view of the bytes (one char per byte), so binary parts survive,
  // and each field is decoded as UTF-8 afterwards.
  function latin1FromBytes(bytes) {
    var s = '';
    for (var i = 0; i < bytes.length; i += 8192) {
      s += String.fromCharCode.apply(null, bytes.subarray(i, i + 8192));
    }
    return s;
  }
  function bytesFromLatin1(s) {
    var out = new Uint8Array(s.length);
    for (var i = 0; i < s.length; i++) out[i] = s.charCodeAt(i) & 0xff;
    return out;
  }
  function parseFormData(bytes, contentType) {
    var raw = String(contentType || '');
    var ct = raw.toLowerCase();
    if (!globalThis.FormData) throw new TypeError('FormData is not available');
    var fd = new globalThis.FormData();
    if (ct.indexOf('application/x-www-form-urlencoded') >= 0) {
      new URLSearchParams(new TextDecoder().decode(bytes)).forEach(function (value, key) {
        fd.append(key, value);
      });
      return fd;
    }
    // The boundary value is case-sensitive: read it from the raw header, not the
    // lowercased copy (a body delimited by --B does not match boundary=b).
    var boundaryMatch = /boundary=(?:"([^"]+)"|([^;]+))/i.exec(raw);
    if (ct.indexOf('multipart/form-data') < 0 || !boundaryMatch) {
      throw new TypeError('Could not parse content as FormData');
    }
    var boundary = '--' + (boundaryMatch[1] || boundaryMatch[2]).trim();
    // Split on delimiter lines ("CRLF--boundary"), not the bare boundary: a
    // part body may contain the boundary text as long as it is not a
    // delimiter. The leading CRLF makes the first delimiter well formed.
    var parts = ('\r\n' + latin1FromBytes(bytes)).split('\r\n' + boundary);
    for (var i = 1; i < parts.length; i++) {
      var part = parts[i];
      if (part.slice(0, 2) === '--') break; // closing boundary
      if (part.slice(0, 2) !== '\r\n') continue; // transport padding is not expected
      part = part.slice(2);
      var sep = part.indexOf('\r\n\r\n');
      if (sep < 0) continue;
      var head = part.slice(0, sep);
      var body = part.slice(sep + 4); // the CRLF before the next delimiter was the delimiter's
      var nameMatch = /name="([^"]*)"/i.exec(head);
      if (!nameMatch) continue;
      var data = bytesFromLatin1(body);
      var fileMatch = /filename="([^"]*)"/i.exec(head);
      if (fileMatch) {
        fd.append(nameMatch[1], new Blob([data]), fileMatch[1]);
      } else {
        fd.append(nameMatch[1], new TextDecoder().decode(data));
      }
    }
    return fd;
  }
  function concatChunks(chunks) {
    var total = 0;
    for (var i = 0; i < chunks.length; i++) total += chunks[i].length;
    var out = new Uint8Array(total);
    var off = 0;
    for (var i = 0; i < chunks.length; i++) { out.set(chunks[i], off); off += chunks[i].length; }
    return out;
  }

  Request.prototype._consumeBytes = function() {
    if (this._bodyUsed) {
      return Promise.reject(new TypeError('Body has already been used'));
    }
    this._bodyUsed = true;
    var body = this._body;
    if (body && typeof body.getReader === 'function') return readBodyStream(body);
    if (body && typeof body[Symbol.asyncIterator] === 'function') return readBodyStream(body);
    if (typeof body === 'string' || body === null || body === undefined) {
      return Promise.resolve(new TextEncoder().encode(body || ''));
    }
    if (body instanceof Uint8Array || body instanceof ArrayBuffer) {
      return Promise.resolve(toBodyBytes(body));
    }
    return Promise.resolve(new TextEncoder().encode(String(body)));
  };

  Request.prototype.text = function() {
    return this._consumeBytes().then(function(bytes) {
      return new TextDecoder().decode(bytes);
    });
  };

  Request.prototype.json = function() {
    return this.text().then(function(text) {
      return JSON.parse(text);
    });
  };

  Request.prototype.arrayBuffer = function() {
    return this._consumeBytes().then(function(bytes) {
      return bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
    });
  };

  Request.prototype.blob = function() {
    var self = this;
    return this.arrayBuffer().then(function(buf) {
      return new Blob([buf], { type: (self.headers && self.headers.get('content-type')) || '' });
    });
  };

  Request.prototype.formData = function() {
    var self = this;
    return this._consumeBytes().then(function(bytes) {
      return parseFormData(bytes, self.headers && self.headers.get ? self.headers.get('content-type') : '');
    });
  };

  // ================================================================
  // ReadableStream (streaming implementation)
  // Uses the GLOBAL streams.js ReadableStream (registered on globalThis by
  // setupStreams) so fetch response bodies interoperate with the rest of the
  // runtime: response.body.pipeTo(dest), tee(), and for-await all work. The
  // class is resolved lazily — setupStreams runs at init time (index.js),
  // before any fetch() call.
  // ================================================================

  function makeReadableStream(underlyingSource) {
    return new globalThis.ReadableStream(underlyingSource);
  }

  // ================================================================
  // Response class
  // ================================================================

  function Response(body, init) {
    init = init || {};

    var status = init.status !== undefined ? Number(init.status) : 200;
    this._status = validateStatus(status);
    /* statusText defaults to the empty string; STATUS_TEXTS is only supplied explicitly by the internal fetch path */
    this._statusText = init.statusText !== undefined ? String(init.statusText) : '';
    this._headers = new Headers(init.headers);
    this._bodyUsed = false;
    this._type = 'default';
    this._url = init.url || '';
    this._redirected = init.redirected || false;

    // body can be a ReadableStream (duck-type check) or a string/null (non-streaming)
    if (body && typeof body.getReader === 'function') {
      this._bodyStream = body;
      this._body = null;
    } else {
      this._bodyStream = null;
      this._body = body !== undefined ? body : null;
    }
  }

  Object.defineProperty(Response.prototype, 'status', {
    get: function() { return this._status; }
  });

  Object.defineProperty(Response.prototype, 'statusText', {
    get: function() { return this._statusText; }
  });

  Object.defineProperty(Response.prototype, 'ok', {
    get: function() { return this._status >= 200 && this._status <= 299; }
  });

  Object.defineProperty(Response.prototype, 'headers', {
    get: function() { return this._headers; }
  });

  Object.defineProperty(Response.prototype, 'body', {
    get: function() {
      if (this._bodyStream) return this._bodyStream;
      if (this._body == null) return null;
      // Create a ReadableStream for non-streaming responses. Byte bodies are
      // enqueued as-is: consumeBody + stringToUint8Array would UTF-8 decode
      // and re-encode them, turning invalid sequences into U+FFFD and growing
      // a binary payload.
      var arr;
      if (this._body instanceof Uint8Array) {
        arr = this._body;
      } else if (this._body instanceof ArrayBuffer) {
        arr = new Uint8Array(this._body);
      } else {
        arr = stringToUint8Array(consumeBody(this._body));
      }
      return makeReadableStream({
        start: function(controller) {
          controller.enqueue(arr);
          controller.close();
        }
      });
    }
  });

  Object.defineProperty(Response.prototype, 'bodyUsed', {
    get: function() { return this._bodyUsed; }
  });

  Object.defineProperty(Response.prototype, 'type', {
    get: function() { return this._type; }
  });

  Object.defineProperty(Response.prototype, 'url', {
    get: function() { return this._url; }
  });

  Object.defineProperty(Response.prototype, 'redirected', {
    get: function() { return this._redirected; }
  });

  Response.prototype.clone = function() {
    if (this._bodyUsed) {
      throw new TypeError('Cannot clone a Response whose body has been used');
    }
    if (this._bodyStream) {
      /* WHATWG: a streaming clone = tee. Once the original stream is locked to a reader by tee it
       * can no longer getReader, so it must be replaced wholesale by the branch streams; this object
       * and the clone each hold one branch (SW-2 cache.put relies on this: put stores a copy and the
       * caller keeps using the original response). */
      var branches = this._bodyStream.tee();
      this._bodyStream = branches[0];
      var cloned = new Response(branches[1], {
        status: this._status,
        statusText: this._statusText,
        headers: this._headers,
        url: this._url,
        redirected: this._redirected
      });
      cloned._type = this._type;
      return cloned;
    }
    var cloned = new Response(this._body, {
      status: this._status,
      statusText: this._statusText,
      headers: this._headers,
      url: this._url,
      redirected: this._redirected
    });
    cloned._type = this._type;
    return cloned;
  };

  Response.prototype.text = function() {
    var self = this;
    if (self._bodyUsed) {
      throw new TypeError('Body has already been used');
    }
    self._bodyUsed = true;

    if (self._bodyStream) {
      // Read all chunks from the stream and concatenate
      return self._readStreamFully().then(function(chunks) {
        var totalLen = 0;
        for (var i = 0; i < chunks.length; i++) {
          totalLen += chunks[i].length;
        }
        var combined = new Uint8Array(totalLen);
        var offset = 0;
        for (var i = 0; i < chunks.length; i++) {
          combined.set(chunks[i], offset);
          offset += chunks[i].length;
        }
        // Decode as UTF-8
        return new TextDecoder('utf-8').decode(combined);
      });
    }

    return Promise.resolve(consumeBody(self._body));
  };

  Response.prototype._readStreamFully = function() {
    var reader = this._bodyStream.getReader();
    var chunks = [];
    function pump() {
      return reader.read().then(function(result) {
        if (result.done) return chunks;
        var chunk = result.value;
        // Convert ArrayBuffer to Uint8Array if needed
        if (chunk instanceof ArrayBuffer) {
          chunk = new Uint8Array(chunk);
        }
        chunks.push(chunk);
        return pump();
      });
    }
    return pump();
  };

  Response.prototype.json = function() {
    return this.text().then(function(text) {
      return JSON.parse(text);
    });
  };

  Response.prototype.arrayBuffer = function() {
    var self = this;
    if (self._bodyUsed) {
      throw new TypeError('Body has already been used');
    }
    self._bodyUsed = true;

    if (self._bodyStream) {
      return self._readStreamFully().then(function(chunks) {
        var totalLen = 0;
        for (var i = 0; i < chunks.length; i++) {
          totalLen += chunks[i].length;
        }
        var combined = new Uint8Array(totalLen);
        var offset = 0;
        for (var i = 0; i < chunks.length; i++) {
          combined.set(chunks[i], offset);
          offset += chunks[i].length;
        }
        return combined.buffer;
      });
    }

    var body = self._body;
    if (body instanceof Uint8Array) {
      return Promise.resolve(body.buffer.slice(body.byteOffset, body.byteOffset + body.byteLength));
    }
    if (body instanceof ArrayBuffer) return Promise.resolve(body);
    return Promise.resolve(stringToUint8Array(consumeBody(body)));
  };

  Response.prototype.blob = function() {
    var self = this;
    return this.arrayBuffer().then(function(buf) {
      return new Blob([buf], { type: (self.headers && self.headers.get('content-type')) || '' });
    });
  };

  Response.prototype.formData = function() {
    var self = this;
    return this.arrayBuffer().then(function(buf) {
      return parseFormData(new Uint8Array(buf), self.headers && self.headers.get ? self.headers.get('content-type') : '');
    });
  };

  // Static methods

  Response.error = function() {
    /* status 0 is valid for the internal error response, bypassing the constructor's 200-599 check */
    var response = new Response(null, { statusText: '' });
    response._status = 0;
    response._type = 'error';
    return response;
  };

  Response.redirect = function(url, status) {
    if (status === undefined) status = 302;
    if (status < 300 || status > 399) {
      throw new RangeError('Invalid redirect status: ' + status);
    }
    var response = new Response(null, {
      status: status,
      headers: { location: url }
    });
    response._type = 'opaqueredirect';
    return response;
  };

  Response.json = function(data, init) {
    init = init || {};
    var body = JSON.stringify(data);
    var headers = new Headers(init.headers);
    if (!headers.has('content-type')) {
      headers.set('content-type', 'application/json');
    }
    return new Response(body, {
      status: init.status !== undefined ? init.status : 200,
      statusText: init.statusText || '',
      headers: headers
    });
  };

  // ================================================================
  // fetch function
  // ================================================================

  function fetch(input, init) {
    return new Promise(function(resolve, reject) {
      var request;

      try {
        request = new Request(input, init);
      } catch (e) {
        reject(e);
        return;
      }

      // Check if already aborted
      if (request.signal && request.signal.aborted) {
        var reason = request.signal.reason;
        if (reason === undefined) {
          reason = new DOMException('The operation was aborted.', 'AbortError');
        }
        reject(reason);
        return;
      }

      // One HTTP transfer; redirects re-enter via doRequest. redirectCount
      // guards against infinite redirect loops (WHATWG cap is 20).
      doRequest(request, resolve, reject, 0);
    });
  }

  // One HTTP transfer (plus redirect following). Each hop owns its own abort
  // listener, readable stream, and cleanup; on 3xx, follow/error/manual branch
  // before the body stream is exposed.
  function doRequest(request, resolve, reject, redirectCount) {
    // Serialize headers to JSON
    var headersObj = Object.create(null);
    request.headers.forEach(function(value, name) {
      headersObj[name] = value;
    });
    var headersJson = JSON.stringify(headersObj);

    // Serialize request body to bytes (Uint8Array) or null. Stream bodies
    // return a Promise; the PAL call below is deferred until it resolves.
    var requestBodyBytes = serializeBody(request.body);

    var aborted = false;
    var onAbort;
    var streamController = null;
    var abandoned = false;   /* this hop's stream was abandoned due to a redirect */
    var streamCancelled = false; /* consumer cancelled the response body stream */
    /* Abort handle for this hop's underlying transport: the op id returned by pal.httpRequestStream.
     * On signal abort / body cancel, pal.httpRequestAbort(opId) really aborts the libuv connection
     * (closes the socket, triggers on_end) instead of just dropping the callbacks. 0 = no op. */
    var opId = 0;

    var resolved = false;    /* fetch promise already settled (prevents onEnd from rejecting twice) */
    /* The first hop's serialized request body. 307/308 redirects must resend the body, but a
     * streaming body has already been read by serializeBody, so the original Request._body cannot
     * be reused -- only these bytes can. */
    var sentBodyBytes = null;
    var sentBodyReady = false;
    if (request.signal) {
      onAbort = function() {
        aborted = true;
        var reason = request.signal.reason;
        if (reason === undefined) {
          reason = new DOMException('The operation was aborted.', 'AbortError');
        }
        if (streamController) {
          try { streamController.error(reason); } catch (e) {}
        }
        /* Connection-level abort: let the C layer close the underlying socket (on_end fires, and
         * aborted is already set so the fetch promise is not rejected twice). When opId is 0 (the
         * request body is still being serialized and the op is not created yet), whenBodyReady's
         * aborted check skips creation. */
        if (opId && typeof pal.httpRequestAbort === 'function') {
          try { pal.httpRequestAbort(opId); } catch (e) {}
        }
        reject(reason);
      };
      request.signal.addEventListener('abort', onAbort);
    }

    function cleanupAbort() {
      if (request.signal && onAbort) {
        request.signal.removeEventListener('abort', onAbort);
      }
    }

    // Run cb once the request body is ready. Serialization is synchronous
    // except for stream bodies (async read); a failed read rejects the fetch.
    function whenBodyReady(cb) {
      function deliver(bytes) {
        sentBodyBytes = bytes;
        sentBodyReady = true;
        cb(bytes);
      }
      if (requestBodyBytes && typeof requestBodyBytes.then === 'function') {
        requestBodyBytes.then(deliver, function(err) {
          if (aborted) return;
          cleanupAbort();
          reject(new TypeError('fetch failed: ' + (err || 'unknown error')));
        });
      } else {
        deliver(requestBodyBytes);
      }
    }

    /* SW-1: Service Worker fetch interception. When an activated controller exists, hand the
     * request to service-worker.js's __qz_sw_intercept__ (request + serialized body).
     * Returns true = the SW took over this request; on timeout / SW fallback it calls
     * onFallback(bytes) to continue on the network path (bytes are reused, avoiding a second
     * consumption of a streaming body). Once the SW explicitly falls back, swBypassed is set so
     * the same request is never dispatched again (prevents an SW-network-SW loop).
     * abort: once the SW takes over, the signal listener rejects with AbortError (exactly as on
     * the normal network path), and the settle hook removes the listener after settling. */
    var swBypassed = false;
    function swDispatch(bytes, onFallback) {
      if (swBypassed) return false;
      if (globalThis.__qz_sw_mode__) return false; /* no recursive interception inside the SW thread */
      var svc = globalThis.navigator && globalThis.navigator.serviceWorker;
      if (!svc || typeof svc.__qz_sw_intercept__ !== 'function') return false;
      var settleHook = null;
      var oldOnAbort = onAbort;
      if (request.signal && onAbort) {
        onAbort = function() {
          oldOnAbort();
          if (!aborted) return;
          var reason = request.signal.reason;
          if (reason === undefined) {
            reason = new DOMException('The operation was aborted.', 'AbortError');
          }
          reject(reason);
        };
        settleHook = cleanupAbort;
      }
      var taken = svc.__qz_sw_intercept__(request, bytes, resolve, reject,
        function(fbBytes) { swBypassed = true; onFallback(fbBytes); },
        settleHook) === true;
      if (!taken && settleHook) { onAbort = oldOnAbort; }
      return taken;
    }

    // Fallback to non-streaming httpRequest if streaming not available.
    // pal.httpRequest returns a Promise<string> (resolves with the body on
    // success, rejects with an error string on failure); it does NOT provide
    // the HTTP status or headers, so the Response is built with status 200
    // and empty headers (the non-streaming PAL contract's limitation).
    if (typeof pal.httpRequestStream !== 'function') {
      // The non-streaming PAL API accepts only a string body, so decode the
      // serialized bytes (lossless round-trip for text bodies).
      whenBodyReady(function startNonStream(bytes) {
        if (aborted) { return; }
        if (swDispatch(bytes, startNonStream)) { return; }
        cleanupAbort();
        var bodyStr = bytes ? new TextDecoder().decode(bytes) : null;
        var p = pal.httpRequest(request.url, request.method, headersJson, bodyStr);
        Promise.resolve(p).then(function(data) {
          if (aborted) return;
          var resBytes = stringToUint8Array(data || '');
          var res = new Response(resBytes, {
            status: 200,
            headers: new Headers()
          });
          res._url = request.url;
          resolve(res);
        }, function(err) {
          if (aborted) return;
          reject(new TypeError('fetch failed: ' + (err || 'unknown error')));
        });
      });
      return;
    }

    // Create a ReadableStream that will receive chunks from PAL callbacks.
    // cancel() fires when the consumer cancels the body (reader.cancel /
    // pipeTo abort): abort the underlying transfer so no more onData arrives
    // and the socket is torn down, not just the JS-side stream.
    var readableStream = makeReadableStream({
      start: function(controller) {
        streamController = controller;
      },
      cancel: function(reason) {
        streamCancelled = true;
        if (opId && typeof pal.httpRequestAbort === 'function') {
          try { pal.httpRequestAbort(opId); } catch (e) {}
        }
      }
    });

    // PAL streaming callbacks
    function onHeaders(status, headersJsonStr) {
      if (aborted) return;

      var parsedHeaders = {};
      if (headersJsonStr) {
        try {
          parsedHeaders = JSON.parse(headersJsonStr);
        } catch (e) {
          // If headers parse fails, use empty headers
        }
      }

      // === redirect handling (3xx) ===
      if (status >= 300 && status <= 399) {
        if (request.redirect === 'error') {
          cleanupAbort();
          reject(new TypeError('fetch failed: redirect mode is "error"'));
          return;
        }
        if (request.redirect === 'manual') {
          cleanupAbort();
          var manualRes = new Response(null, { statusText: '' });
          manualRes._status = 0;
          manualRes._type = 'opaqueredirect';
          resolve(manualRes);
          return;
        }
        /* redirect === 'follow' (default) */
        if (redirectCount >= 20) {
          cleanupAbort();
          reject(new TypeError('fetch failed: too many redirects'));
          return;
        }
        var location = parsedHeaders['location'] || parsedHeaders['Location'] || null;
        if (location) {
          var nextUrl;
          try {
            nextUrl = new URL(location, request.url).href;
          } catch (e) {
            cleanupAbort();
            reject(new TypeError('fetch failed: invalid redirect location'));
            return;
          }
          var nextInit = {
            method: request.method,
            headers: request.headers,
            signal: request.signal,
            redirect: request.redirect,
            keepalive: request.keepalive,
            cache: request.cache,
            mode: request.mode,
            credentials: request.credentials
          };
          /* 301/302 (POST→GET) and 303 drop the body; 307/308 keep method+body.
           * 307/308 resend the serialized bytes (a streaming body was already read by the first hop). */
          if (status === 303 ||
              (status === 301 && request.method === 'POST') ||
              (status === 302 && request.method === 'POST')) {
            nextInit.method = 'GET';
          } else {
            nextInit.body = sentBodyReady ? sentBodyBytes : request.body;
          }
          var nextReq = new Request(nextUrl, nextInit);
          cleanupAbort();
          abandoned = true;
          doRequest(nextReq, resolve, reject, redirectCount + 1);
          return;
        }
        /* No Location header: fall through and return the response as-is */
      }

      var headers = new Headers(parsedHeaders);
      var resp = new Response(readableStream, {
        status: status,
        statusText: STATUS_TEXTS[status] || '',
        headers: headers,
        url: request.url
      });

      resolved = true;       /* later EOF from onEnd only closes the stream, never rejects */
      resolve(resp);
    }

    function onData(chunk) {
      if (aborted || abandoned || streamCancelled || !streamController) return;
      // chunk is an ArrayBuffer from the bridge; convert to Uint8Array
      var arr;
      if (chunk instanceof ArrayBuffer) {
        arr = new Uint8Array(chunk);
      } else if (chunk instanceof Uint8Array) {
        arr = chunk;
      } else {
        // String fallback
        arr = stringToUint8Array(String(chunk));
      }
      /* The global ReadableStream's controller.enqueue throws TypeError once the stream has been
       * cancelled/closed/errored; a body abandoned by the consumer must not crash the bridge callback. */
      try { streamController.enqueue(arr); } catch (e) {}
    }

    function onEnd(errorStatus, errorMsg) {
      // Clean up abort listener
      cleanupAbort();

      if (aborted || abandoned || streamCancelled) return;

      /* Network error (connect/handshake/TLS failure/proxy refusal) and the fetch promise has not
       * settled yet: must reject, otherwise fetch stays pending forever. errorStatus semantics:
       *   0      -- normal completion;
       *   < 0    -- qzjs error code (network/TLS/invalid argument...);
       *   > 0    -- HTTP status passed through when a proxy refuses (407/403, from a CONNECT failure). */
      if (errorStatus !== 0 && !resolved) {
        if (errorStatus > 0) {
          reject(new TypeError('fetch failed: proxy error HTTP ' + errorStatus));
        } else if (errorStatus === -6) {
          /* QZ_ERR_INVALID_ARG: usually an invalid/unsupported proxy URL (including https:// proxies) */
          reject(new TypeError('fetch failed: invalid proxy URL'));
        } else {
          /* errorMsg is the specific reason from the C layer ("TLS certificate verification
           * failed" / "DNS resolution failed" / mbedtls_strerror text...).
           * Reporting only errorStatus would squash completely different failures into the same -5, undiagnosable. */
          reject(new TypeError('fetch failed: network error ' + errorStatus +
            (errorMsg ? ' (' + errorMsg + ')' : '')));
        }
        return;
      }

      if (streamController) {
        if (errorStatus !== 0) {
          streamController.error(new TypeError('fetch failed with status: ' + errorStatus));
        } else {
          streamController.close();
        }
      }
    }

    // Call PAL streaming HTTP once the request body is ready. On SW fallback the
    // same serialized body bytes re-enter the network path (a streaming body is consumed and cannot be re-read).
    whenBodyReady(function startNetwork(bytes) {
      if (aborted) return;
      if (swDispatch(bytes, startNetwork)) return;
      /* Return value = op id of the underlying transport (C layer uv_io_http_request_stream). 0 =
       * synchronous failure (op not created). Signal abort / body cancel use it to locate and close the connection precisely. */
      opId = pal.httpRequestStream(request.url, request.method, headersJson, bytes, onHeaders, onData, onEnd) || 0;
    });
  }


  // ================================================================
  // Register on globalThis
  // ================================================================

  globalThis.Headers = Headers;
  globalThis.Request = Request;
  globalThis.Response = Response;
  globalThis.fetch = fetch;
}
