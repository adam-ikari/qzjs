/**
 * qzjs polyfill: URL and URLSearchParams
 *
 * WHATWG URL Standard implementation.
 * Pure JS - no PAL primitives needed.
 *
 * This is a simplified implementation covering the most common use cases.
 * For full spec compliance, consider using a library like whatwg-url.
 */

export function setupURL() {
/* A port equal to the scheme's default is not serialized (http://h:80 -> http://h). */
const SPECIAL_SCHEMES = { http: 1, https: 1, ws: 1, wss: 1, ftp: 1 };
const DEFAULT_PORTS = { http: '80', https: '443', ws: '80', wss: '443', ftp: '21' };
function stripDefaultPort(scheme, port) {
    return DEFAULT_PORTS[scheme] === port ? '' : port;
}
  /* UTF-8 bytes of one code point (percent-encoding works on bytes). */
  function utf8Bytes(cp) {
    if (cp < 0x80) return [cp];
    if (cp < 0x800) return [0xc0 | (cp >> 6), 0x80 | (cp & 0x3f)];
    if (cp < 0x10000) return [0xe0 | (cp >> 12), 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f)];
    return [0xf0 | (cp >> 18), 0x80 | ((cp >> 12) & 0x3f), 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f)];
  }
  /* WHATWG percent-encode: C0 controls and everything above U+007E plus the
   * component's extra set. '%' is never in a set, so existing escapes survive. */
  function percentEncode(str, extra) {
    let out = '';
    for (let i = 0; i < str.length; i++) {
      const cp = str.codePointAt(i);
      if (cp > 0xffff) i++;   /* consume the surrogate pair */
      const ch = String.fromCodePoint(cp);
      if (cp < 0x20 || cp > 0x7e || (extra && extra.indexOf(ch) >= 0)) {
        const bytes = utf8Bytes(cp);
        for (const b of bytes) out += '%' + ((b < 16 ? '0' : '') + b.toString(16).toUpperCase());
      } else {
        out += ch;
      }
    }
    return out;
  }
  /* The path and userinfo use the path set; the query adds ' for special URLs;
   * the fragment only encodes the C0 set plus space " < > `. */
  const PATH_SET = ' "<>`{}?';
  const QUERY_SET = ' "#<>';
  const FRAGMENT_SET = ' "<>`';
  const USERINFO_SET = PATH_SET + '/:;=@[\\]^|';

  /**
   * URLSearchParams class
   *
   * Utility for working with query strings.
   */
  class URLSearchParams {
    constructor(init) {
      this._params = [];
      this._url = null;  /* parent URL object for sync-back */

      if (init === undefined || init === null) {
        // Empty
      } else if (typeof init === 'string') {
        // Parse from string
        this._parse(init);
      } else if (init instanceof URLSearchParams) {
        // Copy from another URLSearchParams
        this._params = init._params.slice();
      } else if (typeof init === 'object') {
        // From object or sequence
        if (Symbol.iterator in init) {
          // Sequence of [key, value] pairs
          for (const pair of init) {
            if (Array.isArray(pair) && pair.length >= 1) {
              /* Single-element pair [name] -> value '' (WHATWG) */
              this._params.push([String(pair[0]), pair.length >= 2 ? String(pair[1]) : '']);
            }
          }
        } else {
          // Object with key-value pairs
          for (const key of Object.keys(init)) {
            this._params.push([key, String(init[key])]);
          }
        }
      }
    }

    _parse(str) {
      // Remove leading '?' if present
      if (str[0] === '?') {
        str = str.slice(1);
      }

      if (!str) return;

      const pairs = str.split('&');
      for (const pair of pairs) {
        if (!pair) continue;

        const eqIdx = pair.indexOf('=');
        if (eqIdx < 0) {
          // No value
          this._params.push([this._decode(pair), '']);
        } else {
          this._params.push([
            this._decode(pair.slice(0, eqIdx)),
            this._decode(pair.slice(eqIdx + 1))
          ]);
        }
      }
    }

    _decode(str) {
      // Decode percent-encoded string
      try {
        return decodeURIComponent(str.replace(/\+/g, ' '));
      } catch (e) {
        return str;
      }
    }

    _encode(str) {
      // Encode string for URL
      return encodeURIComponent(str)
        .replace(/%20/g, '+')
        .replace(/[!'()*]/g, function(c) {
          return '%' + c.charCodeAt(0).toString(16).toUpperCase();
        });
    }

    _sync() {
      if (this._url) {
        this._url._search = this.toString();
      }
    }

    append(name, value) {
      this._params.push([String(name), String(value)]);
      this._sync();
    }

    delete(name) {
      name = String(name);
      this._params = this._params.filter(function(p) {
        return p[0] !== name;
      });
      this._sync();
    }

    get(name) {
      name = String(name);
      for (const p of this._params) {
        if (p[0] === name) return p[1];
      }
      return null;
    }

    getAll(name) {
      name = String(name);
      const result = [];
      for (const p of this._params) {
        if (p[0] === name) result.push(p[1]);
      }
      return result;
    }

    has(name) {
      name = String(name);
      for (const p of this._params) {
        if (p[0] === name) return true;
      }
      return false;
    }

    set(name, value) {
      name = String(name);
      value = String(value);

      let found = false;
      const result = [];

      for (const p of this._params) {
        if (p[0] === name) {
          if (!found) {
            result.push([name, value]);
            found = true;
          }
          // Skip duplicates
        } else {
          result.push(p);
        }
      }

      if (!found) {
        result.push([name, value]);
      }

      this._params = result;
      this._sync();
    }

    sort() {
      this._params.sort(function(a, b) {
        return a[0].localeCompare(b[0]);
      });
      this._sync();
    }

    toString() {
      const parts = [];
      for (const p of this._params) {
        parts.push(this._encode(p[0]) + '=' + this._encode(p[1]));
      }
      return parts.join('&');
    }

    forEach(callback, thisArg) {
      for (const p of this._params) {
        callback.call(thisArg, p[1], p[0], this);
      }
    }

    entries() {
      return this._params[Symbol.iterator]();
    }

    keys() {
      const params = this._params;
      let i = 0;
      return {
        next: function() {
          if (i < params.length) {
            return { value: params[i++][0], done: false };
          }
          return { done: true };
        },
        [Symbol.iterator]: function() { return this; }
      };
    }

    values() {
      const params = this._params;
      let i = 0;
      return {
        next: function() {
          if (i < params.length) {
            return { value: params[i++][1], done: false };
          }
          return { done: true };
        },
        [Symbol.iterator]: function() { return this; }
      };
    }

    [Symbol.iterator]() {
      return this.entries();
    }
  }

  /**
   * URL class
   *
   * WHATWG URL implementation.
   */
  class URL {
    constructor(url, base) {
      // Parse base if provided
      let baseUrl = null;
      if (base) {
        baseUrl = base instanceof URL ? base : new URL(base);
      }

      // Parse the URL
      this._parse(url, baseUrl);
    }

    _parse(url, baseUrl) {
      /* WebIDL: constructor/`href=` arguments are converted to USVString before
       * parsing. In browsers `new URL(window.location)` goes through
       * location.toString() -> href; numbers and objects with toString behave the
       * same. We used to throw "URL must be a string" for non-strings, which broke
       * sphinx_highlight.js on docs.python.org entirely (observed as a warning). */
      url = String(url).trim();

      // Regex for URL parsing
      // protocol://[user:pass@]host[:port]/path[?query][#hash]
      const URL_REGEX = /^(?:([a-z][a-z0-9+.-]*):)?(?:\/\/(?:([^:@]*)(?::([^@]*))?@)?(\[[^\]]*\]|[^:/?#]*)(?::(\d+))?)?(\/?[^?#]*)?(?:\?([^#]*))?(?:#(.*))?$/i;

      let match = url.match(URL_REGEX);

      if (!match) {
        throw new TypeError('Invalid URL: ' + url);
      }

      let [, protocol, username, password, host, port, path, query, hash] = match;

      // If no protocol and no base, it's a relative URL without base
      if (!protocol && !baseUrl) {
        throw new TypeError('Relative URL without base: ' + url);
      }
      /* WHATWG "special authority ignoring": for a special scheme without '//',
       * the first path segment is the host ('http:foo' -> 'http://foo/',
       * 'http:/foo' -> 'http://foo/'). Non-special schemes (mailto:/data: etc.)
       * are left as-is. */
      const protoName = protocol ? protocol.toLowerCase() : '';
      if (protoName && SPECIAL_SCHEMES[protoName] && !host && path) {
        let rest = path;
        if (rest[0] === '/') rest = rest.slice(1);
        const sl = rest.indexOf('/');
        if (sl < 0) { host = rest; path = '/'; }
        else { host = rest.slice(0, sl); path = rest.slice(sl); }
      }
      /* A special scheme (except file) must have a non-empty host; empty host throws TypeError */
      if (protoName && SPECIAL_SCHEMES[protoName] && !host && protoName !== 'file') {
        throw new TypeError('Invalid URL: ' + url);
      }

      // If no protocol, inherit from base
      if (!protocol && baseUrl) {
        protocol = baseUrl._protocol;

        if (!host) {
          // Relative path
          host = baseUrl._host;
          port = baseUrl._port;
          username = baseUrl._username;
          password = baseUrl._password;

          if (path && path[0] !== '/') {
            // Relative path - resolve against base
            const basePath = baseUrl._pathname || '/';
            const baseDir = basePath.substring(0, basePath.lastIndexOf('/') + 1);
            path = this._resolvePath(baseDir + path);
          } else if (!path) {
            path = baseUrl._pathname;
          }
        }
      }

      // Store parsed components
      this._protocol = (protocol || '').toLowerCase();
      this._username = percentEncode(username || '', USERINFO_SET);
      this._password = percentEncode(password || '', USERINFO_SET);
      /* host is lowercased uniformly (including IPv6 hex); port validated 0-65535 */
      const hostName = host ? String(host).toLowerCase() : '';
      let portStr = port || '';
      if (portStr !== '') {
        const portNum = Number(portStr);
        if (!Number.isInteger(portNum) || portNum < 0 || portNum > 65535) {
          portStr = '';   /* Out of range -> ignore (validation error) */
        }
      }
      this._host = hostName;
      this._port = stripDefaultPort(this._protocol, portStr);
      this._pathname = percentEncode(path || '/', PATH_SET);
      this._search = percentEncode(query || '', QUERY_SET + ((SPECIAL_SCHEMES[protoName] || protoName === 'file') ? "'" : ''));
      this._hash = percentEncode(hash || '', FRAGMENT_SET);

      // Create searchParams with back-link
      this._searchParams = new URLSearchParams(this._search);
      this._searchParams._url = this;
    }

    _resolvePath(path) {
      // Normalize path (resolve . and ..)
      const parts = path.split('/');
      const result = [];

      for (const part of parts) {
        if (part === '..') {
          if (result.length > 0 && result[result.length - 1] !== '..') {
            result.pop();
          }
        } else if (part !== '.' && part !== '') {
          result.push(part);
        }
      }

      let resolved = result.join('/');
      if (path[0] === '/') resolved = '/' + resolved;
      if (path[path.length - 1] === '/' && resolved[resolved.length - 1] !== '/') {
        resolved += '/';
      }

      return resolved || '/';
    }

    // Getters
    get href() {
      return this.toString();
    }

    get origin() {
      // Opaque origins (file:, data:, no authority) serialize as "null".
      if (this._protocol === 'file' || !this._host) return 'null';
      // _protocol stores the bare scheme ("http"); origin needs "http://".
      return this._protocol + '://' + this._host + (this._port ? ':' + this._port : '');
    }

    get protocol() { return this._protocol + ':'; }
    get username() { return this._username; }
    get password() { return this._password; }
    get host() {
      return this._host + (this._port ? ':' + this._port : '');
    }
    get hostname() { return this._host; }
    get port() { return this._port; }
    get pathname() { return this._pathname; }
    get search() { return this._search ? '?' + this._search : ''; }
    get searchParams() { return this._searchParams; }
    get hash() { return this._hash ? '#' + this._hash : ''; }

    // Setters
    set protocol(v) {
      v = String(v).toLowerCase();
      if (v.endsWith(':')) v = v.slice(0, -1);
      this._protocol = v;
      // The spec drops a port that became the new scheme's default.
      this._port = stripDefaultPort(v, this._port);
    }

    set username(v) {
      this._username = String(v);
    }

    set password(v) {
      this._password = String(v);
    }

    set host(v) {
      v = String(v);
      let hostPart = v, portPart = '';
      if (v[0] === '[') {
        /* Bracketed IPv6 form: [::1] or [::1]:8080 */
        const close = v.indexOf(']');
        if (close >= 0) {
          hostPart = v.slice(0, close + 1);
          const after = v.slice(close + 1);
          if (after[0] === ':') portPart = after.slice(1);
        }
      } else {
        const colonIdx = v.lastIndexOf(':');
        if (colonIdx >= 0) {
          hostPart = v.slice(0, colonIdx);
          portPart = v.slice(colonIdx + 1);
        }
      }
      if (portPart !== '') {
        const pn = Number(portPart);
        if (!Number.isInteger(pn) || pn < 0 || pn > 65535) return;   /* Invalid -> no-op */
      }
      this._host = hostPart.toLowerCase();
      this._port = stripDefaultPort(this._protocol, portPart === '' ? '' : String(Number(portPart)));
    }

    set hostname(v) {
      this._host = String(v).toLowerCase();
    }

    set port(v) {
      v = String(v);
      if (v === '') { this._port = ''; return; }
      const pn = Number(v);
      if (Number.isInteger(pn) && pn >= 0 && pn <= 65535) {
        this._port = stripDefaultPort(this._protocol, String(pn));
      }
      /* Invalid port: no-op (per spec) */
    }

    set pathname(v) {
      v = String(v);
      this._pathname = percentEncode(v[0] === '/' ? v : '/' + v, PATH_SET);
    }

    set search(v) {
      v = String(v);
      const q = v[0] === '?' ? v.slice(1) : v;
      // Same encoding as the parser (special schemes also encode "'").
      this._search = percentEncode(q, QUERY_SET + ((SPECIAL_SCHEMES[this._protocol] || this._protocol === 'file') ? "'" : ''));
      /* Update existing searchParams in-place (keeps the back-link) */
      if (this._searchParams) {
        this._searchParams._params = [];
        this._searchParams._parse(this._search);
      }
    }

    set hash(v) {
      v = String(v);
      this._hash = percentEncode(v[0] === '#' ? v.slice(1) : v, FRAGMENT_SET);
    }

    set href(v) {
      this._parse(v, null);
    }

    toString() {
      let result = this._protocol + ':';

      /* Special schemes always serialize the authority, even with an empty host:
       * file URLs are file:///path, and Node's url.pathToFileURL relies on it. */
      if (this._host || this._protocol === 'file') {
        result += '//';
        if (this._username) {
          result += this._username;
          if (this._password) {
            result += ':' + this._password;
          }
          result += '@';
        }
        result += this._host;
        if (this._port) {
          result += ':' + this._port;
        }
      }

      result += this._pathname;

      if (this._search) {
        result += '?' + this._search;
      }

      if (this._hash) {
        result += '#' + this._hash;
      }

      return result;
    }

    toJSON() {
      return this.toString();
    }

    // Static method to check if a string is a valid URL
    static canParse(url, base) {
      try {
        new URL(url, base);
        return true;
      } catch (e) {
        return false;
      }
    }
  }

  // Register on globalThis
  globalThis.URL = URL;
  globalThis.URLSearchParams = URLSearchParams;
}
