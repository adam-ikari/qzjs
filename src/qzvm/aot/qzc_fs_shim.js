"use strict";
const Buffer = require("./qzc_buffer_shim.js");

function readFileSync(path, options) {
    const text = globalThis.qzjs.fs.readFileSync(String(path));
    const encoding = typeof options === "string" ? options : options && options.encoding;
    return encoding ? text : Buffer.from(text);
}

function existsSync(path) {
    try { globalThis.qzjs.fs.readFileSync(String(path)); return true; } catch (_) { return false; }
}

function statSync(path) {
    const text = globalThis.qzjs.fs.readFileSync(String(path));
    return { size: text.length, isFile: () => true, isDirectory: () => false };
}

function writeFileSync(path, data) {
    globalThis.qzjs.fs.writeFileSync(String(path), typeof data === "string" ? data : Buffer.from(data).toString("utf8"));
}

function readdirSync() { return []; }
function realpathSync(path) { return String(path); }

module.exports = {
    readFileSync, writeFileSync, existsSync, statSync, readdirSync, realpathSync,
    constants: { F_OK: 0, R_OK: 4, W_OK: 2 },
};
