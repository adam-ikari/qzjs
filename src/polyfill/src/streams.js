/**
 * qzjs polyfill: Streams API
 *
 * Full set of the three stream classes (ReadableStream / WritableStream /
 * TransformStream and their controllers, Reader / Writer, two QueuingStrategy)
 * delegated to web-streams-polyfill@4.3.0
 * (https://github.com/MattiasBuelens/web-streams-polyfill, MIT, zero
 * dependencies). Uses the ponyfill entry (the main entry exports pure factories
 * with no globalThis side effects), preserving qzjs's lazy loading semantics.
 *
 * Kept in-house (wsp doesn't provide):
 *   - CompressionStream / DecompressionStream: delegate to pal.nativeCompress /
 *     pal.nativeDecompress (C extension miniz)
 *   - TextEncoderStream / TextDecoderStream: Encoding spec, not the streams spec
 *
 * Dependencies: EventTarget (AbortSignal) -- backpressure, pipeTo({signal})
 * abort, tee, BYOB are all provided by wsp per the WHATWG spec (the in-house
 * version was a simplified implementation with known queueing/backpressure
 * edge-case gaps).
 *
 * Behavioral differences (in-house -> wsp):
 *   - Queueing/backpressure, BYOB, tee, cancel/abort semantics completed to spec
 *   - Controller captured via start(c) for the shim (no longer reads stream internals)
 *   - Size (minified): 18.2KB -> 62.1KB (+43.9KB)
 */

import {
  ReadableStream,
  ReadableStreamDefaultController,
  ReadableStreamDefaultReader,
  ReadableByteStreamController,
  ReadableStreamBYOBReader,
  ReadableStreamBYOBRequest,
  WritableStream,
  WritableStreamDefaultController,
  WritableStreamDefaultWriter,
  TransformStream,
  TransformStreamDefaultController,
  ByteLengthQueuingStrategy,
  CountQueuingStrategy,
} from 'web-streams-polyfill';

export function setupStreams(pal) {

  // ================================================================
  // CompressionStream / DecompressionStream
  //
  // Native compression/decompression via pal.nativeCompress /
  // pal.nativeDecompress (registered by the compress extension).
  // If the extension is not loaded, these classes throw.
  //
  // Both classes share one skeleton (DRY): write accumulates chunks, close makes
  // one native call, the result is enqueued into readable and then closed. The
  // controller is captured via start(c), not read from stream internals.
  // ================================================================

  function makeNativeStream(name, nativeFn, missingMsg) {
    class NativeStream {
      constructor(format) {
        format = format || 'gzip';
        if (format !== 'gzip' && format !== 'deflate' && format !== 'deflate-raw') {
          throw new Error(name + ': unsupported format: ' + format);
        }
        this._format = format;

        var chunks = [];
        var readableController;
        var self = this;

        self._readable = new ReadableStream({
          start: function (c) { readableController = c; }
        });

        self._writable = new WritableStream({
          write: function (chunk) {
            chunks.push(chunk);
            return Promise.resolve();
          },
          close: function () {
            // Concatenate all chunks
            var totalLen = 0;
            for (var i = 0; i < chunks.length; i++) {
              totalLen += chunks[i].length || chunks[i].byteLength || 0;
            }
            var combined = new Uint8Array(totalLen);
            var offset = 0;
            for (var i = 0; i < chunks.length; i++) {
              var c = chunks[i] instanceof Uint8Array ? chunks[i] : new Uint8Array(chunks[i]);
              combined.set(c, offset);
              offset += c.length;
            }

            if (typeof nativeFn !== 'function') {
              readableController.error(new TypeError(missingMsg));
              return Promise.resolve();
            }

            try {
              readableController.enqueue(nativeFn(combined, self._format));
              readableController.close();
            } catch (e) {
              readableController.error(e);
            }
            return Promise.resolve();
          }
        });
      }

      get readable() { return this._readable; }
      get writable() { return this._writable; }
    }
    return NativeStream;
  }

  const CompressionStream = makeNativeStream(
    'CompressionStream', pal.nativeCompress,
    'Native compression extension not available');
  const DecompressionStream = makeNativeStream(
    'DecompressionStream', pal.nativeDecompress,
    'Native decompression extension not available');

  // ================================================================
  // TextEncoderStream / TextDecoderStream
  //
  // Built on the native TextEncoder/TextDecoder; the read/write sides use wsp streams.
  // ================================================================

  class TextEncoderStream {
    constructor() {
      var encoder = new TextEncoder();
      var pending = '';
      var self = this;
      var readableController;
      self._readable = new ReadableStream({
        start: function (c) { readableController = c; }
      });

      self._writable = new WritableStream({
        write: function (chunk) {
          /* DOMString 转换（ToString；Symbol 抛 TypeError）*/
          var s = pending + ('' + chunk);
          pending = '';
          if (s.length > 0) {
            var last = s.charCodeAt(s.length - 1);
            if (last >= 0xD800 && last <= 0xDBFF) {
              pending = s.slice(-1);
              s = s.slice(0, -1);
            }
          }
          if (s)
            readableController.enqueue(encoder.encode(s));
          return Promise.resolve();
        },
        close: function () {
          if (pending) {
            readableController.enqueue(encoder.encode(pending));
            pending = '';
          }
          readableController.close();
          return Promise.resolve();
        }
      });
    }

    get encoding() { return 'utf-8'; }
    get readable() { return this._readable; }
    get writable() { return this._writable; }
  }

  class TextDecoderStream {
    constructor(label, options) {
      /* 让原生 TextDecoder 做 WebIDL 转换、标签校验（未知/replacement → RangeError）
       * 与 options 校验；属性读取器直接复用它的规范化结果。 */
      var decoder = new TextDecoder(label, options);
      this._decoder = decoder;
      var self = this;
      var readableController;
      self._readable = new ReadableStream({
        start: function (c) { readableController = c; }
      });

      self._writable = new WritableStream({
        write: function (chunk) {
          var decoded;
          try {
            decoded = decoder.decode(chunk, { stream: true });
          } catch (e) {
            /* fatal decode error: error the readable (per the TextDecoderStream spec) */
            try { readableController.error(e); } catch (x) {}
            throw e;
          }
          if (decoded) {
            readableController.enqueue(decoded);
          }
          return Promise.resolve();
        },
        close: function () {
          var decoded;
          try {
            decoded = decoder.decode();
          } catch (e) {
            try { readableController.error(e); } catch (x) {}
            throw e;
          }
          if (decoded) {
            readableController.enqueue(decoded);
          }
          readableController.close();
          return Promise.resolve();
        }
      });
    }

    get encoding() { return this._decoder.encoding; }
    get fatal() { return this._decoder.fatal; }
    get ignoreBOM() { return this._decoder.ignoreBOM; }
    get readable() { return this._readable; }
    get writable() { return this._writable; }
  }

  // ================================================================
  // Global registration
  // ================================================================

  globalThis.ReadableStream = ReadableStream;
  globalThis.ReadableStreamDefaultController = ReadableStreamDefaultController;
  globalThis.ReadableStreamDefaultReader = ReadableStreamDefaultReader;
  globalThis.ReadableByteStreamController = ReadableByteStreamController;
  globalThis.ReadableStreamBYOBReader = ReadableStreamBYOBReader;
  globalThis.ReadableStreamBYOBRequest = ReadableStreamBYOBRequest;
  globalThis.WritableStream = WritableStream;
  globalThis.WritableStreamDefaultController = WritableStreamDefaultController;
  globalThis.WritableStreamDefaultWriter = WritableStreamDefaultWriter;
  globalThis.TransformStream = TransformStream;
  globalThis.TransformStreamDefaultController = TransformStreamDefaultController;
  globalThis.ByteLengthQueuingStrategy = ByteLengthQueuingStrategy;
  globalThis.CountQueuingStrategy = CountQueuingStrategy;
  globalThis.CompressionStream = CompressionStream;
  globalThis.DecompressionStream = DecompressionStream;
  globalThis.TextEncoderStream = TextEncoderStream;
  globalThis.TextDecoderStream = TextDecoderStream;
}