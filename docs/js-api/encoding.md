---
title: TextEncoder / TextDecoder
description: The Encoding API in qzjs — TextEncoder, TextDecoder, UTF-8 encoding/decoding, streaming decode, and fatal error mode.
---

# TextEncoder / TextDecoder

WHATWG Encoding API for converting between strings and byte arrays using standard character encodings.

## Globals

| Global | Description |
|--------|-------------|
| `TextEncoder` | Encodes strings to UTF-8 `Uint8Array` |
| `TextDecoder` | Decodes `Uint8Array` back to strings |

## TextEncoder

### Constructor

```js
let encoder = new TextEncoder();  // always UTF-8
```

The `TextEncoder` constructor takes no arguments — UTF-8 is the only supported encoding.

### encode()

```js
let encoded = encoder.encode('Hello, 世界!');
// Uint8Array: [72, 101, 108, 108, 111, 44, 32, 228, 184, 150, 231, 149, 140, 33]

let bytes = encoder.encode('{"key":"value"}');
// Use as request body
await fetch('/api', { method: 'POST', body: bytes });
```

### encodeInto()

Encode directly into an existing `Uint8Array`:

```js
let buffer = new Uint8Array(1024);
let result = encoder.encodeInto('Hello', buffer);
console.log(result.read);    // 5 (characters read)
console.log(result.written); // 5 (bytes written)
```

Returns `{ read: number, written: number }`, where `read` counts UTF-16 code units and `written` bytes. If the buffer is too small, encoding stops at the last character that fits and both numbers cover only that prefix.

### encoding Property

```js
console.log(encoder.encoding); // "utf-8"
```

## TextDecoder

### Constructor

```js
let decoder = new TextDecoder();             // UTF-8 (default)
let decoder2 = new TextDecoder('utf-8');     // explicitly UTF-8
let decoder3 = new TextDecoder('utf-16le');  // UTF-16LE (also 'utf-16', 'ucs-2')
let decoder4 = new TextDecoder('utf-16be');  // UTF-16BE
let decoder5 = new TextDecoder('ascii');     // windows-1252 alias
let decoder6 = new TextDecoder('latin1');    // windows-1252 alias
let decoder7 = new TextDecoder('gbk');       // Chinese (GBK)
let decoder8 = new TextDecoder('shift_jis'); // Japanese
```

### Options

```js
let decoder = new TextDecoder('utf-8', {
    fatal: false,           // false = replace invalid bytes with U+FFFD
                            // true  = throw TypeError on invalid input
    ignoreBOM: false        // false = strip BOM if present
                            // true  = keep BOM as part of output
});
```

### decode()

```js
let bytes = new Uint8Array([72, 101, 108, 108, 111]);
let text = decoder.decode(bytes);  // "Hello"

// Partial decode (streaming)
let text1 = decoder.decode(chunk1, { stream: true });  // partial
let text2 = decoder.decode(chunk2, { stream: true });  // more data
let text3 = decoder.decode();                           // flush
```

When `stream: true`, incomplete multi-byte sequences at the end of the buffer are held for the next call. This is essential for decoding streaming HTTP responses.

### encoding Property

```js
console.log(decoder.encoding); // "utf-8"
```

## Supported Encodings

qzjs implements the complete WHATWG Encoding Standard encoding set and label list.
`TextDecoder` accepts every encoding and label in the standard except the `replacement`
labels, which throw `RangeError` (as required).

| Encoding family | Encodings | TextEncoder | TextDecoder |
|-----------------|-----------|-------------|-------------|
| The Encoding | `utf-8` | ✅ | ✅ |
| Legacy single-byte | `ibm866`, `iso-8859-2/3/4/5/6/7/8/8-i/10/13/14/15/16`, `koi8-r`, `koi8-u`, `macintosh`, `windows-874`, `windows-1250`…`windows-1258`, `x-mac-cyrillic` (`windows-1252` also covers `ascii`, `latin1`, `iso-8859-1`, …) | ❌ | ✅ |
| Chinese (simplified) | `gbk`, `gb18030` | ❌ | ✅ |
| Chinese (traditional) | `big5` | ❌ | ✅ |
| Japanese | `euc-jp`, `iso-2022-jp`, `shift_jis` | ❌ | ✅ |
| Korean | `euc-kr` | ❌ | ✅ |
| Miscellaneous | `utf-16le` (`utf-16`, `ucs-2`), `utf-16be`, `x-user-defined` | ❌ | ✅ |
| Miscellaneous | `replacement` | ❌ | ❌ (labels rejected with `RangeError`) |

`TextEncoder` always produces UTF-8. `TextDecoder` always supports UTF-8 and
UTF-16LE/BE; the legacy set above is controlled by `QZ_WITH_NONUTF_ENCODINGS`
(default ON). With `-DQZ_WITH_NONUTF_ENCODINGS=OFF` the native legacy tables and
decoders are compiled out and only UTF-8/UTF-16 remain.

There is no `hex` or `base64` TextDecoder.

## Common Patterns

### String ↔ Bytes

```js
// String to bytes
let bytes = new TextEncoder().encode('Hello');

// Bytes to string
let text = new TextDecoder().decode(bytes);
```

### Streaming Decode (for fetch responses)

```js
let response = await fetch('https://example.com/large-text');
let reader = response.body.getReader();
let decoder = new TextDecoder();
let result = '';

while (true) {
    let { done, value } = await reader.read();
    if (done) break;
    result += decoder.decode(value, { stream: true });
}
result += decoder.decode(); // flush remaining bytes
```

### Crypto with TextEncoder

```js
let keyData = new TextEncoder().encode('my-secret-key');
let hash = await crypto.subtle.digest('SHA-256', keyData);
```

## Notes

- `TextEncoder` and `TextDecoder` are implemented natively in C (`src/ext/qz_text_encoding.c`), not as a JS polyfill or shim
- `TextEncoder` only supports UTF-8 output (per spec)
- `TextDecoder` supports the full WHATWG Encoding Standard set by default (`utf-8`, `utf-16le`/`utf-16be`, every legacy single-byte and multi-byte encoding, `x-user-defined`). `QZ_WITH_NONUTF_ENCODINGS=OFF` trims it to UTF-8/UTF-16
- Unknown labels and `replacement` labels always throw `RangeError` in the `TextDecoder` constructor
- `TextEncoderStream` and `TextDecoderStream` are available (backed by the Streams implementation)
- BOM handling: a leading U+FEFF is stripped by default unless `ignoreBOM: true`
