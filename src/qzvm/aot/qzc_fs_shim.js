"use strict";
const Buffer = require("./qzc_buffer_shim.js");

function pal() {
    const native = globalThis.__native__ || globalThis.__native_inject__;
    if (!native) throw new Error("qzc filesystem shim requires native PAL");
    return native;
}

function readFileSync(path, options) {
    const text = pal().fsReadSync(String(path));
    const encoding = typeof options === "string" ? options : options && options.encoding;
    return encoding ? text : Buffer.from(text);
}

function existsSync(path) {
    try { pal().fsReadSync(String(path)); return true; } catch (_) { return false; }
}

function statSync(path) {
    const text = pal().fsReadSync(String(path));
    return { size: text.length, isFile: () => true, isDirectory: () => false };
}

function writeFileSync(path, data) {
    pal().fsWriteSync(String(path), typeof data === "string" ? data : Buffer.from(data).toString("utf8"));
}

function readdirSync() { return []; }
function realpathSync(path) { return String(path); }

module.exports = {
    readFileSync, writeFileSync, existsSync, statSync, readdirSync, realpathSync,
    constants: { F_OK: 0, R_OK: 4, W_OK: 2 },
};
