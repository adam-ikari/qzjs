// Node.js API polyfill，用 qzjs 的 WinterTC 全局实现（qzc guest 缺的用纯 JS 补）。
const g: any = globalThis;

if (!g.process) {
    g.process = {
        env: g.env || {}, platform: "linux", version: "v22.0.0", versions: { node: "22.0.0" },
        argv: ["qzjs", "/"], cwd: function () { return "/"; },
        nextTick: function (fn: any) { queueMicrotask(fn); },
        exit: function (code: number) { throw new Error("process.exit(" + (code || 0) + ")"); },
    };
}

if (!g.TextEncoder) {
    class TextEncoder {
        encode(input: string): Uint8Array {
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
    }
    g.TextEncoder = TextEncoder;
}
if (!g.TextDecoder) {
    class TextDecoder {
        decode(input?: Uint8Array): string {
            if (!input) return "";
            let out = "", i = 0;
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
    }
    g.TextDecoder = TextDecoder;
}

const _enc = new TextEncoder();
const _dec = new TextDecoder();
if (!g.Buffer) {
    class Buffer extends Uint8Array {
        static from(value: any): Buffer {
            const bytes = typeof value === "string" ? _enc.encode(value) : new Uint8Array(value);
            const b = new Buffer(bytes.length);
            b.set(bytes);
            return b;
        }
        static alloc(n: number): Buffer { return new Buffer(n); }
        toString(): string { return _dec.decode(this); }
    }
    g.Buffer = Buffer;
}

g.path = g.path || {
    sep: "/",
    join: function (...parts: string[]): string {
        let out = "";
        for (const part of parts) {
            if (!part) continue;
            out = out === "" ? part : (out.endsWith("/") ? out + (part.startsWith("/") ? part.slice(1) : part) : out + (part.startsWith("/") ? part : "/" + part));
        }
        return g.path.normalize(out);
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
    basename: function (p: string, ext?: string): string {
        const b = p.slice(p.lastIndexOf("/") + 1);
        return ext && b.endsWith(ext) ? b.slice(0, b.length - ext.length) : b;
    },
    extname: function (p: string): string {
        const b = g.path.basename(p);
        const i = b.lastIndexOf(".");
        return i <= 0 ? "" : b.slice(i);
    },
    dirname: function (p: string): string {
        const i = p.lastIndexOf("/");
        return i <= 0 ? (i === 0 ? "/" : ".") : p.slice(0, i);
    },
};

g.os = g.os || { platform: function () { return "linux"; }, tmpdir: function () { return "/tmp"; }, EOL: "\n" };
g.crypto = g.crypto || {};
if (!g.crypto.randomUUID) {
    g.crypto.randomUUID = function (): string {
        const b = new Uint8Array(16);
        if (typeof g.crypto.getRandomValues === "function") g.crypto.getRandomValues(b);
        else for (let i = 0; i < 16; i++) b[i] = (Math.random() * 256) | 0;   // 仅演示，非安全随机
        b[6] = (b[6] & 0x0f) | 0x40; b[8] = (b[8] & 0x3f) | 0x80;
        const h = Array.from(b).map((x: number) => x.toString(16).padStart(2, "0")).join("");
        return h.slice(0, 8) + "-" + h.slice(8, 12) + "-" + h.slice(12, 16) + "-" + h.slice(16, 20) + "-" + h.slice(20);
    };
}
export {};
