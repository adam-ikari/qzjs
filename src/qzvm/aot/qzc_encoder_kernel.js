"use strict";
const decoder = new TextDecoder();
let exportsRef = null;
let installed = false;

function readMeta(bytes) {
    let at = 8;
    function uleb() {
        let value = 0, shift = 0;
        for (;;) {
            const byte = bytes[at++];
            value += (byte & 0x7f) * 2 ** shift;
            if (!(byte & 0x80)) return value;
            shift += 7;
        }
    }
    while (at < bytes.length) {
        const id = bytes[at++];
        const size = uleb();
        const end = at + size;
        if (id === 0) {
            const nameLen = uleb();
            const name = decoder.decode(bytes.subarray(at, at + nameLen));
            at += nameLen;
            if (name === "qzc.meta") return JSON.parse(decoder.decode(bytes.subarray(at, end)));
        }
        at = end;
    }
    throw new Error("qzc encoder kernel: qzc.meta section is missing");
}

function makeHost(memoryRef) {
    const mem = () => memoryRef.current;
    const decode = new TextDecoder();
    return {
        fs_read() { return 0; },
        fs_read_sync(ptr, len, out, cap) {
            const path = decode.decode(new Uint8Array(mem().buffer, ptr, len));
            const data = new TextEncoder().encode(globalThis.__native__.fsReadSync(path));
            if (cap > 0) new Uint8Array(mem().buffer, out, cap).set(data.subarray(0, cap));
            return data.length;
        },
        post_message() { return 0; },
        drain() { return 0; },
        clock_time_get(_clock, _precision, ptr) {
            new DataView(mem().buffer).setBigUint64(ptr, BigInt(Date.now()) * 1000000n, true);
            return 0;
        },
        fd_close() { return 0; },
        // The kernel wasm's fixed qz_host import set includes sqlite; the encoder itself should
        // never use a database, so fail loudly if it is actually called rather than silently
        // returning wrong data.
        sqlite_open() { throw new Error("sqlite is not available in the qzc encoder kernel"); },
        sqlite_call() { throw new Error("sqlite is not available in the qzc encoder kernel"); },
        sqlite_close() { throw new Error("sqlite is not available in the qzc encoder kernel"); },
        fd_write(fd, iovs, count, written) {
            const view = new DataView(mem().buffer);
            let size = 0;
            for (let i = 0; i < count; i++) size += view.getUint32(iovs + i * 8 + 4, true);
            let text = "";
            let at = 0;
            for (let i = 0; i < count; i++) {
                const ptr = view.getUint32(iovs + i * 8, true);
                const len = view.getUint32(iovs + i * 8 + 4, true);
                text += decode.decode(new Uint8Array(mem().buffer, ptr, len));
                at += len;
            }
            if (text.endsWith("\n")) text = text.slice(0, -1);
            if (fd === 2) console.error(text);
            else console.log(text);
            view.setUint32(written, size, true);
            return 0;
        },
        fd_seek(_fd, offset, _whence, out) {
            new DataView(mem().buffer).setBigInt64(out, offset, true);
            return 0;
        },
        fd_fdstat_get(_fd, out) {
            new Uint8Array(mem().buffer, out, 24).fill(0);
            new DataView(mem().buffer).setUint16(out, 2, 2, true);
            return 0;
        },
    };
}

async function install() {
    if (installed) return;
    const paths = globalThis.__qzcKernelPaths;
    if (!paths) return;
    if ((globalThis.__qzcKernelInputBytes || 0) < 256 * 1024) return;
    const [wasmPath, aotPath] = paths;
    const wasmBytes = new Uint8Array(await globalThis.qzjs.fs.readFileBinary(wasmPath));
    const aotBytes = new Uint8Array(await globalThis.qzjs.fs.readFileBinary(aotPath));
    const meta = readMeta(wasmBytes);
    if (meta.format !== "qzc.meta" || meta.version !== 1) throw new Error("unsupported qzc encoder kernel meta");
    const memoryRef = { current: null };
    const instantiated = await WebAssembly.instantiate(wasmBytes, { qz_host: makeHost(memoryRef) }, { aot: aotBytes });
    const instance = instantiated && instantiated.instance ? instantiated.instance : instantiated;
    exportsRef = instance.exports;
    memoryRef.current = exportsRef.memory;
    installed = true;
    if (globalThis.__qzcTraceKernel) console.error("qzc: encoder kernel AOT active");
}

function call(name, args) {
    if (!installed) return null;
    const fn = exportsRef && exportsRef[name];
    if (typeof fn !== "function") throw new Error("qzc encoder kernel export missing: " + name);
    return fn(...args);
}

module.exports = { install, call };
