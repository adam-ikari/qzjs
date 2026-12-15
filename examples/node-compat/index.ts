// Node.js API polyfill，用 qzjs 的 WinterTC 全局实现（qzc guest 缺的用纯 JS 补）。
// 约定：本模块不 new 任何"运行期才知道是否存在"的全局类（emitter 静态解析会拒绝），
// 只在缺失时把实现挂到 globalThis。
const g: any = globalThis;

// Node 的 global 就是 globalThis 的自引用。
if (!g.global) g.global = g;

if (!g.process) {
    g.process = {
        env: g.env || {}, platform: "linux", version: "v22.0.0", versions: { node: "22.0.0" },
        argv: ["qzjs", "/"], cwd: function () { return "/"; },
        nextTick: function (fn: any) { queueMicrotask(fn); },
        exit: function (code: number) { throw new Error("process.exit(" + (code || 0) + ")"); },
    };
}

// ── UTF-8 编解码（纯函数） ─────────────────────────────────────────────────
function utf8Encode(input: string): Uint8Array {
    const text: string = input === undefined ? "" : input;
    const out: number[] = [];
    for (let i = 0; i < text.length; i++) {
        let c = text.charCodeAt(i);
        if (c >= 0xd800 && c <= 0xdbff && i + 1 < text.length) {
            const c2 = text.charCodeAt(i + 1);
            if (c2 >= 0xdc00 && c2 <= 0xdfff) { c = 0x10000 + ((c - 0xd800) << 10) + (c2 - 0xdc00); i = i + 1; }
        }
        if (c < 0x80) out.push(c);
        else if (c < 0x800) { out.push(0xc0 | (c >> 6)); out.push(0x80 | (c & 0x3f)); }
        else if (c < 0x10000) { out.push(0xe0 | (c >> 12)); out.push(0x80 | ((c >> 6) & 0x3f)); out.push(0x80 | (c & 0x3f)); }
        else { out.push(0xf0 | (c >> 18)); out.push(0x80 | ((c >> 12) & 0x3f)); out.push(0x80 | ((c >> 6) & 0x3f)); out.push(0x80 | (c & 0x3f)); }
    }
    return new Uint8Array(out);
}

function utf8Decode(input?: Uint8Array): string {
    if (!input) return "";
    let out = "";
    let i = 0;
    while (i < input.length) {
        const b = input[i]; i = i + 1;
        let c = 0;
        if (b < 0x80) c = b;
        else if (b < 0xe0) { c = ((b & 0x1f) << 6) | (input[i] & 0x3f); i = i + 1; }
        else if (b < 0xf0) { c = ((b & 0x0f) << 12) | ((input[i] & 0x3f) << 6) | (input[i + 1] & 0x3f); i = i + 2; }
        else { c = ((b & 0x07) << 18) | ((input[i] & 0x3f) << 12) | ((input[i + 1] & 0x3f) << 6) | (input[i + 2] & 0x3f); i = i + 3; }
        if (c >= 0x10000) { c = c - 0x10000; out = out + String.fromCharCode(0xd800 + (c >> 10)) + String.fromCharCode(0xdc00 + (c & 0x3ff)); }
        else out = out + String.fromCharCode(c);
    }
    return out;
}

// ── 其他字节编码（Buffer.toString 的底座）────────────────────────────────
const B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
function hexEncode(bytes: Uint8Array): string {
    let out = "";
    for (let i = 0; i < bytes.length; i++) out += (bytes[i] < 16 ? "0" : "") + bytes[i].toString(16);
    return out;
}
function hexDecode(s: string): Uint8Array {
    const n = s.length >> 1;
    const out = new Uint8Array(n);
    for (let i = 0; i < n; i++) out[i] = parseInt(s.substr(i * 2, 2), 16) || 0;
    return out;
}
function base64Encode(bytes: Uint8Array): string {
    let out = "";
    for (let i = 0; i < bytes.length; i += 3) {
        const b0 = bytes[i];
        const b1 = i + 1 < bytes.length ? bytes[i + 1] : 0;
        const b2 = i + 2 < bytes.length ? bytes[i + 2] : 0;
        out += B64[b0 >> 2] + B64[((b0 & 3) << 4) | (b1 >> 4)];
        out += i + 1 < bytes.length ? B64[((b1 & 15) << 2) | (b2 >> 6)] : "=";
        out += i + 2 < bytes.length ? B64[b2 & 63] : "=";
    }
    return out;
}
function base64Decode(s: string): Uint8Array {
    const clean = s.replace(/[^A-Za-z0-9+/]/g, "");
    const out = new Uint8Array((clean.length * 3) >> 2);
    let at = 0;
    for (let i = 0; i < clean.length; i += 4) {
        const c0 = B64.indexOf(clean[i]);
        const c1 = B64.indexOf(clean[i + 1]);
        const c2 = B64.indexOf(clean[i + 2]);
        const c3 = B64.indexOf(clean[i + 3]);
        out[at++] = (c0 << 2) | (c1 >> 4);
        if (i + 2 < clean.length) out[at++] = ((c1 & 15) << 4) | (c2 >> 2);
        if (i + 3 < clean.length) out[at++] = ((c2 & 3) << 6) | c3;
    }
    return out.subarray(0, at);
}
function latin1Encode(s: string): Uint8Array {
    const out = new Uint8Array(s.length);
    for (let i = 0; i < s.length; i++) out[i] = s.charCodeAt(i) & 0xff;
    return out;
}
function latin1Decode(bytes: Uint8Array): string {
    let out = "";
    for (let i = 0; i < bytes.length; i++) out += String.fromCharCode(bytes[i]);
    return out;
}
function asciiDecode(bytes: Uint8Array): string {
    let out = "";
    for (let i = 0; i < bytes.length; i++) out += String.fromCharCode(bytes[i] & 0x7f);
    return out;
}
function bytesFor(value: any, encoding?: any): Uint8Array {
    if (typeof value !== "string") {
        if (value instanceof ArrayBuffer) return new Uint8Array(value);
        return new Uint8Array(value);
    }
    const enc = String(encoding || "utf8").toLowerCase();
    if (enc === "hex") return hexDecode(value);
    if (enc === "base64" || enc === "base64url") return base64Decode(value);
    if (enc === "latin1" || enc === "binary") return latin1Encode(value);
    return utf8Encode(value);
}

if (!g.TextEncoder) {
    class TextEncoder {
        encode(input: string): Uint8Array { return utf8Encode(input); }
    }
    g.TextEncoder = TextEncoder;
}
if (!g.TextDecoder) {
    class TextDecoder {
        decode(input?: Uint8Array): string { return utf8Decode(input); }
    }
    g.TextDecoder = TextDecoder;
}

if (!g.Buffer) {
    class Buffer extends Uint8Array {
        static from(value: any, encoding?: any): Buffer {
            const bytes = bytesFor(value, encoding);
            const b = new Buffer(bytes.length);
            b.set(bytes);
            return b;
        }
        static alloc(n: number, fill?: any): Buffer {
            const b = new Buffer(n);
            if (fill !== undefined) b.fill(typeof fill === "number" ? fill : 0);
            return b;
        }
        static allocUnsafe(n: number): Buffer { return new Buffer(n); }
        static isBuffer(v: any): boolean { return v instanceof Buffer; }
        static byteLength(value: any, encoding?: any): number { return bytesFor(value, encoding).length; }
        static concat(list: any[], total?: number): Buffer {
            let n = 0;
            for (let i = 0; i < list.length; i++) n += list[i].length;
            const b = new Buffer(total === undefined ? n : total);
            let at = 0;
            for (let i = 0; i < list.length; i++) { b.set(list[i], at); at += list[i].length; }
            return b;
        }
        toString(encoding?: any, start?: number, end?: number): string {
            const view = this.subarray(start || 0, end === undefined ? this.length : end);
            const enc = String(encoding || "utf8").toLowerCase();
            if (enc === "hex") return hexEncode(view);
            if (enc === "base64") return base64Encode(view);
            if (enc === "base64url") return base64Encode(view).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
            if (enc === "latin1" || enc === "binary") return latin1Decode(view);
            if (enc === "ascii") return asciiDecode(view);
            return utf8Decode(view);
        }
        write(s: string, offset?: number, length?: number, encoding?: any): number {
            const bytes = bytesFor(s, encoding);
            const at = offset || 0;
            const n = length === undefined ? bytes.length : Math.min(length, bytes.length);
            this.set(bytes.subarray(0, n), at);
            return n;
        }
        equals(other: any): boolean {
            if (!other || this.length !== other.length) return false;
            for (let i = 0; i < this.length; i++) if (this[i] !== other[i]) return false;
            return true;
        }
        compare(other: any): number {
            const n = Math.min(this.length, other.length);
            for (let i = 0; i < n; i++) if (this[i] !== other[i]) return this[i] < other[i] ? -1 : 1;
            return this.length - other.length;
        }
        copy(target: any, targetStart?: number, sourceStart?: number, sourceEnd?: number): number {
            const ts = targetStart || 0;
            const ss = sourceStart || 0;
            const se = sourceEnd === undefined ? this.length : sourceEnd;
            const n = Math.min(se - ss, target.length - ts);
            for (let i = 0; i < n; i++) target[ts + i] = this[ss + i];
            return n;
        }
    }
    g.Buffer = Buffer;
}
// 固定住我们自己的 Buffer：某些打包产物会在运行中替换 globalThis.Buffer
// （Next 的 buffer polyfill 是 SafeBuffer，没有静态方法）。
if (!g.__qzBuffer) g.__qzBuffer = g.Buffer;

// ── path ──────────────────────────────────────────────────────────────────
const path = {
    sep: "/",
    // 固定形参而非 rest：wasm 侧动态方法调用（method_call）目前不打包第 5 个起的实参，
    // rest 数组会丢参数（emitter 限制）。路径段数上限 8 对演示足够。
    join: function (p0?: string, p1?: string, p2?: string, p3?: string, p4?: string, p5?: string, p6?: string, p7?: string): string {
        const parts: (string | undefined)[] = [p0, p1, p2, p3, p4, p5, p6, p7];
        let out = "";
        for (let i = 0; i < parts.length; i++) {
            const part = parts[i];
            if (!part) continue;
            out = out === "" ? part : (out.endsWith("/") ? out + (part.startsWith("/") ? part.slice(1) : part) : out + (part.startsWith("/") ? part : "/" + part));
        }
        return path.normalize(out);
    },
    normalize: function (p: string): string {
        const abs = p.startsWith("/");
        const out: string[] = [];
        for (const seg of p.split("/")) {
            if (seg === "" || seg === ".") continue;
            if (seg === "..") { if (out.length && out[out.length - 1] !== "..") out.pop(); else if (!abs) out.push(".."); }
            else out.push(seg);
        }
        return (abs ? "/" : "") + out.join("/") || (abs ? "/" : ".");
    },
    resolve: function (p0?: string, p1?: string, p2?: string, p3?: string, p4?: string, p5?: string, p6?: string, p7?: string): string {
        const parts: (string | undefined)[] = [p0, p1, p2, p3, p4, p5, p6, p7];
        let out = (g.process && g.process.cwd()) || "/";
        for (let i = 0; i < parts.length; i++) {
            const part = parts[i];
            if (!part) continue;
            out = part.startsWith("/") ? part : out + "/" + part;
        }
        return path.normalize(out);
    },
    dirname: function (p: string): string {
        const i = p.lastIndexOf("/");
        if (i <= 0) return i === 0 ? "/" : ".";
        return p.slice(0, i);
    },
    basename: function (p: string, ext?: string): string {
        const b = p.slice(p.lastIndexOf("/") + 1);
        return ext && b.endsWith(ext) ? b.slice(0, b.length - ext.length) : b;
    },
    extname: function (p: string): string {
        const b = path.basename(p);
        const i = b.lastIndexOf(".");
        return i <= 0 ? "" : b.slice(i);
    },
    isAbsolute: function (p: string): boolean {
        return p.startsWith("/");
    },
    relative: function (from: string, to: string): string {
        const a = path.resolve(from).split("/").filter(Boolean);
        const b = path.resolve(to).split("/").filter(Boolean);
        let i = 0;
        while (i < a.length && i < b.length && a[i] === b[i]) i++;
        const up: string[] = [];
        for (let j = i; j < a.length; j++) up.push("..");
        return up.concat(b.slice(i)).join("/");
    },
};
if (!g.path) g.path = path;
// Node 的 path.posix 在 POSIX 平台上就是同一个模块。
if (!g.path.posix) g.path.posix = g.path;
if (!g.path.win32) g.path.win32 = g.path;

// cwd 是兼容层内的虚拟状态：qzjs 没有进程级 cwd。
// next standalone 的 server.js 先 process.chdir(__dirname)，之后的相对 fs 路径
// 由兼容层的 fs 模块按 process.cwd() 解析。
if (!g.process.chdir) {
    let cwd = g.process.cwd ? g.process.cwd() : "/";
    g.process.cwd = function (): string { return cwd; };
    g.process.chdir = function (p: string): void { cwd = path.resolve(cwd, String(p)); };
}

// ── EventEmitter ─────────────────────────────────────────────────────────
if (!g.EventEmitter) {
    class EventEmitter {
        _events: any;
        constructor() { this._events = {}; }
        on(name: string, fn: any) { (this._events[name] = this._events[name] || []).push(fn); return this; }
        once(name: string, fn: any) {
            const wrap = (...args: any[]) => { this.off(name, wrap); fn(...args); };
            return this.on(name, wrap);
        }
        off(name: string, fn: any) {
            const list = this._events[name] || [];
            this._events[name] = list.filter((x: any) => x !== fn);
            return this;
        }
        emit(name: string, ...args: any[]) {
            for (const fn of (this._events[name] || []).slice()) fn(...args);
            return true;
        }
    }
    g.EventEmitter = EventEmitter;
}

// ── os / crypto ─────────────────────────────────────────────────────────
if (!g.os) g.os = { platform: function () { return "linux"; }, tmpdir: function () { return "/tmp"; }, EOL: "\n" };
// 部分宿主把 crypto 定义为只读 getter：只在缺失时赋值。
if (!g.crypto) g.crypto = {};
if (!g.crypto.randomUUID) {
    g.crypto.randomUUID = function (): string {
        const b = new Uint8Array(16);
        if (typeof g.crypto.getRandomValues === "function") g.crypto.getRandomValues(b);
        else for (let i = 0; i < 16; i++) b[i] = (Math.random() * 256) | 0;   // 仅演示，非安全随机
        b[6] = (b[6] & 0x0f) | 0x40; b[8] = (b[8] & 0x3f) | 0x80;
        const h = Array.from(b).map((x: number) => (x < 16 ? "0" : "") + x.toString(16)).join("");
        return h.slice(0, 8) + "-" + h.slice(8, 12) + "-" + h.slice(12, 16) + "-" + h.slice(16, 20) + "-" + h.slice(20);
    };
}
// ── 其他内建模块（Node 形状，实现在 qzjs 全局之上）───────────────────────
if (!g.__nodeBuiltins) g.__nodeBuiltins = {};
function registerBuiltin(name: string, value: any): void {
    if (!g.__nodeBuiltins[name]) g.__nodeBuiltins[name] = value;
}

if (g.EventEmitter) {
    if (!g.EventEmitter.EventEmitter) g.EventEmitter.EventEmitter = g.EventEmitter;
    registerBuiltin("events", g.EventEmitter);
}

// url：file URL 与路径互转是 Next 读取 chunk 路径的入口。
function fileURLToPath(u: any): string {
    const s = String(u && u.href ? u.href : u);
    let p = s.indexOf("file://") === 0 ? s.slice(7) : s;
    try { p = decodeURIComponent(p); } catch (e) {}
    return p;
}
function pathToFileURL(p: any): any {
    const s = String(p);
    return new g.URL("file://" + (s.startsWith("/") ? "" : "/") + encodeURI(s));
}
registerBuiltin("url", {
    URL: g.URL, URLSearchParams: g.URLSearchParams,
    fileURLToPath: fileURLToPath, pathToFileURL: pathToFileURL,
    parse: function (s: string): any {
        const u = new g.URL(s, "http://localhost");
        return { href: u.href, protocol: u.protocol, host: u.host, hostname: u.hostname,
            port: u.port, pathname: u.pathname, search: u.search,
            query: u.search.slice(1), hash: u.hash };
    },
    format: function (u: any): string { return String(u && u.href ? u.href : u); },
    resolve: function (from: string, to: string): string { return new g.URL(to, from).href; },
});

// util
const utilMod: any = {
    format: function (...args: any[]): string { return args.map(function (a: any): string { return typeof a === "string" ? a : utilMod.inspect(a); }).join(" "); },
    inspect: function (v: any): string {
        if (typeof v === "string") return "'" + v + "'";
        try { return JSON.stringify(v); } catch (e) { return String(v); }
    },
    promisify: function (fn: any): any {
        return function (a?: any, b?: any): any {
            const self = this;
            return new Promise(function (res: any, rej: any): void {
                fn.call(self, a, b, function (e: any, v: any): void { if (e) rej(e); else res(v); });
            });
        };
    },
    inherits: function (ctor: any, sup: any): void {
        ctor.prototype = Object.create(sup.prototype);
        ctor.prototype.constructor = ctor;
    },
    deprecate: function (fn: any): any { return fn; },
    TextEncoder: g.TextEncoder,
    TextDecoder: g.TextDecoder,
    types: { isPromise: function (v: any): boolean { return !!v && typeof v.then === "function"; } },
};
registerBuiltin("util", utilMod);

// assert
function assertionError(msg: string): any {
    const e: any = new Error(msg);
    e.name = "AssertionError"; e.code = "ERR_ASSERTION";
    return e;
}
const assertMod: any = function (v: any, msg?: any): void {
    if (!v) throw assertionError("The expression evaluated to a falsy value" + (msg ? ": " + msg : ""));
};
assertMod.ok = assertMod;
assertMod.equal = function (a: any, b: any): void { if (a != b) throw assertionError("Expected values to be equal: " + a + " != " + b); };
assertMod.notEqual = function (a: any, b: any): void { if (a == b) throw assertionError("Expected values to differ"); };
assertMod.strictEqual = function (a: any, b: any): void { if (a !== b) throw assertionError("Expected values to be strictly equal"); };
assertMod.deepEqual = function (a: any, b: any): void {
    if (JSON.stringify(a) !== JSON.stringify(b)) throw assertionError("Expected values to be deeply equal");
};
assertMod.throws = function (fn: any): any {
    try { fn(); } catch (e) { return e; }
    throw assertionError("Missing expected exception");
};
assertMod.fail = function (msg?: any): void { throw assertionError(String(msg || "Failed")); };
registerBuiltin("assert", assertMod);
registerBuiltin("assert/strict", assertMod);

// string_decoder：TextDecoder 的增量包装。
function StringDecoder(enc: string) {
    this.encoding = enc || "utf8";
    this._dec = new g.TextDecoder(this.encoding);
}
StringDecoder.prototype.write = function (chunk: any): string {
    try { return this._dec.decode(chunk, { stream: true }); }
    catch (e) { return this._dec.decode(chunk); }
};
StringDecoder.prototype.end = function (chunk: any): string { return this._dec.decode(chunk || undefined); };
registerBuiltin("string_decoder", { StringDecoder: StringDecoder });

// os 补充
g.os.homedir = function (): string { return (g.process.env && g.process.env.HOME) || "/"; };
g.os.arch = function (): string { return "x64"; };
g.os.endianness = function (): string { return "LE"; };
g.os.cpus = function (): any[] { return [{}]; };
g.os.availableParallelism = function (): number { return 1; };
g.os.release = function (): string { return "0.0.0"; };
g.os.type = function (): string { return "Linux"; };
g.os.hostname = function (): string { return "qzjs"; };
g.os.freemem = function (): number { return 0; };
g.os.totalmem = function (): number { return 0; };

// crypto：WebCrypto 全局 + Node 的同步辅助面。
// createHash 需要同步摘要；WebCrypto 只有异步 digest，所以这里用纯 JS
// 实现 Next 实际用到的 sha1 / sha256。
function rotr32(x: number, n: number): number { return (x >>> n) | (x << (32 - n)); }

function sha1(data: Uint8Array): Uint8Array {
    const l = data.length;
    const padded = new Uint8Array((((l + 9 + 63) >> 6) << 6));
    padded.set(data);
    padded[l] = 0x80;
    const dv = new DataView(padded.buffer);
    dv.setUint32(padded.length - 8, Math.floor((l * 8) / 0x100000000));
    dv.setUint32(padded.length - 4, (l * 8) >>> 0);
    let h0 = 0x67452301, h1 = 0xefcdab89, h2 = 0x98badcfe, h3 = 0x10325476, h4 = 0xc3d2e1f0;
    const w = new Uint32Array(80);
    for (let off = 0; off < padded.length; off += 64) {
        for (let i = 0; i < 16; i++) w[i] = dv.getUint32(off + i * 4);
        for (let i = 16; i < 80; i++) { const x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]; w[i] = (x << 1) | (x >>> 31); }
        let a = h0, b = h1, c = h2, d = h3, e = h4;
        for (let i = 0; i < 80; i++) {
            let f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5a827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ed9eba1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
            else { f = b ^ c ^ d; k = 0xca62c1d6; }
            const t = (((a << 5) | (a >>> 27)) + f + e + k + w[i]) >>> 0;
            e = d; d = c; c = (b << 30) | (b >>> 2); b = a; a = t;
        }
        h0 = (h0 + a) >>> 0; h1 = (h1 + b) >>> 0; h2 = (h2 + c) >>> 0; h3 = (h3 + d) >>> 0; h4 = (h4 + e) >>> 0;
    }
    const out = new Uint8Array(20);
    const odv = new DataView(out.buffer);
    odv.setUint32(0, h0); odv.setUint32(4, h1); odv.setUint32(8, h2); odv.setUint32(12, h3); odv.setUint32(16, h4);
    return out;
}

const SHA256_K = [
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
];

function sha256(data: Uint8Array): Uint8Array {
    const l = data.length;
    const padded = new Uint8Array((((l + 9 + 63) >> 6) << 6));
    padded.set(data);
    padded[l] = 0x80;
    const dv = new DataView(padded.buffer);
    dv.setUint32(padded.length - 8, Math.floor((l * 8) / 0x100000000));
    dv.setUint32(padded.length - 4, (l * 8) >>> 0);
    const h = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19];
    const w = new Uint32Array(64);
    for (let off = 0; off < padded.length; off += 64) {
        for (let i = 0; i < 16; i++) w[i] = dv.getUint32(off + i * 4);
        for (let i = 16; i < 64; i++) {
            const s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >>> 3);
            const s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >>> 10);
            w[i] = (w[i - 16] + s0 + w[i - 7] + s1) >>> 0;
        }
        let a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], gg = h[6], hh = h[7];
        for (let i = 0; i < 64; i++) {
            const S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const ch = (e & f) ^ (~e & gg);
            const t1 = (hh + S1 + ch + SHA256_K[i] + w[i]) >>> 0;
            const S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const maj = (a & b) ^ (a & c) ^ (b & c);
            const t2 = (S0 + maj) >>> 0;
            hh = gg; gg = f; f = e; e = (d + t1) >>> 0; d = c; c = b; b = a; a = (t1 + t2) >>> 0;
        }
        h[0] = (h[0] + a) >>> 0; h[1] = (h[1] + b) >>> 0; h[2] = (h[2] + c) >>> 0; h[3] = (h[3] + d) >>> 0;
        h[4] = (h[4] + e) >>> 0; h[5] = (h[5] + f) >>> 0; h[6] = (h[6] + gg) >>> 0; h[7] = (h[7] + hh) >>> 0;
    }
    const out = new Uint8Array(32);
    const odv = new DataView(out.buffer);
    for (let i = 0; i < 8; i++) odv.setUint32(i * 4, h[i]);
    return out;
}

function Hash(algorithm: string) {
    this._algo = String(algorithm).toLowerCase().replace(/-/g, "");
    this._chunks = [];
}
Hash.prototype.update = function (data: any, enc?: any): any {
    this._chunks.push(bytesFor(data, enc));
    return this;
};
Hash.prototype.digest = function (enc?: any): any {
    let total = 0;
    for (let i = 0; i < this._chunks.length; i++) total += this._chunks[i].length;
    const all = new Uint8Array(total);
    let at = 0;
    for (let i = 0; i < this._chunks.length; i++) { all.set(this._chunks[i], at); at += this._chunks[i].length; }
    let out: Uint8Array;
    if (this._algo === "sha1") out = sha1(all);
    else if (this._algo === "sha256") out = sha256(all);
    else throw new Error("createHash: unsupported algorithm " + this._algo);
    if (enc === "hex") return hexEncode(out);
    if (enc === "base64") return base64Encode(out);
    return g.__qzBuffer.from(out);
};

const cryptoMod: any = {
    webcrypto: g.crypto,
    subtle: g.crypto.subtle,
    getRandomValues: function (arr: any): any { return g.crypto.getRandomValues(arr); },
    randomUUID: function (): string { return g.crypto.randomUUID(); },
    createHash: function (algo: string): any { return new Hash(algo); },
    randomBytes: function (n: number): any {
        const b = new Uint8Array(n);
        if (typeof g.crypto.getRandomValues === "function") g.crypto.getRandomValues(b);
        else for (let i = 0; i < n; i++) b[i] = (Math.random() * 256) | 0;
        return g.__qzBuffer.from(b);
    },
    randomFillSync: function (buf: any, offset?: number, size?: number): any {
        const view = buf instanceof Uint8Array ? buf : new Uint8Array(buf);
        const off = offset || 0;
        const n = size === undefined ? view.length - off : size;
        const slice = view.subarray(off, off + n);
        if (typeof g.crypto.getRandomValues === "function") g.crypto.getRandomValues(slice);
        else for (let i = 0; i < slice.length; i++) slice[i] = (Math.random() * 256) | 0;
        return buf;
    },
    randomFill: function (buf: any, offset?: any, size?: any, cb?: any): void {
        if (typeof offset === "function") { cb = offset; offset = 0; size = undefined; }
        else if (typeof size === "function") { cb = size; size = undefined; }
        try { cryptoMod.randomFillSync(buf, offset, size); cb(null, buf); }
        catch (e) { cb(e); }
    },
    timingSafeEqual: function (a: any, b: any): boolean {
        if (a.length !== b.length) return false;
        let d = 0;
        for (let i = 0; i < a.length; i++) d = d | (a[i] ^ b[i]);
        return d === 0;
    },
};
registerBuiltin("crypto", cryptoMod);

// process 的流与常用字段
if (!g.process.stdout) {
    g.process.stdout = { isTTY: false, write: function (s: any): boolean { console.log(String(s).replace(/\n$/, "")); return true; },
        on: function (): any { return this; }, once: function (): any { return this; }, end: function (): void {} };
    g.process.stderr = { isTTY: false, write: function (s: any): boolean { console.error(String(s).replace(/\n$/, "")); return true; },
        on: function (): any { return this; }, once: function (): any { return this; }, end: function (): void {} };
}
if (!g.process.pid) g.process.pid = 1;
if (!g.process.ppid) g.process.ppid = 0;
if (!g.process.argv0) g.process.argv0 = "qzjs";
if (!g.process.execArgv) g.process.execArgv = [];
if (!g.process.uptime) g.process.uptime = function (): number { return 0; };
if (!g.process.memoryUsage) g.process.memoryUsage = function (): any { return { rss: 0, heapTotal: 0, heapUsed: 0 }; };
if (!g.process.hrtime) g.process.hrtime = function (): any { const t = g.qzjs.hrtime ? g.qzjs.hrtime() : 0; return [Math.floor(t / 1e9), t % 1e9]; };
if (!g.process.hrtime.bigint) {
    g.process.hrtime.bigint = function (): any { return BigInt(Date.now()) * BigInt(1000000); };
}
if (!g.process.emit) {
    const procEvents: any = {};
    g.process.on = function (name: string, fn: any): any { (procEvents[name] = procEvents[name] || []).push(fn); return this; };
    g.process.addListener = g.process.on;
    g.process.prependListener = function (name: string, fn: any): any { (procEvents[name] = procEvents[name] || []).unshift(fn); return this; };
    g.process.once = function (name: string, fn: any): any {
        const self: any = this;
        function wrap(...args: any[]): void { self.removeListener(name, wrap); fn.apply(self, args); }
        return this.on(name, wrap);
    };
    g.process.prependOnceListener = function (name: string, fn: any): any {
        const self: any = this;
        function wrap(...args: any[]): void { self.removeListener(name, wrap); fn.apply(self, args); }
        return this.prependListener(name, wrap);
    };
    g.process.off = g.process.removeListener = function (name: string, fn: any): any {
        procEvents[name] = (procEvents[name] || []).filter(function (x: any): boolean { return x !== fn; });
        return this;
    };
    g.process.removeAllListeners = function (name?: string): any {
        if (name === undefined) for (const k in procEvents) delete procEvents[k];
        else delete procEvents[name];
        return this;
    };
    g.process.listeners = function (name: string): any[] { return (procEvents[name] || []).slice(); };
    g.process.rawListeners = g.process.listeners;
    g.process.listenerCount = function (name: string): number { return (procEvents[name] || []).length; };
    g.process.emit = function (name: string, ...args: any[]): boolean {
        const list = (procEvents[name] || []).slice();
        for (let i = 0; i < list.length; i++) list[i].apply(this, args);
        return list.length > 0;
    };
}
if (!g.process.getuid) g.process.getuid = function (): number { return 1000; };
if (!g.process.getgid) g.process.getgid = function (): number { return 1000; };
if (!g.process.exitCode) g.process.exitCode = 0;

// Node 的 setImmediate 是全局；qzjs 只有 setTimeout。
if (!g.setImmediate) {
    g.setImmediate = function (fn: any, ...args: any[]): any {
        const api: any = g.qzjs && g.qzjs.asyncContext;
        const ctx = api ? api.get() : undefined;
        return setTimeout(function (): void {
            if (api) {
                const prev = api.get();
                api.set(ctx);
                try { fn.apply(undefined, args); } finally { api.set(prev); }
            } else {
                fn.apply(undefined, args);
            }
        }, 0);
    };
}
if (!g.clearImmediate) g.clearImmediate = function (id: any): void { clearTimeout(id); };


// ── fs ───────────────────────────────────────────────────────────────────
// 同步面建在 qzjs.fs 的 sync 原语上；相对路径先按兼容层的虚拟 cwd 解析
// （宿主进程的真实 cwd 与 process.cwd() 不是一回事）。
if (!g.__nodeBuiltins.fs) {
    const qfs: any = g.qzjs.fs;
    function abs(p: any): string { return path.isAbsolute(String(p)) ? String(p) : path.resolve(g.process.cwd(), String(p)); }
    function encOf(opts: any): string {
        return typeof opts === "string" ? opts : (opts && opts.encoding) || "";
    }
    function Stats(info: any) {
        this.size = info.size;
        this.mode = info.mode;
        this.mtimeMs = info.mtimeMs;
        this.mtime = new Date(info.mtimeMs);
        this.ctimeMs = info.ctimeMs === undefined ? info.mtimeMs : info.ctimeMs;
        this.ctime = new Date(this.ctimeMs);
        this.atime = this.mtime;
        this.birthtime = this.mtime;
        this.ino = info.ino || 0;
        this._type = info.type;
    }
    Stats.prototype.isFile = function (): boolean { return this._type === "file"; };
    Stats.prototype.isDirectory = function (): boolean { return this._type === "directory"; };
    Stats.prototype.isSymbolicLink = function (): boolean { return this._type === "symlink"; };
    Stats.prototype.isBlockDevice = function (): boolean { return false; };
    Stats.prototype.isCharacterDevice = function (): boolean { return false; };
    Stats.prototype.isFIFO = function (): boolean { return false; };
    Stats.prototype.isSocket = function (): boolean { return false; };
    function statsOf(info: any): any { return new Stats(info); }
    function dirent(name: string, type: string): any {
        return { name: name,
            isFile: function (): boolean { return type === "file"; },
            isDirectory: function (): boolean { return type === "directory"; },
            isSymbolicLink: function (): boolean { return type === "symlink"; } };
    }
    function writeAll(p: any, data: any, flag: string): void {
        const fd = qfs.openSync(abs(p), flag);
        try {
            if (typeof data === "string") qfs.writeSync(fd, new TextEncoder().encode(data));
            else qfs.writeSync(fd, data);
        } finally { qfs.closeSync(fd); }
    }
    const fs: any = {
        Stats: Stats,
        constants: {
            F_OK: 0, R_OK: 4, W_OK: 2, X_OK: 1,
            O_RDONLY: 0, O_WRONLY: 1, O_RDWR: 2, O_CREAT: 64, O_EXCL: 128,
            O_TRUNC: 512, O_APPEND: 1024, O_SYNC: 1052672,
        },
        readFileSync: function (p: any, opts: any): any {
            const enc = encOf(opts);
            if (enc && enc !== "buffer") return qfs.readFileSync(abs(p));
            return g.__qzBuffer.from(new Uint8Array(qfs.readFileBinarySync(abs(p))));
        },
        writeFileSync: function (p: any, data: any, opts: any): void {
            const flag = (opts && opts.flag) || "w";
            writeAll(p, data, flag);
        },
        appendFileSync: function (p: any, data: any, opts: any): void {
            writeAll(p, data, (opts && opts.flag) || "a");
        },
        existsSync: function (p: any): boolean { return qfs.existsSync(abs(p)); },
        statSync: function (p: any, opts: any): any {
            const info = qfs.statSync(abs(p));
            return (opts && opts.throwIfNoEntry === false) ? info : statsOf(info);
        },
        lstatSync: function (p: any): any { return statsOf(qfs.lstatSync(abs(p))); },
        mkdirSync: function (p: any, opts: any): void { qfs.mkdirSync(abs(p), opts); },
        readdirSync: function (p: any, opts: any): any {
            const list = qfs.readdirSync(abs(p)).filter(function (n: string): boolean { return n !== "." && n !== ".."; });
            if (!(opts && opts.withFileTypes)) return list;
            return list.map(function (n: string): any {
                let t = "other";
                try { t = qfs.lstatSync(abs(p) + "/" + n).type; } catch (e) {}
                return dirent(n, t);
            });
        },
        unlinkSync: function (p: any): void { qfs.unlinkSync(abs(p)); },
        rmdirSync: function (p: any, opts: any): void {
            if (opts && opts.recursive) { fs.rmSync(p, opts); return; }
            qfs.rmdirSync(abs(p));
        },
        rmSync: function (p: any, opts: any): void {
            const info = fs.lstatSync(p);
            if (info.isDirectory()) {
                if (!(opts && opts.recursive)) throw new Error("EISDIR: illegal operation on a directory, rm '" + p + "'");
                const names = fs.readdirSync(p);
                for (let i = 0; i < names.length; i++) fs.rmSync(p + "/" + names[i], opts);
                qfs.rmdirSync(abs(p));
            } else {
                qfs.unlinkSync(abs(p));
            }
        },
        renameSync: function (from: any, to: any): void { qfs.renameSync(abs(from), abs(to)); },
        realpathSync: function (p: any): string { return qfs.realpathSync(abs(p)); },
        chmodSync: function (p: any, mode: any): void { qfs.chmodSync(abs(p), mode); },
        accessSync: function (p: any, mode: any): void { qfs.accessSync(abs(p), mode); },
        openSync: function (p: any, flags: any, mode: any): number { return qfs.openSync(abs(p), flags, mode); },
        closeSync: function (fd: number): void { qfs.closeSync(fd); },
        readSync: function (fd: number, buffer: any, offset: number, length: number, position: number): number {
            const view = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
            const off = offset || 0;
            const len = length === undefined ? view.length - off : length;
            const ab = (position === null || position === undefined)
                ? qfs.readSync(fd, len) : qfs.preadSync(fd, position, len);
            const bytes = new Uint8Array(ab);
            view.set(bytes, off);
            return bytes.length;
        },
        writeSync: function (fd: number, data: any, offset: number, length: number, position: number): number {
            let view = typeof data === "string" ? new TextEncoder().encode(data)
                : (data instanceof Uint8Array ? data : new Uint8Array(data));
            if (offset !== undefined && offset !== null)
                view = view.subarray(offset, length === undefined ? view.length : offset + length);
            const ab = view.slice().buffer;
            return (position === null || position === undefined)
                ? qfs.writeSync(fd, ab) : qfs.pwriteSync(fd, ab, position);
        },
        createWriteStream: function (p: any, opts: any): any {
            const S: any = g.__nodeBuiltins.stream;
            const fd = qfs.openSync(abs(p), (opts && opts.flags) || "w");
            const w: any = new S.Writable({ write: function (chunk: any, enc: any, cb: any): void {
                try {
                    const view = typeof chunk === "string" ? new TextEncoder().encode(chunk) : new Uint8Array(chunk);
                    qfs.writeSync(fd, view.slice().buffer);
                    cb();
                } catch (e) { cb(e); }
            } });
            const origEnd = w.end;
            w.end = function (chunk?: any, enc?: any, cb?: any): any {
                const r = origEnd.call(w, chunk, enc);
                try { qfs.closeSync(fd); } catch (e) {}
                if (typeof cb === "function") cb();
                return r;
            };
            return w;
        },
        createReadStream: function (p: any, opts: any): any {
            const S: any = g.__nodeBuiltins.stream;
            const fd = qfs.openSync(abs(p), "r");
            const r: any = new S.Readable({ read: function (): void {} });
            r._readFn = function (): void {
                const ab = qfs.readSync(fd, (opts && opts.highWaterMark) || 65536);
                if (!ab.byteLength) { r.push(null); try { qfs.closeSync(fd); } catch (e) {} return; }
                r.push(g.__qzBuffer.from(new Uint8Array(ab)));
            };
            r.destroy = function (err?: any): any {
                try { qfs.closeSync(fd); } catch (e) {}
                return S.Readable.prototype.destroy.call(r, err);
            };
            return r;
        },
        watch: function (): any { return { on: function (): any { return this; }, close: function (): void {} }; },
        watchFile: function (): any { return { close: function (): void {} }; },
        unwatchFile: function (): void {},
    };
    fs.promises = {
        readFile: async function (p: any, opts: any): Promise<any> { return fs.readFileSync(p, opts); },
        writeFile: async function (p: any, data: any, opts: any): Promise<void> { fs.writeFileSync(p, data, opts); },
        appendFile: async function (p: any, data: any, opts: any): Promise<void> { fs.appendFileSync(p, data, opts); },
        mkdir: async function (p: any, opts: any): Promise<void> { fs.mkdirSync(p, opts); },
        readdir: async function (p: any, opts: any): Promise<any> { return fs.readdirSync(p, opts); },
        stat: async function (p: any): Promise<any> { return fs.statSync(p); },
        lstat: async function (p: any): Promise<any> { return fs.lstatSync(p); },
        unlink: async function (p: any): Promise<void> { fs.unlinkSync(p); },
        rm: async function (p: any, opts: any): Promise<void> { fs.rmSync(p, opts); },
        rmdir: async function (p: any, opts: any): Promise<void> { fs.rmdirSync(p, opts); },
        rename: async function (a: any, b: any): Promise<void> { fs.renameSync(a, b); },
        realpath: async function (p: any): Promise<string> { return fs.realpathSync(p); },
        access: async function (p: any, m: any): Promise<void> { fs.accessSync(p, m); },
    };
    // 回调式 API：以同步实现为底，回调放到 nextTick（Node 的异步契约）。
    function nodeCallback(fn: any, self: any): any {
        return function (a?: any, b?: any, c?: any, d?: any, e?: any, f?: any): void {
            const args = Array.prototype.slice.call(arguments);
            const cb = args.pop();
            if (typeof cb !== "function") return;
            g.process.nextTick(function (): void {
                try { cb(null, fn.apply(self, args)); }
                catch (err) { cb(err); }
            });
        };
    }
    fs.stat = nodeCallback(fs.statSync, fs);
    fs.lstat = nodeCallback(fs.lstatSync, fs);
    fs.readFile = nodeCallback(fs.readFileSync, fs);
    fs.writeFile = nodeCallback(fs.writeFileSync, fs);
    fs.appendFile = nodeCallback(fs.appendFileSync, fs);
    fs.mkdir = nodeCallback(fs.mkdirSync, fs);
    fs.readdir = nodeCallback(fs.readdirSync, fs);
    fs.unlink = nodeCallback(fs.unlinkSync, fs);
    fs.rmdir = nodeCallback(fs.rmdirSync, fs);
    fs.rm = nodeCallback(fs.rmSync, fs);
    fs.rename = nodeCallback(fs.renameSync, fs);
    fs.realpath = nodeCallback(fs.realpathSync, fs);
    fs.access = nodeCallback(fs.accessSync, fs);
    fs.open = nodeCallback(fs.openSync, fs);
    fs.close = nodeCallback(fs.closeSync, fs);
    fs.read = function (fd: number, buffer: any, offset: any, length: any, position: any, cb: any): void {
        const args = Array.prototype.slice.call(arguments);
        const done = args.pop();
        if (typeof done !== "function") return;
        g.process.nextTick(function (): void {
            try { done(null, fs.readSync.apply(fs, args), buffer); }
            catch (err) { done(err); }
        });
    };
    fs.write = function (fd: number, buffer: any, offset: any, length: any, position: any, cb: any): void {
        const args = Array.prototype.slice.call(arguments);
        const done = args.pop();
        if (typeof done !== "function") return;
        g.process.nextTick(function (): void {
            try { done(null, fs.writeSync.apply(fs, args), buffer); }
            catch (err) { done(err); }
        });
    };
    g.__nodeBuiltins.fs = fs;
    g.__nodeBuiltins["fs/promises"] = fs.promises;
}

// ── stream（Node 形状的最小实现）────────────────────────────────────────
if (!g.__nodeBuiltins.stream) {
    function mixEvents(proto: any): void {
        proto.on = function (name: string, fn: any): any { (this._events[name] = this._events[name] || []).push(fn); return this; };
        proto.addListener = proto.on;
        proto.once = function (name: string, fn: any): any {
            const self = this;
            function wrap(...args: any[]): void { self.off(name, wrap); fn.apply(self, args); }
            return this.on(name, wrap);
        };
        proto.off = function (name: string, fn: any): any {
            const list = this._events[name] || [];
            this._events[name] = list.filter(function (x: any): boolean { return x !== fn; });
            return this;
        };
        proto.removeListener = proto.off;
        proto.emit = function (name: string, ...args: any[]): boolean {
            const list = (this._events[name] || []).slice();
            for (let i = 0; i < list.length; i++) list[i].apply(this, args);
            if (name === "error" && list.length === 0) throw (args[0] || new Error("stream error"));
            return list.length > 0;
        };
    }
    function initStream(self: any, opts: any): void {
        self._events = {};
        self._buffer = [];
        self._ended = false;
        self._flowing = false;
        self._destroyed = false;
        self._readFn = (opts && opts.read) || function (): void {};
        self.readableObjectMode = false;
        self.writableObjectMode = false;
    }

    function Readable(opts?: any) { initStream(this, opts); }
    mixEvents(Readable.prototype);
    Readable.prototype.push = function (chunk: any): boolean {
        if (chunk === null) {
            this._ended = true;
            // Node 的 end 是异步事件；同步发会让 pipe 的 end 监听来不及挂上。
            const self = this;
            g.process.nextTick(function (): void { self.emit("end"); });
            return false;
        }
        this._buffer.push(chunk);
        if (this._flowing) this._drain();
        return true;
    };
    Readable.prototype._drain = function (): void {
        if (this._draining) return;
        this._draining = true;
        try {
            while (this._flowing) {
                while (this._buffer.length) this.emit("data", this._buffer.shift());
                if (this._ended) break;
                this._readFn();
                if (!this._buffer.length) break;
            }
        } finally {
            this._draining = false;
        }
    };
    Readable.prototype.read = function (): any {
        if (!this._buffer.length && !this._ended) this._readFn();
        return this._buffer.length ? this._buffer.shift() : null;
    };
    const readableOn = Readable.prototype.on;
    Readable.prototype.on = function (name: string, fn: any): any {
        const r = readableOn.call(this, name, fn);
        if (name === "data") { this._flowing = true; this._drain(); }
        return r;
    };
    Readable.prototype.pipe = function (dest: any): any {
        this.on("end", function (): void { dest.end(); });
        this.on("data", function (c: any): void { dest.write(c); });
        return dest;
    };
    Readable.prototype.resume = function (): any { this._flowing = true; this._drain(); return this; };
    Readable.prototype.pause = function (): any { this._flowing = false; return this; };
    Readable.prototype.destroy = function (err?: any): any {
        this._destroyed = true;
        if (err) this.emit("error", err);
        this.emit("close");
        return this;
    };
    Readable.prototype.setEncoding = function (): any { return this; };
    Readable.prototype.isPaused = function (): boolean { return !this._flowing; };
    const asyncIterSym = typeof Symbol === "function" && (Symbol as any).asyncIterator;
    if (asyncIterSym) {
        Readable.prototype[asyncIterSym] = function (): any {
            const self = this;
            const queue: any[] = [];
            let ended = false;
            let error: any = null;
            let notify: any = null;
            function wake(): void { if (notify) { const n = notify; notify = null; n(); } }
            self.on("data", function (c: any): void { queue.push(c); wake(); });
            self.on("end", function (): void { ended = true; wake(); });
            self.on("error", function (e: any): void { error = e; wake(); });
            return {
                next: function (): any {
                    return new Promise(function (res: any, rej: any): void {
                        function step(): void {
                            if (queue.length) return res({ value: queue.shift(), done: false });
                            if (error) return rej(error);
                            if (ended) return res({ value: undefined, done: true });
                            notify = step;
                        }
                        step();
                    });
                },
            };
        };
    }
    Readable.fromWeb = function (webStream: any): any {
        const r = new Readable({ read: function (): void {} });
        const reader = webStream.getReader();
        function pump(): void {
            reader.read().then(function (res: any): void {
                if (res.done) { r.push(null); return; }
                r.push(res.value);
                pump();
            }, function (e: any): void { r.emit("error", e); });
        }
        pump();
        return r;
    };
    Readable.toWeb = function (r: any): any {
        return new g.ReadableStream({
            start: function (c: any): void {
                r.on("data", function (chunk: any): void { c.enqueue(new Uint8Array(chunk)); });
                r.on("end", function (): void { c.close(); });
                r.on("error", function (e: any): void { c.error(e); });
            }
        });
    };
    Readable.from = function (items: any): any {
        const list = Array.isArray(items) ? items.slice() : [items];
        return new Readable({ read: function (): void { this.push(list.length ? list.shift() : null); } });
    };

    function Writable(opts?: any) {
        this._events = {};
        this._writeFn = (opts && opts.write) || function (c: any, e: any, cb: any): void { cb(); };
    }
    mixEvents(Writable.prototype);
    Writable.prototype.write = function (chunk: any, enc?: any, cb?: any): boolean {
        const self = this;
        this._writeFn(chunk, enc || "utf8", function (err?: any): void {
            if (err) self.emit("error", err);
            if (typeof enc === "function") enc();
            else if (cb) cb();
        });
        return true;
    };
    Writable.prototype.end = function (chunk?: any, enc?: any, cb?: any): any {
        if (chunk !== undefined && chunk !== null) this.write(chunk, enc);
        this.emit("finish");
        if (typeof cb === "function") cb();
        return this;
    };
    Writable.prototype.cork = function (): void {};
    Writable.prototype.uncork = function (): void {};
    Writable.prototype.destroy = Readable.prototype.destroy;

    function Transform(opts?: any) {
        Readable.call(this, opts);
        this._transformFn = (opts && opts.transform) || function (c: any, e: any, cb: any): void { cb(null, c); };
        this._flushFn = opts && opts.flush;
    }
    Transform.prototype = Object.create(Readable.prototype);
    Transform.prototype.constructor = Transform;
    Transform.prototype.write = function (chunk: any, enc?: any, cb?: any): boolean {
        const self = this;
        this._transformFn(chunk, enc || "utf8", function (err: any, out: any): void {
            if (err) self.emit("error", err);
            else if (out !== undefined && out !== null) self.push(out);
            if (typeof cb === "function") cb();
        });
        return true;
    };
    Transform.prototype.end = function (chunk?: any, enc?: any, cb?: any): any {
        if (chunk !== undefined && chunk !== null) this.write(chunk, enc);
        const self = this;
        if (this._flushFn) {
            this._flushFn(function (err: any, out: any): void {
                if (err) self.emit("error", err);
                else if (out !== undefined && out !== null) self.push(out);
                self.push(null);
            });
        } else {
            this.push(null);
        }
        if (typeof cb === "function") cb();
        return this;
    };
    Transform.prototype.flush = function (): any { return this; };
    function PassThrough(opts?: any) { Transform.call(this, opts); }
    PassThrough.prototype = Object.create(Transform.prototype);
    PassThrough.prototype.constructor = PassThrough;
    function Duplex(opts?: any) { Transform.call(this, opts); }
    Duplex.prototype = Object.create(Transform.prototype);
    Duplex.prototype.constructor = Duplex;

    function pipeline(...args: any[]): any {
        const cb = typeof args[args.length - 1] === "function" ? args.pop() : function (): void {};
        const list = args;
        for (let i = 0; i < list.length - 1; i++) list[i].pipe(list[i + 1]);
        const end = list[list.length - 1];
        let called = false;
        function done(err?: any): void { if (!called) { called = true; cb(err); } }
        end.on("finish", function (): void { done(); });
        end.on("end", function (): void { done(); });
        end.on("error", function (e: any): void { done(e); });
        return end;
    }
    function finished(s: any, cb: any): void {
        let called = false;
        function done(err?: any): void { if (!called) { called = true; cb(err); } }
        s.on("end", function (): void { done(); });
        s.on("finish", function (): void { done(); });
        s.on("error", function (e: any): void { done(e); });
    }
    // Node 的 require("stream") 返回 Stream 构造器本身（带 Readable 等属性），
    // 不是普通对象；send 等库会 util.inherits(X, require("stream"))。
    const streamMod: any = Readable;
    streamMod.Readable = Readable;
    streamMod.Writable = Writable;
    streamMod.Duplex = Duplex;
    streamMod.Transform = Transform;
    streamMod.PassThrough = PassThrough;
    streamMod.Stream = Readable;
    streamMod.pipeline = pipeline;
    streamMod.finished = finished;
    streamMod.promises = {
        pipeline: function (...args: any[]): any {
            return new Promise(function (res: any, rej: any): void {
                pipeline.apply(null, args.concat([function (e?: any): void { if (e) rej(e); else res(); }]));
            });
        },
        finished: function (s: any): any {
            return new Promise(function (res: any, rej: any): void { finished(s, function (e?: any): void { if (e) rej(e); else res(); }); });
        },
    };
    registerBuiltin("stream", streamMod);
    registerBuiltin("stream/promises", streamMod.promises);
    registerBuiltin("stream/web", { ReadableStream: g.ReadableStream, WritableStream: g.WritableStream,
        TransformStream: g.TransformStream, TextEncoderStream: g.TextEncoderStream, TextDecoderStream: g.TextDecoderStream });
}

// ── http / https / net / tls ─────────────────────────────────────────────
if (!g.__nodeBuiltins.http) {
    function toBytes(chunk: any, enc?: any): Uint8Array {
        if (typeof chunk === "string") return String(enc) === "latin1" ? latin1Encode(chunk) : utf8Encode(chunk);
        if (chunk instanceof Uint8Array) return chunk;
        if (chunk instanceof ArrayBuffer) return new Uint8Array(chunk);
        return utf8Encode(String(chunk));
    }
    function concatBytes(chunks: any[]): Uint8Array {
        let n = 0;
        for (let i = 0; i < chunks.length; i++) n += chunks[i].length;
        const out = new Uint8Array(n);
        let at = 0;
        for (let i = 0; i < chunks.length; i++) { out.set(chunks[i], at); at += chunks[i].length; }
        return out;
    }
    function incomingMessage(requestObj: any): any {
        const req: any = new g.EventEmitter();
        req.method = requestObj.method;
        req.url = requestObj.url;
        req.httpVersion = "1.1";
        req.httpVersionMajor = 1;
        req.httpVersionMinor = 1;
        // Node 的 IncomingMessage.headers 是带 Object.prototype 的普通对象；
        // qzjs 解析器出于安全给的是 null-prototype 对象，兼容层在这里转换。
        req.headers = {};
        req.rawHeaders = [];
        if (requestObj.headers) {
            for (const k in requestObj.headers) {
                req.headers[k] = requestObj.headers[k];
                req.rawHeaders.push(k, requestObj.headers[k]);
            }
        }
        // 兼容层目前没有真正的流式压缩（zlib 入口是形状），不向 Next 宣告可压缩，
        // 避免返回带 Content-Encoding 但没有压缩的响应。
        if (req.headers["accept-encoding"]) req.headers["accept-encoding"] = "identity";
        req.complete = false;
        req.socket = { remoteAddress: "127.0.0.1", remoteFamily: "IPv4",
            destroy: function (): void {}, setTimeout: function (): any { return this; }, on: function (): any { return this; } };
        req.connection = req.socket;
        req.setEncoding = function (): any { return req; };
        req.pause = function (): any { return req; };
        req.resume = function (): any { return req; };
        req.destroy = function (): void { req.emit("close"); };
        g.process.nextTick(function (): void {
            const body = requestObj.body;
            if (!body) { req.complete = true; req.emit("end"); return; }
            const reader = body.getReader();
            function pump(): void {
                reader.read().then(function (r: any): void {
                    if (r.done) { req.complete = true; req.emit("end"); return; }
                    req.emit("data", g.__qzBuffer.from(r.value));
                    pump();
                }, function (e: any): void { req.emit("error", e); });
            }
            pump();
        });
        return req;
    }
    function serverResponse(done: any): any {
        const res: any = new g.EventEmitter();
        res.statusCode = 200;
        res.statusMessage = "";
        res.headersSent = false;
        res.finished = false;
        res._headers = {};
        res._chunks = [];
        let sent = false;
        res.setHeader = function (k: string, v: any): any { res._headers[String(k).toLowerCase()] = v; return res; };
        res.appendHeader = function (k: string, v: any): any {
            const name = String(k).toLowerCase();
            const cur = res._headers[name];
            if (cur === undefined) res._headers[name] = v;
            else if (Array.isArray(cur)) cur.push(v);
            else res._headers[name] = [cur, v];
            return res;
        };
        res.getHeader = function (k: string): any { return res._headers[String(k).toLowerCase()]; };
        res.getHeaders = function (): any { return res._headers; };
        res.getHeaderNames = function (): any { return Object.keys(res._headers); };
        res.hasHeader = function (k: string): boolean { return Object.prototype.hasOwnProperty.call(res._headers, String(k).toLowerCase()); };
        res.removeHeader = function (k: string): void { delete res._headers[String(k).toLowerCase()]; };
        res.writeHead = function (status: number, msg?: any, headers?: any): any {
            res.statusCode = status;
            if (typeof msg === "string") res.statusMessage = msg;
            else if (msg) headers = msg;
            if (headers) for (const k in headers) res.setHeader(k, headers[k]);
            res.headersSent = true;
            return res;
        };
        res.flushHeaders = function (): void { res.headersSent = true; };
        res.write = function (chunk: any, enc?: any, cb?: any): boolean {
            if (chunk !== undefined && chunk !== null) res._chunks.push(toBytes(chunk, enc));
            if (typeof enc === "function") enc();
            else if (cb) cb();
            return true;
        };
        res.end = function (chunk?: any, enc?: any, cb?: any): any {
            if (chunk !== undefined && chunk !== null) res.write(chunk, enc);
            res.finished = true;
            if (!sent) {
                sent = true;
                done({ status: res.statusCode, statusText: res.statusMessage, headers: res._headers, _body: concatBytes(res._chunks) });
            }
            res.emit("finish");
            res.emit("close");
            if (typeof cb === "function") cb();
            return res;
        };
        res.writeContinue = function (): void {};
        // Node 内部方法：compression 等中间件在首次写入时调用。
        res._implicitHeader = function (): void { res.writeHead(res.statusCode, res.statusMessage); };
        return res;
    }
    function Agent(opts?: any) {
        this.options = opts || {};
        this.keepAlive = !!(opts && opts.keepAlive);
        this.maxSockets = (opts && opts.maxSockets) || Infinity;
    }
    Agent.prototype.destroy = function (): void {};
    function createServer(opts: any, listener?: any): any {
        if (typeof opts === "function") { listener = opts; opts = {}; }
        const server: any = new g.EventEmitter();
        server.keepAliveTimeout = 5000;
        server.headersTimeout = 60000;
        server.requestTimeout = 300000;
        server.timeout = 0;
        server.maxHeadersCount = 2000;
        server._address = { address: "0.0.0.0", family: "IPv4", port: 0 };
        server._tls = null;
        server._serve = null;
        server.listen = function (port: number, host?: any, cb?: any): any {
            if (typeof host === "function") { cb = host; host = undefined; }
            const hostname = host || "0.0.0.0";
            server._address = { address: hostname, family: "IPv4", port: port };
            const options: any = { port: port, hostname: hostname };
            if (server._tls) options.tls = server._tls;
            try {
                server._serve = g.serve(options, function (requestObj: any): any {
                    return new Promise(function (resolve: any): void {
                        const req = incomingMessage(requestObj);
                        const res = serverResponse(resolve);
                        try {
                            if (listener) listener(req, res);
                            else server.emit("request", req, res);
                        } catch (e) {
                            if (!res.headersSent) res.statusCode = 500;
                            res.end(String((e && e.message) || e));
                        }
                    });
                });
            } catch (e) {
                g.process.nextTick(function (): void { server.emit("error", e); });
                return server;
            }
            g.process.nextTick(function (): void { server.emit("listening"); if (cb) cb(); });
            return server;
        };
        server.address = function (): any { return server._address; };
        server.close = function (cb?: any): any {
            if (server._serve && server._serve.close) server._serve.close();
            if (cb) cb();
            server.emit("close");
            return server;
        };
        server.setTimeout = function (): any { return server; };
        server.ref = function (): any { return server; };
        server.unref = function (): any { return server; };
        server.getConnections = function (cb: any): void { cb(null, 0); };
        return server;
    }
    function request(url: any, opts: any, cb?: any): any {
        if (typeof opts === "function") { cb = opts; opts = {}; }
        const req: any = new g.EventEmitter();
        const chunks: any[] = [];
        req.write = function (c: any): boolean { chunks.push(toBytes(c)); return true; };
        req.setHeader = function (): any { return req; };
        req.getHeader = function (): any { return undefined; };
        req.removeHeader = function (): void {};
        req.abort = req.destroy = function (): void { req.emit("abort"); };
        req.end = function (body?: any): void {
            if (body !== undefined && body !== null) req.write(body);
            const payload = concatBytes(chunks);
            const o: any = { method: (opts && opts.method) || "GET", headers: (opts && opts.headers) || {} };
            if (payload.length) o.body = payload;
            globalThis.fetch(String(url), o).then(function (r: any): void {
                const res: any = new g.EventEmitter();
                res.statusCode = r.status;
                res.statusMessage = r.statusText;
                res.headers = {};
                r.headers.forEach(function (val: any, key: any): void { res.headers[key] = val; });
                res.pipe = function (dest: any): any {
                    res.on("data", function (c: any): void { dest.write(c); });
                    res.on("end", function (): void { dest.end(); });
                    return dest;
                };
                if (cb) cb(res);
                r.arrayBuffer().then(function (ab: any): void {
                    if (ab.byteLength) res.emit("data", g.__qzBuffer.from(new Uint8Array(ab)));
                    res.emit("end");
                }, function (e: any): void { res.emit("error", e); });
            }, function (e: any): void { req.emit("error", e); });
        };
        return req;
    }
    function get(url: any, opts: any, cb?: any): any { const r = request(url, opts, cb); r.end(); return r; }
    const httpMod: any = {
        createServer: createServer, Agent: Agent, globalAgent: new Agent({ keepAlive: true }),
        request: request, get: get, maxHeaderSize: 16384,
        STATUS_CODES: { 200: "OK", 201: "Created", 204: "No Content", 301: "Moved Permanently",
            302: "Found", 304: "Not Modified", 307: "Temporary Redirect", 308: "Permanent Redirect",
            400: "Bad Request", 401: "Unauthorized", 403: "Forbidden", 404: "Not Found",
            405: "Method Not Allowed", 409: "Conflict", 413: "Payload Too Large",
            429: "Too Many Requests", 500: "Internal Server Error", 502: "Bad Gateway",
            503: "Service Unavailable" },
        METHODS: ["GET", "POST", "PUT", "PATCH", "DELETE", "HEAD", "OPTIONS"],
    };
    registerBuiltin("http", httpMod);
    const httpsMod: any = {
        createServer: function (opts: any, listener?: any): any {
            const s = createServer(listener);
            s._tls = opts && (opts.key || opts.cert) ? opts : null;
            return s;
        },
        Agent: Agent, globalAgent: new Agent({ keepAlive: true }),
        request: request, get: get,
    };
    registerBuiltin("https", httpsMod);
    registerBuiltin("net", {
        isIP: function (s: string): number {
            return /^\d+\.\d+\.\d+\.\d+$/.test(s) ? 4 : (s.indexOf(":") >= 0 ? 6 : 0);
        },
        Socket: function () {
            const s: any = new g.EventEmitter();
            s.destroy = function (): void {};
            s.setTimeout = function (): any { return s; };
            s.write = function (): boolean { return true; };
            s.end = function (): void {};
            return s;
        },
        createServer: function (): any { throw new Error("net.createServer is not supported (node-compat)"); },
    });
    registerBuiltin("tls", {
        connect: function (): any { throw new Error("tls.connect is not supported (node-compat)"); },
        createServer: function (): any { throw new Error("tls.createServer is not supported (node-compat)"); },
    });
    registerBuiltin("constants", { F_OK: 0, R_OK: 4, W_OK: 2, X_OK: 1, O_RDONLY: 0, O_WRONLY: 1, O_RDWR: 2 });
    registerBuiltin("child_process", {
        spawn: function (): any { throw new Error("child_process.spawn is not supported (node-compat)"); },
        spawnSync: function (): any { throw new Error("child_process.spawnSync is not supported (node-compat)"); },
        exec: function (): any { throw new Error("child_process.exec is not supported (node-compat)"); },
        execSync: function (): any { throw new Error("child_process.execSync is not supported (node-compat)"); },
        execFile: function (): any { throw new Error("child_process.execFile is not supported (node-compat)"); },
        execFileSync: function (): any { throw new Error("child_process.execFileSync is not supported (node-compat)"); },
        fork: function (): any { throw new Error("child_process.fork is not supported (node-compat)"); },
    });
    // v8 的堆统计按契约不提供真实数据；只给形状，内存监控读到 0。
    registerBuiltin("v8", {
        getHeapStatistics: function (): any {
            return { total_heap_size: 0, total_heap_size_executable: 0, total_physical_size: 0,
                total_available_size: 0, used_heap_size: 0, heap_size_limit: 0,
                malloced_memory: 0, peak_malloced_memory: 0, does_zap_garbage: 0, number_of_native_contexts: 0, number_of_detached_contexts: 0 };
        },
        getHeapSpaceStatistics: function (): any[] { return []; },
        setFlagsFromString: function (): void {},
        serialize: function (v: any): any { return g.__qzBuffer.from(JSON.stringify(v)); },
        deserialize: function (b: any): any { return JSON.parse(g.__qzBuffer.from(b).toString()); },
    });
    registerBuiltin("tty", {
        isatty: function (): boolean { return false; },
        ReadStream: function () {},
        WriteStream: function () {},
    });
    // vm：只给宿主 eval 的最小形状；V8 专属行为按契约不支持。
    registerBuiltin("vm", {
        runInThisContext: function (code: any): any { return (0, eval)(String(code)); },
        runInNewContext: function (code: any): any { return (0, eval)(String(code)); },
        runInContext: function (code: any): any { return (0, eval)(String(code)); },
        createContext: function (sandbox?: any): any { return sandbox || {}; },
        isContext: function (): boolean { return false; },
        compileFunction: function (code: any, params: any, options: any): any {
            return new Function((params || []).join(","), String(code));
        },
        Script: function (code: any) {
            this.runInThisContext = function (): any { return (0, eval)(String(code)); };
            this.runInNewContext = function (): any { return (0, eval)(String(code)); };
        },
    });
    registerBuiltin("timers/promises", {
        setImmediate: function (v?: any): any { return new Promise(function (res: any): void { setTimeout(function (): void { res(v); }, 0); }); },
        setTimeout: function (ms: number, v?: any): any { return new Promise(function (res: any): void { setTimeout(function (): void { res(v); }, ms); }); },
    });
    registerBuiltin("querystring", {        parse: function (s: any): any {
            const out: any = {};
            const str = String(s || "").replace(/^\?/, "");
            if (!str) return out;
            const parts = str.split("&");
            for (let i = 0; i < parts.length; i++) {
                if (!parts[i]) continue;
                const eq = parts[i].indexOf("=");
                const k = decodeURIComponent((eq < 0 ? parts[i] : parts[i].slice(0, eq)).replace(/\+/g, " "));
                const v = eq < 0 ? "" : decodeURIComponent(parts[i].slice(eq + 1).replace(/\+/g, " "));
                if (out[k] === undefined) out[k] = v;
                else if (Array.isArray(out[k])) out[k].push(v);
                else out[k] = [out[k], v];
            }
            return out;
        },
        stringify: function (obj: any): string {
            const parts: string[] = [];
            for (const k in obj) {
                const v = obj[k];
                if (v === undefined) continue;
                const vals = Array.isArray(v) ? v : [v];
                for (let i = 0; i < vals.length; i++) parts.push(encodeURIComponent(k) + "=" + encodeURIComponent(String(vals[i])));
            }
            return parts.join("&");
        },
        escape: function (s: any): string { return encodeURIComponent(String(s)); },
        unescape: function (s: any): string { return decodeURIComponent(String(s)); },
    });
    registerBuiltin("dns", {
        lookup: function (host: any, opts: any, cb: any): void {
            if (typeof opts === "function") { cb = opts; }
            cb(null, "127.0.0.1", 4);
        },
        resolve: function (host: any, cb: any): void { cb(null, ["127.0.0.1"]); },
        resolve4: function (host: any, cb: any): void { cb(null, ["127.0.0.1"]); },
    });
    registerBuiltin("dns/promises", {
        lookup: function (): any { return Promise.resolve({ address: "127.0.0.1", family: 4 }); },
        resolve: function (): any { return Promise.resolve(["127.0.0.1"]); },
        resolve4: function (): any { return Promise.resolve(["127.0.0.1"]); },
    });
    // zlib：同步压缩不在 qzjs 公开面内，模块形状保留、调用时响亮失败；
    // 异步/流式入口先退化为透传，等真正被调用时再补。
    const zlibNotSupported = function (name: string): any {
        return function (): any { throw new Error("zlib." + name + " is not supported (node-compat)"); };
    };
    registerBuiltin("zlib", {
        constants: { Z_NO_FLUSH: 0, Z_SYNC_FLUSH: 2, Z_FINISH: 4, Z_DEFAULT_COMPRESSION: -1, Z_OK: 0, Z_STREAM_END: 1 },
        deflateSync: zlibNotSupported("deflateSync"), inflateSync: zlibNotSupported("inflateSync"),
        gzipSync: zlibNotSupported("gzipSync"), gunzipSync: zlibNotSupported("gunzipSync"),
        brotliCompressSync: zlibNotSupported("brotliCompressSync"), brotliDecompressSync: zlibNotSupported("brotliDecompressSync"),
        createGzip: function (): any { return new g.__nodeBuiltins.stream.PassThrough(); },
        createGunzip: function (): any { return new g.__nodeBuiltins.stream.PassThrough(); },
        createDeflate: function (): any { return new g.__nodeBuiltins.stream.PassThrough(); },
        createInflate: function (): any { return new g.__nodeBuiltins.stream.PassThrough(); },
        deflate: function (b: any, cb: any): void { cb(null, b); },
        inflate: function (b: any, cb: any): void { cb(null, b); },
        gzip: function (b: any, cb: any): void { cb(null, b); },
        gunzip: function (b: any, cb: any): void { cb(null, b); },
    });
    // inspector 按契约不支持：url() 返回 undefined 表示未附加调试器。
    registerBuiltin("inspector", {
        url: function (): any { return undefined; },
        open: function (): void {},
        close: function (): void {},
        Session: function () {
            this.connect = function (): void {};
            this.disconnect = function (): void {};
            this.post = function (): void {};
            this.on = function (): any { return this; };
            this.once = function (): any { return this; };
        },
    });
    // AsyncLocalStorage：上下文由引擎跨 promise reaction 传播
    // （qzjs.asyncContext）。宿主没有该能力时退化为单 store 近似。
    const asyncCtxApi: any = g.qzjs && g.qzjs.asyncContext;
    let alsSeq = 0;
    function cloneCtx(ctx: any): any {
        const out: any = {};
        if (ctx) for (const k in ctx) out[k] = ctx[k];
        return out;
    }
    function AsyncLocalStorage(this: any) {
        this._id = "als" + (++alsSeq);
        this._store = undefined;
    }
    AsyncLocalStorage.prototype.getStore = function (): any {
        if (asyncCtxApi) {
            const ctx = asyncCtxApi.get();
            return ctx ? ctx[this._id] : undefined;
        }
        return this._store;
    };
    AsyncLocalStorage.prototype.run = function (store: any, cb: any, ...args: any[]): any {
        if (asyncCtxApi) {
            const prev = asyncCtxApi.get();
            const next = cloneCtx(prev);
            next[this._id] = store;
            asyncCtxApi.set(next);
            try { return cb.apply(undefined, args); }
            finally { asyncCtxApi.set(prev); }
        }
        const prev = this._store;
        this._store = store;
        try { return cb.apply(undefined, args); }
        finally { this._store = prev; }
    };
    AsyncLocalStorage.prototype.enterWith = function (store: any): void {
        if (asyncCtxApi) {
            const next = cloneCtx(asyncCtxApi.get());
            next[this._id] = store;
            asyncCtxApi.set(next);
            return;
        }
        this._store = store;
    };
    AsyncLocalStorage.prototype.exit = function (cb: any, ...args: any[]): any {
        if (asyncCtxApi) {
            const prev = asyncCtxApi.get();
            const next = cloneCtx(prev);
            delete next[this._id];
            asyncCtxApi.set(next);
            try { return cb.apply(undefined, args); }
            finally { asyncCtxApi.set(prev); }
        }
        const prev = this._store;
        this._store = undefined;
        try { return cb.apply(undefined, args); } finally { this._store = prev; }
    };
    AsyncLocalStorage.prototype.disable = function (): void {
        if (asyncCtxApi) {
            const next = cloneCtx(asyncCtxApi.get());
            delete next[this._id];
            asyncCtxApi.set(next);
            return;
        }
        this._store = undefined;
    };
    AsyncLocalStorage.bind = function (fn: any): any {
        if (!asyncCtxApi) return fn;
        const ctx = asyncCtxApi.get();
        return function (this: any): any {
            const prev = asyncCtxApi.get();
            asyncCtxApi.set(ctx);
            try { return fn.apply(this, arguments); }
            finally { asyncCtxApi.set(prev); }
        };
    };
    AsyncLocalStorage.snapshot = function (): any {
        if (!asyncCtxApi) {
            return function (fn: any): any {
                const args = Array.prototype.slice.call(arguments, 1);
                return fn.apply(undefined, args);
            };
        }
        const ctx = asyncCtxApi.get();
        return function (fn: any): any {
            const prev = asyncCtxApi.get();
            asyncCtxApi.set(ctx);
            try { return fn.apply(undefined, Array.prototype.slice.call(arguments, 1)); }
            finally { asyncCtxApi.set(prev); }
        };
    };
    function AsyncResource(type: string) { this.type = type; }
    AsyncResource.prototype.runInAsyncScope = function (fn: any, thisArg: any, ...args: any[]): any { return fn.apply(thisArg, args); };
    registerBuiltin("async_hooks", {
        AsyncLocalStorage: AsyncLocalStorage,
        AsyncResource: AsyncResource,
        createHook: function (): any { return { enable: function (): void {}, disable: function (): void {} }; },
        executionAsyncId: function (): number { return 0; },
        triggerAsyncId: function (): number { return 0; },
        executionAsyncResource: function (): any { return {}; },
    });
}

// OpenTelemetry：Next 把 @opentelemetry/api 打成可选依赖。没有真实导出时给
// no-op 形状，保证 tracing 代码可以调用而不改变行为。
function NoopTracerProvider() {}
const otelNoop: any = {
    trace: {
        getTracer: function (): any {
            return {
                startSpan: function (): any { return otelNoop.trace._span; },
                startActiveSpan: function (name: any, opts: any, ctx: any, fn: any): any {
                    const cb = typeof ctx === "function" ? ctx : fn;
                    return cb ? cb(otelNoop.trace._span) : otelNoop.trace._span;
                },
            };
        },
        getActiveSpan: function (): any { return undefined; },
        getSpan: function (): any { return undefined; },
        getSpanContext: function (): any { return undefined; },
        isSpanContextValid: function (): boolean { return false; },
        getTracerProvider: function (): any { return { getDelegate: function (): any { return new NoopTracerProvider(); } }; },
        setSpan: function (ctx: any): any { return ctx; },
        deleteSpan: function (ctx: any): any { return ctx; },
        _span: { end: function (): void {}, setAttribute: function (): void {}, setStatus: function (): void {},
            recordException: function (): void {}, addEvent: function (): void {},
            isRecording: function (): boolean { return false; },
            spanContext: function (): any { return { traceId: "", spanId: "", traceFlags: 0 }; } },
    },
    context: {
        active: function (): any {
            return { getValue: function (): any { return undefined; },
                setValue: function (): any { return this; },
                deleteValue: function (): any { return this; } };
        },
        with: function (ctx: any, fn: any): any { return fn(); },
        bind: function (ctx: any, fn: any): any { return fn; },
    },
    propagation: { inject: function (): void {}, extract: function (): any { return {}; } },
    SpanStatusCode: { UNSET: 0, OK: 1, ERROR: 2 },
    SpanKind: { INTERNAL: 0, SERVER: 1, CLIENT: 2, PRODUCER: 3, CONSUMER: 4 },
    ROOT_CONTEXT: {},
    createContextKey: function (name: string): any { return { name: name }; },
    diag: { error: function (): void {}, warn: function (): void {}, debug: function (): void {}, info: function (): void {} },
};
registerBuiltin("next/dist/compiled/@opentelemetry/api", otelNoop);
registerBuiltin("@opentelemetry/api", otelNoop);

// 最小 require：只解析兼容层注册的内建模块。文件/包加载器属于模块系统，
// 需要时由调用方的模块系统安装（文件与包解析不属于这一层）。
if (!g.require) {
    g.require = function (spec: any): any {
        const name = String(spec).replace(/^node:/, "");
        if (g.__nodeBuiltins && g.__nodeBuiltins[name]) return g.__nodeBuiltins[name];
        const e: any = new Error("Cannot find module '" + spec + "'");
        e.code = "MODULE_NOT_FOUND";
        throw e;
    };
    g.require.resolve = function (spec: any): any { return String(spec); };
    g.require.cache = {};
}

// V8 CallSite 形状补全：QuickJS 的 call site 少了 depd 等库直接调用的方法。
(function (): void {
    const probe: any = {};
    const saved = Error.prepareStackTrace;
    const savedLimit = Error.stackTraceLimit;
    try {
        Error.prepareStackTrace = function (e: any, frames: any): any { return frames; };
        Error.stackTraceLimit = 10;
        Error.captureStackTrace(probe);
        const frames = probe.stack;
        if (frames && frames.length && frames[0]) {
            const proto = Object.getPrototypeOf(frames[0]);
            if (proto && proto !== Object.prototype) {
                const missing: any = {
                    isEval: function (): boolean { return false; },
                    getEvalOrigin: function (): string { return this.getFileName ? this.getFileName() : "<anonymous>"; },
                    getFunctionName: function (): string { return ""; },
                    getTypeName: function (): any { return null; },
                    getMethodName: function (): any { return null; },
                    getThis: function (): any { return undefined; },
                    isNative: function (): boolean { return false; },
                    isToplevel: function (): boolean { return false; },
                    isConstructor: function (): boolean { return false; },
                    isAsync: function (): boolean { return false; },
                    isPromiseAll: function (): boolean { return false; },
                };
                for (const k in missing) if (!proto[k]) { try { proto[k] = missing[k]; } catch (e) {} }
            }
        }
    } catch (e) {
    } finally {
        Error.prepareStackTrace = saved;
        Error.stackTraceLimit = savedLimit;
    }
})();

export {};
