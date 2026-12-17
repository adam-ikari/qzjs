/**
 * qzjs polyfill: atob / btoa
 *
 * Encoding/decoding fully delegated to the native textcodec primitives
 * (nativeBtoa/nativeAtob); only validation stays in JS.
 *
 * Implements the standard atob() and btoa() functions as defined in
 * the HTML Living Standard.
 */

export function setupEncoding(pal) {

  globalThis.btoa = function(binaryString) {
    if (binaryString === null || binaryString === undefined) {
      throw new TypeError('btoa requires a string argument');
    }

    binaryString = String(binaryString);

    /* Latin1 range check (>0xFF throws InvalidCharacterError, per spec).
     * Encoding is fully delegated to the C primitive nativeBtoa (textcodec
     * extension, registered after polyfill injection, so probe it every time);
     * it implements WHATWG btoa semantics: take the low 8 bits of each UTF-16
     * code unit as a byte and Base64 them. The parallel JS lookup-table
     * implementation was removed, so when the extension is off
     * (QZ_WITH_TEXTCODEC=OFF) this throws TypeError (no JS fallback). */
    for (let i = 0; i < binaryString.length; i++) {
      if (binaryString.charCodeAt(i) > 255) {
        if (typeof DOMException === 'function') {
          throw new DOMException(
            "Failed to execute 'btoa': The string to be encoded contains characters outside of the Latin1 range.",
            'InvalidCharacterError');
        }
        throw new Error(
          "Failed to execute 'btoa': The string to be encoded contains characters outside of the Latin1 range."
        );
      }
    }

    if (typeof pal.nativeBtoa !== 'function') {
      throw new TypeError('btoa unavailable: rebuild with QZ_WITH_TEXTCODEC=ON');
    }
    return pal.nativeBtoa(binaryString);
  };

  globalThis.atob = function(base64String) {
    if (base64String === null || base64String === undefined) {
      throw new TypeError('atob requires a string argument');
    }

    base64String = String(base64String);
    base64String = base64String.replace(/\s/g, '');

    if (base64String.length % 4 !== 0) {
      throw new Error(
        "Failed to execute 'atob': The string to be decoded is not correctly encoded."
      );
    }

    /* '=' may only appear as trailing padding (at most two, correctly placed);
     * invalid base64 throws. This pre-check runs before delegation: the C
     * nativeAtob only validates loosely (invalid padding combinations like
     * "=A==" do not error), so the strict semantics live here in JS. */
    const validChars = /^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$/;
    if (!validChars.test(base64String)) {
      if (typeof DOMException === 'function') {
        throw new DOMException(
          "Failed to execute 'atob': The string to be decoded is not correctly encoded.",
          'InvalidCharacterError');
      }
      throw new Error(
        "Failed to execute 'atob': The string to be decoded is not correctly encoded."
      );
    }

    /* Decoding is fully delegated to the C primitive nativeAtob (same as btoa,
     * probe it every time). With QZ_WITH_TEXTCODEC=OFF there is no JS fallback:
     * throw TypeError directly. */
    if (typeof pal.nativeAtob !== 'function') {
      throw new TypeError('atob unavailable: rebuild with QZ_WITH_TEXTCODEC=ON');
    }
    return pal.nativeAtob(base64String);
  };
}
