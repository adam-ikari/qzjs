/**
 * qzjs polyfill: structuredClone (enhanced)
 *
 * Deep clone is delegated to @ungap/structured-clone (the StructuredSerialize/
 * Deserialize algorithm), while qzjs extension semantics keep hand-written branches:
 *   - MessagePort: transfer only (when in the list → internal.__qz_port_from_ref__ rebuilds
 *     the entangled port)
 *   - ArrayBuffer: transfer → detach immediately; not transferred → copy contents
 *   - DataView: keeps byteOffset/byteLength (@ungap delegation loses both)
 *   - Blob / File: qzjs custom types (@ungap is unaware of them)
 *   - DOMException: qzjs constructor signature is (message, name), mismatched with
 *     @ungap's ERROR branch (name, message) parameter order
 *   - function / symbol → DataCloneError (@ungap throws TypeError)
 *   - objects with a custom prototype → DataCloneError (@ungap degrades them to
 *     plain objects)
 *
 * Pure-data subtrees (Object/Array/Map/Set/Date/RegExp/Error/TypedArray/ArrayBuffer/
 * primitives) are delegated wholesale to @ungap -- its reference table keeps cyclic
 * and shared references consistent.
 * Consistency contract: delegation happens on whole subtrees, and the outer seen
 * only records the subtree-root mapping; sharing/cycles inside a subtree are kept by
 * @ungap's reference table, sharing across delegated subtrees by the outer seen.
 *
 * Byte serialization (internal.__qz_serialize__ / internal.__qz_deserialize__) is the private ABI
 * shared by cross-thread worker transport and suspend/resume, kept as-is and out of
 * the replacement scope.
 */

import { internal } from './internal.js';
import { serialize, deserialize } from '@ungap/structured-clone';

export function setupStructuredClone() {

  /**
   * structuredClone(value, options)
   *
   * Clones a value using the structured clone algorithm.
   * Handles circular references and special JS types.
   */
  globalThis.structuredClone = function structuredClone(value, options) {
    /* transfer list validation (v1 supports ArrayBuffer / MessagePort only) */
    var transferSet = null;
    if (options && options.transfer !== undefined && options.transfer !== null) {
      if (!Array.isArray(options.transfer))
        throw new DOMException('transfer must be a sequence', 'DataCloneError');
      transferSet = new Set();
      for (var i = 0; i < options.transfer.length; i++) {
        var t = options.transfer[i];
        if (transferSet.has(t))
          throw new DOMException('duplicate transferable', 'DataCloneError');
        /* transferable: ArrayBuffer, or MessagePort (the only two in v1) */
        var isPort = typeof globalThis.MessagePort === 'function' &&
                     t instanceof globalThis.MessagePort;
        if (!(t instanceof ArrayBuffer) && !isPort)
          throw new DOMException('object is not transferable', 'DataCloneError');
        if (t instanceof ArrayBuffer && t.detached)
          throw new DOMException('ArrayBuffer has already been detached', 'DataCloneError');
        transferSet.add(t);
      }
    }
    /* Attach transferSet to a private field that travels along with clone
     * recursion (without modifying the user's object) */
    if (options && typeof options === 'object') {
      options = { transfer: options.transfer, _qzTransfer: transferSet };
    } else {
      options = { _qzTransfer: transferSet };
    }
    var seen = new Map();
    var result = clone(value, seen, options);
    /* Transferables not referenced by the message must be detached too
     * (ArrayBuffer: transfer(); MessagePort: mark detached -- same-thread
     * transfer returns the original reference and only signals it is unusable) */
    if (transferSet) {
      transferSet.forEach(function (t) {
        if (t instanceof ArrayBuffer) {
          if (!t.detached) t.transfer();
        } else if (typeof t._detached === 'boolean') {
          t._detached = true;
        }
      });
    }
    return result;
  };

  /* ================================================================
   * Deep clone: delegate to @ungap/structured-clone
   *
   * Delegation test: subtree contains no qzjs extension (see the list at the file top) → delegate the whole tree to @ungap.
   * Contains an extension → recurse key by key (containers: Object/Array/Map/Set).
   * ================================================================ */

  /* Whether the subtree contains a qzjs extension (cannot be delegated wholesale to @ungap) */
  function containsExtended(value, scan) {
    if (value === null) return false;
    var type = typeof value;
    if (type === 'function' || type === 'symbol') return true;
    if (type !== 'object') return false;
    if (scan.has(value)) return false;
    scan.add(value);
    if (typeof globalThis.MessagePort === 'function' && value instanceof globalThis.MessagePort) return true;
    if (typeof Blob !== 'undefined' && value instanceof Blob) return true;
    if (typeof File !== 'undefined' && value instanceof File) return true;
    if (typeof DOMException === 'function' && value instanceof DOMException) return true;
    if (value instanceof DataView) return true;
    if (value instanceof Date || value instanceof RegExp || value instanceof Error) return false;
    if (value instanceof ArrayBuffer || ArrayBuffer.isView(value)) return false;
    var proto = Object.getPrototypeOf(value);
    if (proto !== Object.prototype && proto !== null &&
        !(value instanceof Map) && !(value instanceof Set) && !Array.isArray(value)) return true;
    if (value instanceof Map) {
      var ext = false;
      value.forEach(function (v, k) {
        if (!ext) ext = containsExtended(k, scan) || containsExtended(v, scan);
      });
      return ext;
    }
    if (value instanceof Set) {
      var ext2 = false;
      value.forEach(function (v) {
        if (!ext2) ext2 = containsExtended(v, scan);
      });
      return ext2;
    }
    var keys = Object.keys(value);
    for (var i = 0; i < keys.length; i++) {
      if (containsExtended(value[keys[i]], scan)) return true;
    }
    return false;
  }

  function clone(value, seen, options) {
    // Primitives: return as-is (handles null, undefined, boolean, number, string, bigint, symbol)
    if (value === null || value === undefined) return value;
    var type = typeof value;
    if (type === 'boolean' || type === 'number' || type === 'string' || type === 'bigint') {
      return value;
    }
    if (type === 'symbol') {
      throw new DOMException('Symbols cannot be cloned', 'DataCloneError');
    }

    // Check for circular reference
    if (typeof value === 'object' || typeof value === 'function') {
      if (seen.has(value)) {
        return seen.get(value);
      }
    }

    // Handle functions — cannot be cloned
    if (typeof value === 'function') {
      throw new DOMException('Functions cannot be cloned', 'DataCloneError');
    }

    // MessagePort: transferable only (via the transfer list), never cloned.
    if (typeof globalThis.MessagePort === 'function' &&
        value instanceof globalThis.MessagePort) {
      var ts = options && options._qzTransfer;
      if (ts && ts.has(value)) {
        ts.delete(value);
        /* Transfer: the original port is detached; return a new usable proxy
         * (entangled with the original peer on the same thread). Reuses
         * message-channel's internal.__qz_port_from_ref__. */
        if (internal.__qz_port_from_ref__) {
          var peer = value._entangledPort;
          value._detached = true;
          var pr = internal.__qz_port_from_ref__(
            { id: value._id, peerId: value._peerId, owner: value._owner,
              peerThread: 'local' });
          if (peer && pr) pr._entangledPort = peer;
          seen.set(value, pr);
          return pr;
        }
        seen.set(value, value);
        return value;
      }
      throw new DOMException('MessagePort cannot be cloned (use transfer)', 'DataCloneError');
    }

    // ArrayBuffer: transfer → move the contents into a new buffer, original detached; otherwise copy
    if (value instanceof ArrayBuffer) {
      var ts2 = options && options._qzTransfer;
      var result;
      if (ts2 && ts2.has(value)) {
        ts2.delete(value);
        result = value.transfer();
      } else {
        result = value.slice(0);
      }
      seen.set(value, result);
      return result;
    }

    // DataView: keep byteOffset / byteLength (@ungap delegation loses them)
    if (value instanceof DataView) {
      var buf = clone(value.buffer, seen, options);
      return new DataView(buf, value.byteOffset, value.byteLength);
    }

    // Blob / File: qzjs custom types @ungap is unaware of
    if (typeof Blob !== 'undefined' && value instanceof Blob) {
      if (typeof File !== 'undefined' && value instanceof File) {
        return new File([value], value.name, { type: value.type, lastModified: value.lastModified });
      }
      return new Blob([value], { type: value.type });
    }

    // DOMException: (message, name) construction order, mismatched with @ungap's ERROR branch (name, message)
    if (typeof DOMException === 'function' && value instanceof DOMException) {
      return new DOMException(value.message, value.name);
    }

    // Custom class instances / non-plain-prototype objects: not supported by structured clone → DataCloneError
    var proto = Object.getPrototypeOf(value);
    if (proto !== Object.prototype && proto !== null &&
        !(value instanceof Date) && !(value instanceof RegExp) &&
        !(value instanceof Map) && !(value instanceof Set) &&
        !(value instanceof Error) &&
        !(value instanceof ArrayBuffer) && !(ArrayBuffer.isView(value))) {
      throw new DOMException('Object with custom prototype cannot be cloned', 'DataCloneError');
    }

    // Pure-data subtree → delegate wholesale to @ungap (cycles/shared refs kept by the library's reference table)
    if (!containsExtended(value, new Set())) {
      var delegated = deserialize(serialize(value));
      seen.set(value, delegated);
      return delegated;
    }

    // Subtree contains an extension → recurse key by key
    if (Array.isArray(value)) {
      var arr = [];
      seen.set(value, arr);
      for (var i = 0; i < value.length; i++) {
        arr[i] = clone(value[i], seen, options);
      }
      return arr;
    }
    if (value instanceof Map) {
      var map = new Map();
      seen.set(value, map);
      value.forEach(function (v, k) {
        map.set(clone(k, seen, options), clone(v, seen, options));
      });
      return map;
    }
    if (value instanceof Set) {
      var set = new Set();
      seen.set(value, set);
      value.forEach(function (v) {
        set.add(clone(v, seen, options));
      });
      return set;
    }
    var obj = {};
    seen.set(value, obj);
    var keys = Object.keys(value);
    for (var j = 0; j < keys.length; j++) {
      /* F4 security audit: the '__proto__' key must land as an own data property, never trigger the prototype setter */
      Object.defineProperty(obj, keys[j], { value: clone(value[keys[j]], seen, options),
        writable: true, enumerable: true, configurable: true });
    }
    return obj;
  }

  /* ================================================================
   * Byte serialization (shared by worker cross-thread transport / suspend-resume)
   *
   * serializeToBytes(value) -> ArrayBuffer, deserializeFromBytes(buf) -> value.
   * Custom tag stream (LE byte order), supports cyclic references and TypedArray/ArrayBuffer/Blob etc.;
   * function/symbol → DataCloneError. v1 has no transferables.
   * Exposed as internal.__qz_serialize__ / internal.__qz_deserialize__.
   * ================================================================ */

  var TA_CTORS = [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array,
                  Int32Array, Uint32Array, Float32Array, Float64Array];
  if (typeof BigInt64Array !== 'undefined') TA_CTORS.push(BigInt64Array, BigUint64Array);

  function utf8Encode(s) {
    var out = [];
    for (var i = 0; i < s.length; i++) {
      var c = s.charCodeAt(i);
      if (c < 0x80) {
        out.push(c);
      } else if (c < 0x800) {
        out.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
      } else if (c < 0xd800 || c >= 0xe000) {
        out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
      } else {
        var c2 = s.charCodeAt(++i);
        var cp = 0x10000 + ((c & 0x3ff) << 10) + (c2 & 0x3ff);
        out.push(0xf0 | (cp >> 18), 0x80 | ((cp >> 12) & 0x3f),
                 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f));
      }
    }
    return out;
  }

  function utf8Decode(u8, start, len) {
    var R = 0xFFFD;   /* U+FFFD REPLACEMENT CHARACTER */
    var out = '';
    var i = start, end = start + len;
    while (i < end) {
      var b = u8[i];
      var cp, n;
      if (b < 0x80) { cp = b; n = 1; }
      else if (b >= 0xc2 && b <= 0xdf) { cp = b & 0x1f; n = 2; }
      else if (b >= 0xe0 && b <= 0xef) { cp = b & 0x0f; n = 3; }
      else if (b >= 0xf0 && b <= 0xf4) { cp = b & 0x07; n = 4; }
      else { out += String.fromCharCode(R); i += 1; continue; }
      /* Validate continuation bytes (0x80-0xBF) without running past the end */
      var ok = (i + n <= end);
      for (var j = 1; ok && j < n; j++) {
        var cb = u8[i + j];
        if (cb < 0x80 || cb > 0xbf) ok = false;
        else cp = (cp << 6) | (cb & 0x3f);
      }
      /* Overlong encoding / surrogate-range code point / out-of-range code point → U+FFFD */
      if (ok && n === 3 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) ok = false;
      if (ok && n === 4 && (cp < 0x10000 || cp > 0x10ffff)) ok = false;
      if (!ok) {
        out += String.fromCharCode(R);
        i += 1;
        continue;
      }
      if (cp < 0x10000) {
        out += String.fromCharCode(cp);
      } else {
        var u = cp - 0x10000;
        out += String.fromCharCode(0xd800 + (u >> 10)) + String.fromCharCode(0xdc00 + (u & 0x3ff));
      }
      i += n;
    }
    return out;
  }

  function ByteWriter() {
    var bytes = [];
    return {
      u8: function (b) { bytes.push(b & 0xff); },
      u32: function (v) {
        bytes.push(v & 0xff, (v >>> 8) & 0xff, (v >>> 16) & 0xff, (v >>> 24) & 0xff);
      },
      f64: function (v) {
        var ab = new ArrayBuffer(8), f = new Float64Array(ab), u = new Uint8Array(ab);
        f[0] = v;
        for (var i = 0; i < 8; i++) bytes.push(u[i]);
      },
      raw: function (u8) {
        for (var i = 0; i < u8.length; i++) bytes.push(u8[i]);
      },
      done: function () { return new Uint8Array(bytes).buffer; },
    };
  }


  /* Byte encoding of the §8.2 path chain and endpoint label (for MessagePort refs).
   * The old owner format is u32, the new one is u8 length + u16 element chain; the
   * old peerThread format is a string, the new one is a u8 tag (0='local' 1=path
   * 2='parent'). Encoder and decoder evolve together in this repo (both ends of a
   * cross-process link run the same polyfill version). */
  function writePath(bytes, p) {
    p = (p === undefined || p === null) ? [] : (Array.isArray(p) ? p : [p | 0]);
    bytes.u8(p.length & 0xff);
    for (var i = 0; i < p.length; i++) {
      bytes.u8(p[i] & 0xff); bytes.u8((p[i] >> 8) & 0xff);
    }
  }
  function readPath(r) {
    var n = r.u8(), a = [];
    for (var i = 0; i < n; i++) a.push(r.u8() | (r.u8() << 8));
    return a;
  }
  function writePeerThread(bytes, pt) {
    if (pt === 'local' || pt === undefined || pt === null) { bytes.u8(0); return; }
    if (pt === 'parent') { bytes.u8(2); return; }
    bytes.u8(1); writePath(bytes, pt);
  }
  function readPeerThread(r) {
    var tag = r.u8();
    if (tag === 0) return 'local';
    if (tag === 2) return 'parent';
    return readPath(r);
  }
  function encodeString(bytes, s) {
    var u = utf8Encode(String(s));
    bytes.u32(u.length);
    for (var i = 0; i < u.length; i++) bytes.u8(u[i]);
  }

  function serializeToBytes(value, transfer) {
    /* transfer list validation: v1 supports ArrayBuffer only; duplicate/non-transferable → DataCloneError */
    var transferSet = null;
    if (transfer !== undefined && transfer !== null) {
      if (!Array.isArray(transfer))
        throw new DOMException('transfer must be a sequence', 'DataCloneError');
      transferSet = new Set();
      for (var i = 0; i < transfer.length; i++) {
        var t = transfer[i];
        if (transferSet.has(t))
          throw new DOMException('duplicate transferable', 'DataCloneError');
        var isPort = typeof globalThis.MessagePort === 'function' &&
                     t instanceof globalThis.MessagePort;
        if (!(t instanceof ArrayBuffer) && !isPort)
          throw new DOMException('object is not transferable', 'DataCloneError');
        if (t instanceof ArrayBuffer && t.detached)
          throw new DOMException('ArrayBuffer has already been detached', 'DataCloneError');
        transferSet.add(t);
      }
    }
    var refs = new Map();     /* object -> index (assigned on first occurrence) */
    var next = 0;
    var bytes = ByteWriter();

    function w(v) {
      if (v === null) { bytes.u8(0x01); return; }
      if (v === undefined) { bytes.u8(0x02); return; }
      var t = typeof v;
      if (t === 'boolean') { bytes.u8(v ? 0x03 : 0x04); return; }
      if (t === 'number') {
        if (Number.isInteger(v) && !Object.is(v, -0) &&
            v >= -2147483648 && v <= 2147483647) {
          bytes.u8(0x05); bytes.u32(v >>> 0);
        } else {
          bytes.u8(0x06); bytes.f64(v);
        }
        return;
      }
      if (t === 'string') { bytes.u8(0x07); encodeString(bytes, v); return; }
      if (t === 'bigint') { bytes.u8(0x1F); encodeString(bytes, v.toString()); return; }
      if (t === 'symbol') throw new DOMException('Symbols cannot be cloned', 'DataCloneError');
      if (t === 'function') throw new DOMException('Functions cannot be cloned', 'DataCloneError');

      if (refs.has(v)) { bytes.u8(0x1E); bytes.u32(refs.get(v)); return; }

      if (v instanceof Date) { refs.set(v, next++); bytes.u8(0x08); bytes.f64(v.getTime()); return; }
      if (v instanceof RegExp) {
        refs.set(v, next++); bytes.u8(0x09);
        encodeString(bytes, v.source); encodeString(bytes, v.flags);
        return;
      }
      if (v instanceof Error) {
        refs.set(v, next++); bytes.u8(0x0A);
        encodeString(bytes, v.name || 'Error'); encodeString(bytes, v.message || '');
        return;
      }
      if (typeof File !== 'undefined' && v instanceof File) {
        refs.set(v, next++); bytes.u8(0x1B);
        encodeString(bytes, v.name); encodeString(bytes, v.type || '');
        bytes.f64(v.lastModified);
        var fbytes = (typeof v._getBytes === 'function') ? v._getBytes() : null;
        if (!fbytes) throw new DOMException('File cannot be cloned', 'DataCloneError');
        bytes.u32(fbytes.length); bytes.raw(fbytes);
        return;
      }
      if (typeof Blob !== 'undefined' && v instanceof Blob) {
        refs.set(v, next++); bytes.u8(0x1A);
        encodeString(bytes, v.type || '');
        var bbytes = (typeof v._getBytes === 'function') ? v._getBytes() : null;
        if (!bbytes) throw new DOMException('Blob cannot be cloned', 'DataCloneError');
        bytes.u32(bbytes.length); bytes.raw(bbytes);
        return;
      }
      if (v instanceof Map) {
        refs.set(v, next++); bytes.u8(0x0B);
        bytes.u32(v.size);
        v.forEach(function (val, key) { w(key); w(val); });
        return;
      }
      if (v instanceof Set) {
        refs.set(v, next++); bytes.u8(0x0C);
        bytes.u32(v.size);
        v.forEach(function (val) { w(val); });
        return;
      }
      /* MessagePort: in the transfer list → encode as __qz_port_ref; otherwise not cloneable */
      if (typeof globalThis.MessagePort === 'function' &&
          v instanceof globalThis.MessagePort) {
        if (!transferSet || !transferSet.has(v))
          throw new DOMException('MessagePort cannot be cloned (use transfer)', 'DataCloneError');
        transferSet.delete(v);
        v._detached = true;
        refs.set(v, next++); bytes.u8(0x20);
        bytes.u32(v._id || 0);
        bytes.u32(v._peerId || 0);
        writePath(bytes, v._owner);          /* §8.2: (owner path,id) disambiguates identity */
        writePeerThread(bytes, v._peerThread);
        return;
      }
      if (v instanceof ArrayBuffer) {
        refs.set(v, next++); bytes.u8(0x0D);
        var au8 = new Uint8Array(v);
        bytes.u32(au8.length); bytes.raw(au8);
        if (transferSet && transferSet.has(v)) {
          transferSet.delete(v);
          v.transfer();   /* detach the original buffer (the returned new buffer is discarded) */
        }
        return;
      }
      if (v instanceof DataView) {
        refs.set(v, next++); bytes.u8(0x0E);
        w(v.buffer);                        /* nested write (takes a new ref index) */
        bytes.u32(v.byteOffset); bytes.u32(v.byteLength);
        return;
      }
      for (var i = 0; i < TA_CTORS.length; i++) {
        if (v instanceof TA_CTORS[i]) {
          refs.set(v, next++); bytes.u8(0x0F + i);
          var tu8 = new Uint8Array(v.buffer, v.byteOffset, v.byteLength);
          bytes.u32(tu8.length); bytes.raw(tu8);
          return;
        }
      }
      if (Array.isArray(v)) {
        refs.set(v, next++); bytes.u8(0x1C);
        bytes.u32(v.length);
        for (var i = 0; i < v.length; i++) w(v[i]);
        return;
      }
      /* Only plain objects (prototype Object.prototype/null) are cloneable;
       * custom class instances throw DataCloneError (structured clone semantics). */
      var vproto = Object.getPrototypeOf(v);
      if (vproto !== Object.prototype && vproto !== null) {
        throw new DOMException('Object with custom prototype cannot be cloned', 'DataCloneError');
      }
      refs.set(v, next++); bytes.u8(0x1D);
      var keys;
      try { keys = Object.keys(v); } catch (e) { keys = []; }
      bytes.u32(keys.length);
      for (var i = 0; i < keys.length; i++) { encodeString(bytes, keys[i]); w(v[keys[i]]); }
    }

    w(value);
    /* After serialization, detach transferables not referenced by the message */
    if (transferSet) {
      transferSet.forEach(function (ab) {
        if (!ab.detached) ab.transfer();
      });
    }
    return bytes.done();
  }

  function ByteReader(u8) {
    var i = 0;
    return {
      u8: function () { return u8[i++]; },
      u32: function () {
        var v = u8[i] | (u8[i + 1] << 8) | (u8[i + 2] << 16) | (u8[i + 3] << 24);
        i += 4;
        return v >>> 0;
      },
      f64: function () {
        var ab = new ArrayBuffer(8), f = new Float64Array(ab), u = new Uint8Array(ab);
        for (var j = 0; j < 8; j++) u[j] = u8[i + j];
        i += 8;
        return f[0];
      },
      /* F4 security audit: lengths come from an untrusted byte stream, so the
       * remaining bytes must be checked first -- otherwise str/bytes reads u8 out of
       * bounds or allocates a huge Uint8Array for 0xFFFFFFFF. */
      str: function () {
        var n = this.u32();
        if (n > u8.length - i) throw new DOMException('Bad serialized data', 'DataCloneError');
        var s = utf8Decode(u8, i, n);
        i += n;
        return s;
      },
      bytes: function (n) {
        if (n > u8.length - i) throw new DOMException('Bad serialized data', 'DataCloneError');
        var out = new Uint8Array(n);
        for (var j = 0; j < n; j++) out[j] = u8[i + j];
        i += n;
        return out.buffer;
      },
    };
  }

  function deserializeFromBytes(buf) {
    var r = ByteReader(new Uint8Array(buf));
    var refs = [];            /* object table during decoding (one-to-one with the encoder's refs indices) */

    function rd() {
      var tag = r.u8();
      switch (tag) {
        case 0x01: return null;
        case 0x02: return undefined;
        case 0x03: return true;
        case 0x04: return false;
        case 0x05: return r.u32() | 0;
        case 0x06: return r.f64();
        case 0x07: return r.str();
        case 0x08: return new Date(r.f64());
        case 0x09: return new RegExp(r.str(), r.str());
        case 0x0A: {
          var nm = r.str(), ms = r.str();
          var e = new Error(ms);
          e.name = nm;
          refs.push(e);
          return e;
        }
        case 0x0B: {
          var n = r.u32(); var m = new Map(); refs.push(m);
          for (var i = 0; i < n; i++) m.set(rd(), rd());
          return m;
        }
        case 0x0C: {
          var n = r.u32(); var s = new Set(); refs.push(s);
          for (var i = 0; i < n; i++) s.add(rd());
          return s;
        }
        case 0x0D: {
          var n = r.u32(); var ab = r.bytes(n); refs.push(ab);
          return ab;
        }
        case 0x0E: {
          var idx = refs.length; refs.push(null);   /* placeholder to keep indices aligned */
          var b = rd();
          var off = r.u32(), len = r.u32();
          /* Out of bounds (off+len exceeds the buffer) → DataCloneError, not RangeError */
          if (off + len > b.byteLength) {
            throw new DOMException('Bad serialized data', 'DataCloneError');
          }
          var dv = new DataView(b, off, len);
          refs[idx] = dv;
          return dv;
        }
        default: {
          if (tag >= 0x0F && tag <= 0x19) {
            var Ctor = TA_CTORS[tag - 0x0F];
            var n = r.u32();
            if (n % Ctor.BYTES_PER_ELEMENT !== 0) {
              throw new DOMException('Bad serialized data', 'DataCloneError');
            }
            var ta = new Ctor(r.bytes(n));
            refs.push(ta);
            return ta;
          }
          if (tag === 0x1A) {
            var type = r.str(), n = r.u32();
            var bl = new Blob([r.bytes(n)], { type: type });
            refs.push(bl);
            return bl;
          }
          if (tag === 0x1B) {
            var nm = r.str(), type = r.str(), lm = r.f64(), n = r.u32();
            var fl = new File([r.bytes(n)], nm, { type: type, lastModified: lm });
            refs.push(fl);
            return fl;
          }
          if (tag === 0x1C) {
            var n = r.u32(); var a = []; refs.push(a);
            for (var i = 0; i < n; i++) a[i] = rd();
            return a;
          }
          if (tag === 0x1D) {
            var n = r.u32(); var o = {}; refs.push(o);
            /* F4 security audit: keys come from an untrusted byte stream. With a
             * direct o[k] assignment, k === '__proto__' triggers the setter and
             * rewrites the prototype (prototype pollution), so defineProperty pins
             * it as a plain own data property. */
            for (var i = 0; i < n; i++) {
              var k = r.str();
              Object.defineProperty(o, k, { value: rd(), writable: true,
                enumerable: true, configurable: true });
            }
            return o;
          }
          if (tag === 0x1E) {
            var ridx = r.u32();
            if (ridx >= refs.length) throw new DOMException('Bad serialized data', 'DataCloneError');
            return refs[ridx];
          }
          if (tag === 0x1F) {
            var bigStr = r.str();
            try { return BigInt(bigStr); }
            catch (e) { throw new DOMException('Bad serialized data', 'DataCloneError'); }
          }
          if (tag === 0x20) {
            /* MessagePort reference: internal.__qz_port_from_ref__ creates/reuses the local proxy */
            var pid = r.u32(), ppeer = r.u32(), powner = readPath(r), pth = readPeerThread(r);
            var portRef;
            if (internal.__qz_port_from_ref__) {
              portRef = internal.__qz_port_from_ref__(
                { id: pid, peerId: ppeer, owner: powner, peerThread: pth });
            } else {
              throw new DOMException('MessagePort reference requires message-channel', 'DataCloneError');
            }
            refs.push(portRef);
            return portRef;
          }
          throw new DOMException('Bad serialized data', 'DataCloneError');
        }
      }
    }

    return rd();
  }

  internal.__qz_serialize__ = serializeToBytes;
  internal.__qz_deserialize__ = deserializeFromBytes;
}
