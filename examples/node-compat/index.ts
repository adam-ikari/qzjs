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
};
if (!g.path) g.path = path;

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
const cryptoMod: any = {
    webcrypto: g.crypto,
    subtle: g.crypto.subtle,
    getRandomValues: function (arr: any): any { return g.crypto.getRandomValues(arr); },
    randomUUID: function (): string { return g.crypto.randomUUID(); },
    randomBytes: function (n: number): any {
        const b = new Uint8Array(n);
        if (typeof g.crypto.getRandomValues === "function") g.crypto.getRandomValues(b);
        else for (let i = 0; i < n; i++) b[i] = (Math.random() * 256) | 0;
        return g.Buffer.from(b);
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
if (!g.process.uptime) g.process.uptime = function (): number { return 0; };
if (!g.process.memoryUsage) g.process.memoryUsage = function (): any { return { rss: 0, heapTotal: 0, heapUsed: 0 }; };
if (!g.process.hrtime) g.process.hrtime = function (): any { const t = g.qzjs.hrtime ? g.qzjs.hrtime() : 0; return [Math.floor(t / 1e9), t % 1e9]; };
if (!g.process.emit) {
    g.process.on = function (): any { return this; };
    g.process.once = function (): any { return this; };
    g.process.off = function (): any { return this; };
    g.process.emit = function (): boolean { return false; };
    g.process.removeListener = function (): any { return this; };
}
if (!g.process.getuid) g.process.getuid = function (): number { return 1000; };
if (!g.process.getgid) g.process.getgid = function (): number { return 1000; };
if (!g.process.exitCode) g.process.exitCode = 0;


// ── fs ───────────────────────────────────────────────────────────────────
// 同步面建在 qzjs.fs 的 sync 原语上；相对路径先按兼容层的虚拟 cwd 解析
// （宿主进程的真实 cwd 与 process.cwd() 不是一回事）。
if (!g.__nodeBuiltins.fs) {
    const qfs: any = g.qzjs.fs;
    function abs(p: any): string { return path.isAbsolute(String(p)) ? String(p) : path.resolve(g.process.cwd(), String(p)); }
    function encOf(opts: any): string {
        return typeof opts === "string" ? opts : (opts && opts.encoding) || "";
    }
    function statsOf(info: any): any {
        return {
            size: info.size, mode: info.mode, mtimeMs: info.mtimeMs, mtime: new Date(info.mtimeMs),
            isFile: function (): boolean { return info.type === "file"; },
            isDirectory: function (): boolean { return info.type === "directory"; },
            isSymbolicLink: function (): boolean { return info.type === "symlink"; },
            isBlockDevice: function (): boolean { return false; },
            isCharacterDevice: function (): boolean { return false; },
            isFIFO: function (): boolean { return false; },
            isSocket: function (): boolean { return false; },
        };
    }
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
        constants: {
            F_OK: 0, R_OK: 4, W_OK: 2, X_OK: 1,
            O_RDONLY: 0, O_WRONLY: 1, O_RDWR: 2, O_CREAT: 64, O_EXCL: 128,
            O_TRUNC: 512, O_APPEND: 1024, O_SYNC: 1052672,
        },
        readFileSync: function (p: any, opts: any): any {
            const enc = encOf(opts);
            if (enc && enc !== "buffer") return qfs.readFileSync(abs(p));
            return Buffer.from(new Uint8Array(qfs.readFileBinarySync(abs(p))));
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
            const ee = new g.EventEmitter();
            let fd = -1;
            ee.write = function (chunk: any): boolean {
                if (fd < 0) fd = qfs.openSync(abs(p), (opts && opts.flags) || "w");
                fs.writeSync(fd, chunk);
                return true;
            };
            ee.end = function (chunk: any): void {
                if (chunk !== undefined) ee.write(chunk);
                if (fd >= 0) { qfs.closeSync(fd); fd = -1; }
                ee.emit("close");
            };
            ee.close = ee.end;
            return ee;
        },
        createReadStream: function (p: any): any {
            const ee = new g.EventEmitter();
            ee.read = function (): any { return qfs.readFileSync(abs(p)); };
            return ee;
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
    g.__nodeBuiltins.fs = fs;
    g.__nodeBuiltins["fs/promises"] = fs.promises;
}

export {};
