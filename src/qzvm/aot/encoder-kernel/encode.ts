// Byte-level encoder kernels shared by the qzc compiler core.
// Keep this module free of Node and TypeScript compiler APIs so qzc can compile it.

export function main(): void {}

export function uleb(value: number, out: Uint8Array, at: number): number {
    let n = value >>> 0;
    let p = at;
    do {
        let byte = n & 0x7f;
        n >>>= 7;
        if (n !== 0) byte |= 0x80;
        out[p++] = byte;
    } while (n !== 0);
    return p;
}

export function sleb(value: number, out: Uint8Array, at: number): number {
    let n = value | 0;
    let p = at;
    while (true) {
        let byte = n & 0x7f;
        n >>= 7;
        if ((n === 0 && (byte & 0x40) === 0) || (n === -1 && (byte & 0x40) !== 0)) {
            out[p++] = byte;
            return p;
        }
        out[p++] = byte | 0x80;
    }
}

export function emitBytes(out: Uint8Array, at: number, bytes: Uint8Array): number {
    for (let i = 0; i < bytes.length; i++) out[at + i] = bytes[i];
    return at + bytes.length;
}

export function f64Bits(value: number): bigint {
    const buffer = new ArrayBuffer(8);
    const view = new DataView(buffer);
    view.setFloat64(0, value, true);
    return view.getBigUint64(0, true);
}
