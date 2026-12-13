// Node.js API polyfill，用 qzjs 的 WinterTC 全局实现（qzc guest 缺的用纯 JS 补）。
// 约定：本模块不 new 任何"运行期才知道是否存在"的全局类（emitter 静态解析会拒绝），
// 只在缺失时把实现挂到 globalThis。
const g: any = globalThis;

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
        static from(value: any): Buffer {
            const bytes = typeof value === "string" ? utf8Encode(value) : new Uint8Array(value);
            const b = new Buffer(bytes.length);
            b.set(bytes);
            return b;
        }
        static alloc(n: number): Buffer { return new Buffer(n); }
        toString(): string { return utf8Decode(this); }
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
};
if (!g.path) g.path = path;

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
export {};
