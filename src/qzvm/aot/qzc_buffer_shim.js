"use strict";
const encoder = new TextEncoder();
const decoder = new TextDecoder();

class QzBuffer extends Uint8Array {
    constructor(value) {
        if (typeof value === "number") super(value);
        else if (typeof value === "string") super(encoder.encode(value));
        else if (value instanceof ArrayBuffer) super(value);
        else if (value && typeof value.length === "number") {
            super(value.length);
            this.set(value);
        } else super(0);
    }

    static from(value, encodingOrOffset, length) {
        if (typeof value === "string") return new QzBuffer(value);
        if (value instanceof ArrayBuffer) return new QzBuffer(value, encodingOrOffset || 0, length);
        return new QzBuffer(value);
    }
    static alloc(size, fill = 0) {
        const out = new QzBuffer(size);
        if (fill) out.fill(fill);
        return out;
    }
    static allocUnsafe(size) { return new QzBuffer(size); }
    static allocUnsafeSlow(size) { return new QzBuffer(size); }
    static concat(parts, length) {
        const size = length === undefined ? parts.reduce((n, part) => n + part.length, 0) : length;
        const out = new QzBuffer(size);
        let at = 0;
        for (const part of parts) {
            out.set(part, at);
            at += part.length;
        }
        return out;
    }
    static byteLength(value) { return typeof value === "string" ? encoder.encode(value).length : value.length; }
    static isBuffer(value) { return value instanceof QzBuffer; }

    _view() { return new DataView(this.buffer, this.byteOffset, this.byteLength); }
    writeDoubleLE(value, offset = 0) { this._view().setFloat64(offset, value, true); return offset + 8; }
    writeInt32LE(value, offset = 0) { this._view().setInt32(offset, value, true); return offset + 4; }
    writeUInt32LE(value, offset = 0) { this._view().setUint32(offset, value, true); return offset + 4; }
    readDoubleLE(offset = 0) { return this._view().getFloat64(offset, true); }
    readInt32LE(offset = 0) { return this._view().getInt32(offset, true); }
    readUInt32LE(offset = 0) { return this._view().getUint32(offset, true); }
    toString(encoding, start = 0, end = this.length) { return decoder.decode(this.subarray(start, end)); }
    equals(other) {
        if (!other || this.length !== other.length) return false;
        for (let i = 0; i < this.length; i++) if (this[i] !== other[i]) return false;
        return true;
    }
    compare(other) {
        const n = Math.min(this.length, other.length);
        for (let i = 0; i < n; i++) if (this[i] !== other[i]) return this[i] < other[i] ? -1 : 1;
        return this.length - other.length;
    }
}

module.exports = QzBuffer;
module.exports.Buffer = QzBuffer;
