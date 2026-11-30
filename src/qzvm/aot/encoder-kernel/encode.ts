// Byte-level encoder kernels shared by the qzc compiler core.
// Keep this module free of Node and TypeScript compiler APIs so qzc can compile it.
// Exports use numeric mode: LEB bytes are packed into a JS number (one byte per
// base-256 digit) so the AOT bridge needs no tagged-value marshalling.

export function main(): void {}

export function ulebPack(value: number): number {
    let n = value >>> 0;
    let out = 0;
    let scale = 1;
    do {
        let byte = n & 0x7f;
        n >>>= 7;
        if (n !== 0) byte |= 0x80;
        out += byte * scale;
        scale *= 256;
    } while (n !== 0);
    out += scale; // sentinel so trailing zero bytes survive unpacking
    return out;
}

export function slebPack(value: number): number {
    let n = value | 0;
    let out = 0;
    let scale = 1;
    while (true) {
        let byte = n & 0x7f;
        n >>= 7;
        if ((n === 0 && !(byte & 0x40)) || (n === -1 && (byte & 0x40))) {
            out += byte * scale;
            break;
        }
        out += (byte | 0x80) * scale;
        scale *= 256;
    }
    scale *= 256;
    out += scale; // sentinel so trailing zero bytes survive unpacking
    return out;
}
