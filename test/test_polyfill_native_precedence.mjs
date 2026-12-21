// The qzjs polyfill must not replace a host-native implementation.
// setupEncoding() used to assign atob/btoa unconditionally; with native ones
// already present (QuickJS provides both) the polyfill overwrote them.
import assert from "node:assert";

const nativeAtob = function nativeAtob() {};
const nativeBtoa = function nativeBtoa() {};
globalThis.atob = nativeAtob;
globalThis.btoa = nativeBtoa;
globalThis.__native_inject__ = {};   // pal.js reads this at import time

const { setupEncoding } = await import("../src/polyfill/src/encoding.js");
setupEncoding({});

assert.strictEqual(globalThis.atob, nativeAtob, "setupEncoding overrode native atob");
assert.strictEqual(globalThis.btoa, nativeBtoa, "setupEncoding overrode native btoa");
console.log("PASS: native atob/btoa kept");
