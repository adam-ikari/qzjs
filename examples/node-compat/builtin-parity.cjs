// Builtin-module parity cases: run as-is on Node (the oracle) and through the
// compat layer on qzjs. Only deterministic, version-stable results belong here;
// each line is `<name>=<JSON>` so the driver can diff the two outputs line by line.
const path = require("path");
const url = require("url");
const qs = require("querystring");
const util = require("util");
const assert = require("assert");
const events = require("events");
const os = require("os");
const fs = require("fs");
const crypto = require("crypto");
const stream = require("stream");
const http = require("http");
const net = require("net");
const { StringDecoder } = require("string_decoder");

const syncOut = [];
const asyncCases = [];
// In a lean build (crypto/compress compiled out) some host-backed cases cannot pass.
const LEAN = process.env.QZ_LEAN === "1";
function t(name, fn) {
    if (LEAN && /^web\.subtle-/.test(name)) { syncOut.push(name + "=SKIP"); return; }
    let value;
    try {
        value = fn();
    } catch (e) {
        value = "throws:" + (e.code || e.name);
    }
    syncOut.push(name + "=" + JSON.stringify(value));
}
function ta(name, fn) {
    if (LEAN && /^web\.subtle-/.test(name)) { asyncCases.push([name, async () => "SKIP"]); return; }
    asyncCases.push([name, fn]);
}

t("path.join", () => path.join("/a", "../b", "./c/"));
t("path.normalize", () => path.normalize("/a//b/../c"));
t("path.dirname", () => path.dirname("/a/b/c.txt"));
t("path.basename", () => path.basename("/a/b/c.txt", ".txt"));
t("path.extname", () => path.extname("a.tar.gz"));
t("path.parse", () => path.parse("/x/y/z.md"));
t("path.relative", () => path.relative("/a/b/c", "/a/d/e"));
t("path.isAbsolute", () => [path.isAbsolute("/x"), path.isAbsolute("x")]);
t("path.resolve", () => path.resolve("/a", "../b"));

t("url.fileURLToPath", () => url.fileURLToPath("file:///tmp/a%20b.txt"));
t("url.pathToFileURL", () => String(url.pathToFileURL("/tmp/a b.txt")));
t("url.parse-fields", () => {
    const u = url.parse("http://user:pass@host:8080/p/a?q=1#f");
    return [u.protocol, u.auth, u.host, u.hostname, u.port, u.pathname, u.search, u.path, u.query, u.hash];
});
t("url.parse-query-bool", () => url.parse("http://h/p?a=1&b=2", true).query);
t("url.format-object", () => url.format({ protocol: "https:", host: "x", pathname: "/a", search: "?b=1", hash: "#c" }));
t("url.format-roundtrip", () => url.format(url.parse("http://u:p@h:9/a/b?c=d#e")));
t("url.relative", () => new URL("../d?x=1", "https://a/b/c").href);
t("url.parse-authority", () => {
    const u = new URL("http://user:pass@h:8080/p?q#f");
    return [u.href, u.username, u.password, u.host, u.hostname, u.port, u.origin, u.pathname, u.search, u.hash];
});
t("url.default-port", () => [new URL("http://h:80/").href, new URL("https://h:443/").href, new URL("http://h:81/").port]);
t("url.setters", () => { const u = new URL("http://h/a"); u.pathname = "/b c"; u.search = "?x=1 2"; u.hash = "#f g"; return u.href; });
t("url.relative-paths", () => ["../x", "./y", "/z", "//other/p", "?q=1", "#f"].map((r) => new URL(r, "http://h/a/b/c").href));
t("url.extras", () => {
    const url = require("url");
    const b = url.fileURLToPathBuffer("file:///tmp/a%20b.txt");
    return [typeof url.URLPattern, Buffer.isBuffer(b), b.toString()];
});
t("url.file", () => { const u = new URL("file:///tmp/a b.txt"); return [u.href, u.origin, u.pathname]; });
t("url.ipv6", () => { const u = new URL("http://[::1]:8080/x"); return [u.host, u.hostname, u.port, u.origin]; });
t("url.search-params", () => {
    const u = new URL("http://h/?a=1&a=2&b=x+y");
    const p = u.searchParams;
    p.append("c", "3"); p.sort();
    return [u.href, [...p].length, p.getAll("a"), p.toString()];
});
t("url.can-parse", () => [URL.canParse("http://h/"), URL.canParse("/x", "http://h"), URL.canParse("nope")]);
t("url.origin", () => [
    new URL("http://h:8/p").origin,
    new URL("https://h/p").origin,
    new URL("http://h/p").origin,
]);
t("url.searchParams-sync", () => {
    const u = new URL("https://x/p?a=1");
    u.searchParams.set("b", "x y");
    u.searchParams.delete("a");
    return [u.href, u.searchParams.toString()];
});

t("qs.parse", () => qs.parse("a=1&b=x%20y&c&d=2&a=3"));
t("qs.parse-plus", () => qs.parse("a+b=c+d"));
t("qs.stringify", () => qs.stringify({ a: 1, b: "x y", c: undefined, d: [1, 2] }));

t("sd.split-utf8", () => {
    const d = new StringDecoder("utf8");
    return d.write(Buffer.from([0xe2])) + d.write(Buffer.from([0x82, 0xac])) + d.end();
});
t("sd.invalid", () => new StringDecoder("utf8").write(Buffer.from([0x41, 0x80, 0x42])));
t("sd.base64", () => {
    const d = new StringDecoder("base64");
    return [d.write(Buffer.from([1])), d.write(Buffer.from([2, 3])), d.write(Buffer.from([4])), d.end()];
});
t("sd.hex", () => {
    const d = new StringDecoder("hex");
    return [d.write(Buffer.from([1])), d.write(Buffer.from([2, 255])), d.end()];
});
t("sd.latin1-ascii", () => {
    const l = new StringDecoder("latin1");
    const a = new StringDecoder("ascii");
    return [l.write(Buffer.from([0xe9, 0x41])), l.end(), a.write(Buffer.from([0xe9, 0x41])), a.end()];
});
t("sd.utf16le-split", () => {
    const d = new StringDecoder("utf16le");
    return [d.write(Buffer.from([0x41])), d.write(Buffer.from([0x00, 0x42, 0x00])), d.end()];
});

t("util.format", () => util.format("%s:%d:%j", "x", 42, { a: 1 }));
t("util.inspect", () => util.inspect({ a: [1, 2], b: "s" }));
t("util.inspect-circular", () => { const o = { a: 1 }; o.self = o; return util.inspect(o); });
t("util.inspect-circular-array", () => { const a = []; a.push(a); return util.inspect(a); });
t("util.inspect-circular-pair", () => {
    const p = {}; const q = {};
    p.q = q; q.p = p;
    // Normalize Node's line breaking: this case is about the <ref *N> numbering.
    return util.inspect({ p, q }).replace(/\n\s*/g, " ");
});
t("util.inspect-circular-depth0", () => { const o = {}; o.self = o; return util.inspect(o, { depth: 0 }); });
t("util.types.isPromise", () => [util.types.isPromise(Promise.resolve()), util.types.isPromise({})]);
t("util.types-shape", () => ["isDate", "isRegExp", "isMap", "isSet", "isAnyArrayBuffer", "isArrayBufferView", "isTypedArray", "isUint8Array", "isNativeError"].map((k) => k + ":" + typeof util.types[k]));
t("util.inherits-super", () => { function A() {} function B() {} util.inherits(B, A); return [B.super_ === A, B.prototype instanceof A]; });
t("assert.ifError", () => { try { assert.ifError(new Error("x")); return "no"; } catch (e) { return e.message; } });
t("events.getEventListeners", () => { const em = new events.EventEmitter(); em.on("x", () => {}); return events.getEventListeners(em, "x").length; });
t("events.errorMonitor", () => typeof events.errorMonitor);

t("assert.throws-type", () => {
    try { assert.throws(() => { throw new TypeError("x"); }, TypeError); return "ok"; } catch (e) { return "fail"; }
});
t("assert.throws-value", () => {
    try { assert.throws(() => { throw new Error("boom"); }, /boom/); return "ok"; } catch (e) { return "fail"; }
});
t("assert.deepEqual-loose", () => {
    try { assert.deepEqual({ a: 1 }, { a: "1" }); return "ok"; } catch (e) { return "fail"; }
});
t("assert.deepStrictEqual-cases", () => {
    const cases = [
        () => assert.deepStrictEqual({ a: 1 }, { a: 1 }),
        () => assert.deepStrictEqual(NaN, NaN),
        () => assert.deepStrictEqual([0], [-0]),
        () => assert.deepStrictEqual(new Date(5), new Date(5)),
        () => assert.deepStrictEqual(new Map([[1, { a: 2 }]]), new Map([[1, { a: 2 }]])),
        () => assert.deepStrictEqual(new Set([1, 2]), new Set([2, 1])),
        () => { const o = {}; o.self = o; const p = {}; p.self = p; assert.deepStrictEqual(o, p); },
    ];
    return cases.map((fn) => { try { fn(); return "ok"; } catch (e) { return e.code || e.name; } });
});
t("assert.match", () => {
    try { assert.match("abc", /b/); assert.doesNotMatch("abc", /z/); return "ok"; } catch (e) { return "fail"; }
});
t("assert.match-bad", () => {
    try { assert.match("abc", /z/); return "no"; } catch (e) { return e.code || e.name; }
});
t("assert.strict-alias", () => [assert.strict.equal === assert.strictEqual, assert.strict.deepEqual === assert.deepStrictEqual, assert.strict.strict === assert.strict]);
t("assert.notStrictEqual", () => {
    try { assert.notStrictEqual(1, "1"); assert.notDeepStrictEqual({ a: 1 }, { a: 2 }); return "ok"; } catch (e) { return "fail"; }
});

t("events.listenerCount", () => {
    const em = new events.EventEmitter();
    em.on("x", () => {});
    em.on("x", () => {});
    return em.listenerCount("x");
});

t("os.shape", () => [os.platform(), os.EOL]);
t("net.classes-family", () => {
    const net = require("net");
    const sock = new net.Socket();
    const srv = new net.Server();
    const out = [sock instanceof net.Socket, srv instanceof net.Server,
        typeof sock.setNoDelay, typeof sock.ref, typeof srv.listen];
    const fam = net.getDefaultAutoSelectFamily();
    net.setDefaultAutoSelectFamily(!fam);
    out.push(net.getDefaultAutoSelectFamily() === !fam);
    net.setDefaultAutoSelectFamily(fam);
    const to = net.getDefaultAutoSelectFamilyAttemptTimeout();
    net.setDefaultAutoSelectFamilyAttemptTimeout(5);
    out.push(net.getDefaultAutoSelectFamilyAttemptTimeout(), to);
    net.setDefaultAutoSelectFamilyAttemptTimeout(to);
    for (const bad of [0, "x"]) {
        try { net.setDefaultAutoSelectFamilyAttemptTimeout(bad); out.push("ok"); }
        catch (e) { out.push(e.code); }
    }
    return out;
});
t("os.more", () => [os.devNull, typeof os.version(), os.version().length > 0,
    os.constants.signals.SIGTERM, os.constants.priority.PRIORITY_NORMAL, os.constants.errno.ENOENT]);
t("os.host-facts", () => [
    typeof os.totalmem(), os.totalmem() > 0,
    typeof os.freemem(), os.freemem() > 0,
    typeof os.uptime(), os.uptime() > 0,
    typeof os.machine(), os.machine().length > 0,
    Array.isArray(os.loadavg()), os.loadavg().length,
    os.availableParallelism() > 0, os.cpus().length > 0,
]);

t("child_process.execFileSync", () => {
    const cp = require("child_process");
    const a = cp.execFileSync("printf", ["%s", "ok"], { encoding: "utf8" });
    let err = "";
    try { cp.execFileSync("sh", ["-c", "exit 5"]); } catch (e) { err = e.status + ":" + Buffer.isBuffer(e.stdout); }
    return [a, err];
});
ta("child_process.exec", () => new Promise((res) => {
    require("child_process").exec("printf done", (e, stdout) => res([e ? "err" : "ok", String(stdout)]));
}));
t("child_process.spawnSync", () => {
    const cp = require("child_process");
    const a = cp.spawnSync("printf", ["%s-%s", "a", "b"]);
    const b = cp.spawnSync("echo", ["hi"], { encoding: "utf8" });
    const c = cp.spawnSync("sh", ["-c", "exit 4"]);
    return [Buffer.isBuffer(a.stdout), a.stdout.toString(), a.status,
        b.stdout, b.status, c.status, Buffer.isBuffer(c.stdout)];
});
t("child_process.execSync", () => {
    const cp = require("child_process");
    const a = cp.execSync("printf hi");
    const b = cp.execSync("echo hi", { encoding: "utf8" });
    let err = "";
    try { cp.execSync("exit 3"); } catch (e) { err = e.status + ":" + Buffer.isBuffer(e.stdout); }
    return [Buffer.isBuffer(a), a.toString(), b, err];
});
t("buffer.extras", () => {
    const buffer = require("buffer");
    const t = buffer.transcode(Buffer.from("hé", "utf8"), "utf8", "latin1");
    let bad = "";
    try { buffer.transcode(Buffer.from("x"), "utf8", "hex"); } catch (e) { bad = e.code; }
    return [typeof buffer.SlowBuffer, buffer.INSPECT_MAX_BYTES, buffer.SlowBuffer(4).length,
        t.toString("hex"), bad];
});
t("zlib.ctypes", () => ["Gzip", "Gunzip", "Deflate", "Inflate", "DeflateRaw", "InflateRaw"]
    .map((k) => k + ":" + typeof require("zlib")[k]));
ta("crypto.randomInt", async () => {
    const crypto = require("crypto");
    const a = crypto.randomInt(5);
    const b = await new Promise((res) => crypto.randomInt(2, 5, (e, v) => res(e ? "err" : v)));
    return [typeof a, a >= 0 && a < 5, typeof b, b >= 2 && b < 5];
});
t("buffer.concat", () => Buffer.concat([Buffer.from("ab"), Buffer.from("cd")]).toString("hex"));
t("buffer.isBuffer", () => [Buffer.isBuffer(Buffer.from("x")), Buffer.isBuffer(new Uint8Array(1))]);
t("buffer.compare", () => [Buffer.compare(Buffer.from("a"), Buffer.from("b")), Buffer.compare(Buffer.from("b"), Buffer.from("a"))]);
t("buffer.indexOf", () => {
    const b = Buffer.from("abcabc");
    return [
        b.indexOf("bc"), b.indexOf("bc", 2), b.indexOf("bc", -2), b.indexOf(98),
        b.indexOf(""), b.indexOf("", 5), b.indexOf("", -1), b.indexOf("", 99),
        b.indexOf("x"), b.indexOf("abcdefg"), b.indexOf(new Uint8Array([98, 99])),
        Buffer.from("deadbeef", "hex").indexOf("beef", 0, "hex"),
    ];
});
t("buffer.lastIndexOf", () => {
    const b = Buffer.from("abcabc");
    return [b.lastIndexOf("bc"), b.lastIndexOf("bc", 3), b.lastIndexOf("bc", -1), b.lastIndexOf(97), b.lastIndexOf(""), b.lastIndexOf("", 3), b.lastIndexOf("x")];
});
t("buffer.includes", () => {
    const b = Buffer.from("abcabc");
    return [b.includes("bc"), b.includes("bc", 3), b.includes("x")];
});
t("buffer.fill", () => [
    Buffer.alloc(4, "ab").toString("hex"), Buffer.alloc(4).fill(7, 1, 3).toString("hex"),
    Buffer.alloc(5).fill(Buffer.from([1, 2])).toString("hex"), Buffer.alloc(3).fill("").toString("hex"),
]);
t("buffer.write", () => {
    const b = Buffer.alloc(5);
    const n = b.write("héllo");
    const c = Buffer.alloc(4);
    return [n, b.toString("hex"), c.write("deadbeef", 1, 2, "hex"), c.toString("hex")];
});
t("buffer.write-oob", () => { try { Buffer.alloc(2).write("a", 3); return "no throw"; } catch (e) { return e.code || e.name; } });
t("buffer.toJSON", () => Buffer.from([1, 2]).toJSON());
t("buffer.isEncoding", () => ["utf8", "hex", "base64url", "nope"].map((e) => Buffer.isEncoding(e)));
t("buffer.read-numeric", () => {
    const b = Buffer.from("0102030405060708", "hex");
    return [b.readUInt8(0), b.readUInt16BE(0), b.readUInt16LE(0), b.readUInt32BE(0), b.readUInt32LE(0),
        b.readInt8(0), b.readInt16BE(0), b.readInt32BE(0), b.readUIntLE(0, 5), b.readUIntBE(0, 5),
        b.readIntLE(0, 3), b.readBigUInt64BE(0).toString(), b.readBigInt64LE(0).toString()];
});
t("buffer.write-numeric", () => {
    const a = Buffer.alloc(8);
    a.writeUInt8(255, 0); a.writeUInt16BE(0x1234, 1); a.writeInt32LE(-2, 3);
    const b = Buffer.alloc(8);
    b.writeUIntLE(0xabcdef, 0, 3); b.writeIntBE(-3, 3, 5);
    const c = Buffer.alloc(8);
    c.writeBigUInt64BE(BigInt("18446744073709551615"), 0);
    return [a.toString("hex"), b.toString("hex"), c.toString("hex")];
});
t("buffer.float", () => {
    const b = Buffer.alloc(8);
    b.writeFloatLE(1.5, 0);
    const c = Buffer.alloc(8);
    c.writeDoubleBE(0.1, 0);
    return [b.readFloatLE(0), c.readDoubleBE(0), c.toString("hex")];
});
t("buffer.swap", () => [
    Buffer.from("01020304", "hex").swap16().toString("hex"),
    Buffer.from("0102030405060708", "hex").swap32().toString("hex"),
    Buffer.from("0102030405060708", "hex").swap64().toString("hex"),
]);
t("buffer.numeric-errors", () => {
    const b = Buffer.alloc(8);
    const fns = [() => b.readUInt16BE(7), () => b.readUInt8("0"), () => b.readUIntLE(0, 0),
        () => b.writeUInt8(256), () => b.writeBigUInt64BE(BigInt(-1)), () => Buffer.alloc(3).swap16()];
    return fns.map((fn) => { try { fn(); return "no throw"; } catch (e) { return e.code || e.name; } });
});

t("headers.set-cookie", () => {
    const h = new Headers();
    h.append("set-cookie", "a=1; Path=/");
    h.append("set-cookie", "b=2; Expires=Wed, 09 Jun 2021 10:18:14 GMT");
    h.append("x", "1");
    const first = [h.get("set-cookie"), h.getSetCookie(), [...h]];
    h.set("set-cookie", "c=3");
    const second = [h.getSetCookie(), [...h]];
    h.delete("set-cookie");
    return [first, second, h.getSetCookie(), h.has("set-cookie")];
});
t("web.text-encoder", () => {
    const e = new TextEncoder();
    const buf = new Uint8Array(4);
    const r = e.encodeInto("a\u20ac", buf);
    return [Array.from(e.encode("h\u00e9")), r.read, r.written, Array.from(buf)];
});
t("web.text-decoder", () => {
    const d = new TextDecoder();
    const split = d.decode(new Uint8Array([0xe2]), { stream: true }) + d.decode(new Uint8Array([0x82, 0xac]));
    let fatal;
    try { new TextDecoder("utf-8", { fatal: true }).decode(new Uint8Array([0xff])); fatal = "no throw"; } catch (e) { fatal = e.name; }
    const bom = [0xef, 0xbb, 0xbf, 0x41];
    return [split, fatal, new TextDecoder().decode(new Uint8Array(bom)), new TextDecoder("utf-8", { ignoreBOM: true }).decode(new Uint8Array(bom))];
});
t("web.blob", () => {
    const b = new Blob(["ab", "cd"], { type: "TEXT/Plain" });
    const s = b.slice(1, 3, "x/y");
    return [b.size, b.type, s.size, s.type];
});
t("web.form-data", () => {
    const f = new FormData();
    f.append("a", "1"); f.append("a", "2"); f.set("b", "3"); f.append("a", "4");
    const keys = [...f.keys()];
    const before = f.getAll("a");
    f.delete("a");
    return [before, keys, f.has("b"), f.getAll("a")];
});
ta("web.blob-text", async () => await new Blob(["h\u00e9llo"]).text());
ta("web.blob-bytes", async () => Array.from(await new Blob(["ab"]).bytes()));
ta("web.blob-stream", async () => {
    const reader = new Blob(["ab", "cd"]).stream().getReader();
    const chunks = [];
    for (;;) { const { value, done } = await reader.read(); if (done) break; chunks.push(new TextDecoder().decode(value)); }
    return chunks.join("");
});
t("web.abort", () => {
    const c = new AbortController();
    const s = c.signal;
    const before = s.aborted;
    c.abort("why");
    let thrown;
    try { s.throwIfAborted(); } catch (e) { thrown = e; }
    return [before, s.aborted, s.reason, thrown];
});
t("web.abort-any", () => {
    const a = new AbortController(), b = new AbortController();
    const s = AbortSignal.any([a.signal, b.signal]);
    b.abort("b");
    return [s.aborted, s.reason];
});
t("web.event-target", () => {
    const t = new EventTarget();
    const seq = [];
    const h = (e) => { seq.push("h1:" + e.type); };
    t.addEventListener("x", h);
    t.addEventListener("x", () => seq.push("h2"));
    t.dispatchEvent(new Event("x"));
    t.removeEventListener("x", h);
    t.dispatchEvent(new Event("x"));
    return seq;
});
t("web.structured-clone", () => {
    const src = { d: new Date(5), m: new Map([["k", { n: 1 }]]), r: /x/g, u: new Uint8Array([1, 2]) };
    src.self = src;
    const c = structuredClone(src);
    return [c.self === c, c.d.getTime(), c.m.get("k").n, c.r.source, Array.from(c.u)];
});
t("web.atob", () => {
    const name = (fn) => { try { fn(); return "no throw"; } catch (e) { return e.name; } };
    return [atob("aGVsbG8="), name(() => atob("@")), name(() => btoa("\u0100"))];
});
ta("web.microtask-order", async () => {
    const seq = [];
    queueMicrotask(() => seq.push("micro"));
    Promise.resolve().then(() => seq.push("promise"));
    await new Promise((r) => setTimeout(r, 0));
    return seq;
});
ta("web.subtle-digest", async () => {
    const d = await crypto.subtle.digest("SHA-256", new TextEncoder().encode("abc"));
    return Array.from(new Uint8Array(d)).slice(0, 8);
});
ta("web.subtle-aes-gcm", async () => {
    const key = await crypto.subtle.importKey("raw", new Uint8Array(16), "AES-GCM", false, ["encrypt", "decrypt"]);
    const iv = new Uint8Array(12);
    const ct = await crypto.subtle.encrypt({ name: "AES-GCM", iv }, key, new TextEncoder().encode("hello"));
    const pt = await crypto.subtle.decrypt({ name: "AES-GCM", iv }, key, ct);
    return [new TextDecoder().decode(pt), new Uint8Array(ct).length];
});
ta("web.subtle-hmac", async () => {
    const key = await crypto.subtle.importKey("raw", new TextEncoder().encode("k"), { name: "HMAC", hash: "SHA-256" }, false, ["sign"]);
    const sig = await crypto.subtle.sign("HMAC", key, new TextEncoder().encode("data"));
    return Array.from(new Uint8Array(sig)).slice(0, 8);
});
ta("web.subtle-hkdf", async () => {
    const key = await crypto.subtle.importKey("raw", new TextEncoder().encode("secret"), "HKDF", false, ["deriveBits"]);
    const bits = await crypto.subtle.deriveBits({ name: "HKDF", hash: "SHA-256", salt: new Uint8Array(0), info: new Uint8Array(0) }, key, 128);
    return Array.from(new Uint8Array(bits)).slice(0, 8);
});
ta("web.subtle-ecdsa", async () => {
    const kp = await crypto.subtle.generateKey({ name: "ECDSA", namedCurve: "P-256" }, false, ["sign", "verify"]);
    const data = new TextEncoder().encode("m");
    const sig = await crypto.subtle.sign({ name: "ECDSA", hash: "SHA-256" }, kp.privateKey, data);
    return [await crypto.subtle.verify({ name: "ECDSA", hash: "SHA-256" }, kp.publicKey, sig, data), sig.byteLength > 0];
});
ta("web.subtle-export", async () => {
    const key = await crypto.subtle.importKey("raw", new Uint8Array([1, 2, 3, 4]), { name: "HMAC", hash: "SHA-256" }, true, ["sign"]);
    const raw = await crypto.subtle.exportKey("raw", key);
    const jwk = await crypto.subtle.exportKey("jwk", key);
    return [Array.from(new Uint8Array(raw)), jwk.kty, jwk.alg, typeof jwk.k];
});
ta("web.streams-tee", async () => {
    const rs = new ReadableStream({ start(c) { c.enqueue(1); c.enqueue(2); c.close(); } });
    const [a, b] = rs.tee();
    const readAll = async (r) => { const out = []; for (;;) { const { value, done } = await r.read(); if (done) return out; out.push(value); } };
    return [await readAll(a.getReader()), await readAll(b.getReader())];
});
ta("web.streams-byob", async () => {
    const rs = new ReadableStream({ type: "bytes", pull(c) { c.enqueue(new Uint8Array([1, 2, 3, 4])); c.close(); } });
    const reader = rs.getReader({ mode: "byob" });
    const first = await reader.read(new Uint8Array(8));
    return [Array.from(first.value), first.done];
});
ta("web.transform-stream", async () => {
    const rs = new ReadableStream({ start(c) { c.enqueue("a"); c.enqueue("b"); c.close(); } });
    const ts = new TransformStream({ transform(chunk, ctrl) { ctrl.enqueue(chunk.toUpperCase()); } });
    const reader = rs.pipeThrough(ts).getReader();
    const out = [];
    for (;;) { const { value, done } = await reader.read(); if (done) break; out.push(value); }
    return out;
});
ta("web.text-streams", async () => {
    const rs = new ReadableStream({ start(c) { c.enqueue("h\u00e9"); c.close(); } });
    const reader = rs.pipeThrough(new TextEncoderStream()).pipeThrough(new TextDecoderStream()).getReader();
    const out = [];
    for (;;) { const { value, done } = await reader.read(); if (done) break; out.push(value); }
    return out.join("");
});
t("fetch.headers-basics", () => {
    const h = new Headers({ "X-A": "1" });
    h.append("x-a", "2");
    h.set("B", "3");
    h.delete("x-a");
    return [h.get("b"), h.has("X-A"), h.get("nope"), [...h]];
});
ta("fetch.response-json", async () => {
    const r = Response.json({ a: 1 });
    return [r.status, r.headers.get("content-type"), r.url, await r.json()];
});
t("fetch.response-statics", () => {
    const r = Response.redirect("http://x/y", 301);
    let bad;
    try { Response.redirect("http://x/", 200); bad = "no throw"; } catch (e) { bad = e.name; }
    return [r.status, r.headers.get("location"), bad, Response.error().status, Response.error().type];
});
ta("fetch.request-clone", async () => {
    const r = new Request("http://x/", { method: "POST", body: "hello" });
    const c = r.clone();
    return [await r.text(), await c.text()];
});
ta("fetch.body-reuse", async () => {
    const r = new Response("x");
    await r.text();
    try { await r.text(); return "no throw"; } catch (e) { return e.name; }
});
ta("fetch.binary-text", async () => new Response(new Uint8Array([0x41, 0xff, 0x42])).text());
ta("fetch.blob-type", async () => {
    const b = await new Response("x", { headers: { "content-type": "text/plain" } }).blob();
    return [b.size, b.type];
});
t("diagnostics.tracing-channel", () => {
    const tc = require("diagnostics_channel").tracingChannel("parity-probe");
    return [typeof tc.traceSync, tc.traceSync(() => 7), typeof tc.start.subscribe];
});
t("module.shape", () => {
    const m = require("module");
    const inst = new m.Module("/tmp/x.js");
    return [m.Module === m, typeof m._nodeModulePaths, m._nodeModulePaths("/a/b/c"),
        inst.id, inst.filename, inst.loaded, typeof inst.exports,
        Array.isArray(inst.children), Array.isArray(inst.paths)];
});
t("readline.shape", () => {
    const rl = require("readline");
    return [typeof rl.createInterface, typeof rl.clearLine, typeof rl.cursorTo, typeof rl.moveCursor];
});
t("net.isIP", () => {
    const cases = ["1.2.3.4", "01.2.3.4", "256.1.1.1", "1.2.3", "::1", "::", "2001:db8::1", "1::2::3",
        "::ffff:1.2.3.4", "fe80::1%eth0", "gggg::1", "1:2:3:4:5:6:7:8", "1:2:3:4:5:6:7:8:9"];
    return cases.map((s) => s + ":" + net.isIP(s) + "/" + net.isIPv4(s) + "/" + net.isIPv6(s));
});
t("path.delimiter", () => path.delimiter);
t("process.surface", () => ["emitWarning", "umask", "hrtime", "nextTick", "cwd", "memoryUsage", "stdin"].map((k) => k + ":" + typeof process[k]));
// The compat cwd is seeded from the host's real cwd; the parity driver runs
// both runtimes from the same directory.
t("process.cwd", () => process.cwd());
t("process.memoryUsage", () => { const m = process.memoryUsage(); return [typeof m.rss, m.heapUsed > 0, typeof m.external, typeof m.arrayBuffers]; });
t("process.usage-extra", () => {
    const r = process.resourceUsage();
    return [typeof process.memoryUsage.rss, process.memoryUsage.rss() >= 0,
        typeof process.availableMemory(), process.availableMemory() >= 0,
        typeof process.getActiveResourcesInfo(), Array.isArray(process.getActiveResourcesInfo()),
        typeof r.userCPUTime, r.userCPUTime >= 0, typeof r.maxRSS, r.maxRSS >= 0,
        typeof r.voluntaryContextSwitches];
});
t("process.cpuUsage", () => {
    const a = process.cpuUsage();
    let x = 0; for (let i = 0; i < 1000000; i++) x += i;
    const d = process.cpuUsage(a);
    return [typeof a.user, a.user >= 0, typeof a.system, d.user >= 0, d.system >= 0];
});
t("process.time-release", () => {
    const a = process.hrtime();
    const d = process.hrtime(a);
    return [Array.isArray(a), a.length, a[0] >= 0, a[1] >= 0,
        d[0] >= 0 && d[1] >= 0, typeof process.hrtime.bigint(), typeof process.uptime() + ":" + (process.uptime() >= 0),
        process.release.name, typeof process.release.sourceUrl];
});
t("process.stdio", () => [typeof process.stdout.write, process.stdout.fd, typeof process.stderr.write, process.stderr.fd]);
t("process.kill-exec", () => {
    const self = process.kill(process.pid, 0);
    let err = "";
    try { process.kill(999999999, 0); } catch (e) { err = e.code; }
    return [self, err, typeof process.execPath, process.execPath.length > 0,
        typeof process.ppid, process.ppid > 0, typeof process.argv0];
});
t("process.pid", () => process.pid > 0 && fs.existsSync("/proc/" + process.pid));
t("events.max-listeners", () => {
    const em = new events.EventEmitter();
    events.setMaxListeners(7, em);
    const v = events.getMaxListeners(em);
    events.setMaxListeners(10, em); // restore
    return [v, typeof events.defaultMaxListeners];
});
t("crypto.getHashes", () => ["sha256", "sha1", "md5"].map((h) => crypto.getHashes().includes(h)));
t("crypto.sha256", () => crypto.createHash("sha256").update("abc").digest("hex"));
t("crypto.classes", () => {
    const h = crypto.createHash("sha256");
    const m = crypto.createHmac("sha256", "k");
    return [typeof crypto.Hash, h instanceof crypto.Hash, typeof crypto.Hmac, m instanceof crypto.Hmac];
});
t("crypto.hmac", () => [
    crypto.createHmac("sha256", "key").update("data").digest("hex"),
    crypto.createHmac("sha1", "key").update("data").digest("hex"),
    crypto.createHmac("sha256", "k").update("a").update("b").digest("base64"),
]);
t("crypto.md5", () => [
    crypto.createHash("md5").update("").digest("hex"),
    crypto.createHash("md5").update("abc").digest("hex"),
    crypto.createHash("md5").update("a".repeat(100)).digest("hex"),
    crypto.createHmac("md5", "key").update("data").digest("hex"),
]);

t("fs.sync-roundtrip", () => {
    // Unique per run: a fixed path makes two concurrent parity runs (ctest and
    // a manual one) delete each other's files.
    const dir = "/tmp/qz-parity-" + process.pid + "-" + Math.random().toString(36).slice(2);
    try { fs.unlinkSync(dir + "/a.txt"); } catch (e) {}
    try { fs.unlinkSync(dir + "/sub/b.txt"); } catch (e) {}
    try { fs.rmdirSync(dir + "/sub"); } catch (e) {}
    try { fs.rmdirSync(dir); } catch (e) {}
    fs.mkdirSync(dir + "/sub", { recursive: true });
    fs.writeFileSync(dir + "/a.txt", "hello");
    fs.writeFileSync(dir + "/sub/b.txt", "x");
    const names = fs.readdirSync(dir).sort();
    fs.utimesSync(dir + "/a.txt", 1700000000, 1600000000);
    const stFile = fs.statSync(dir + "/a.txt");
    const stDir = fs.statSync(dir);
    const text = fs.readFileSync(dir + "/a.txt", "utf8");
    fs.unlinkSync(dir + "/a.txt");
    fs.unlinkSync(dir + "/sub/b.txt");
    fs.rmdirSync(dir + "/sub");
    fs.rmdirSync(dir);
    return [names, stFile.isFile(), stDir.isDirectory(), text,
        Math.floor(stFile.mtimeMs / 1000), Math.floor(stFile.atimeMs / 1000)];
});

t("fs.copy-mkdtemp-truncate", () => {
    const dir = "/tmp/qz-parity-" + process.pid + "-" + Math.random().toString(36).slice(2);
    fs.mkdirSync(dir, { recursive: true });
    const src = dir + "/src.txt", dst = dir + "/dst.txt";
    fs.writeFileSync(src, "hello world");
    fs.copyFileSync(src, dst);
    let excl = "";
    try { fs.copyFileSync(src, dst, fs.constants.COPYFILE_EXCL); } catch (e) { excl = e.code; }
    const modeSame = (fs.statSync(dst).mode & 0o777) === (fs.statSync(src).mode & 0o777);
    fs.truncateSync(dst, 5);
    const text = fs.readFileSync(dst, "utf8");
    const tmp = fs.mkdtempSync(dir + "/t-");
    const suffix = tmp.slice((dir + "/t-").length);
    const isDir = fs.statSync(tmp).isDirectory();
    fs.unlinkSync(dst); fs.unlinkSync(src); fs.rmdirSync(tmp); fs.rmdirSync(dir);
    return [excl, modeSame, text, suffix.length, isDir];
});

t("fs.fstat-fsync", () => {
    const p = "/tmp/qz-parity-fd-" + process.pid;
    fs.writeFileSync(p, "abc");
    const fd = fs.openSync(p, "r+");
    fs.writeSync(fd, "Z", 0);
    fs.fsyncSync(fd);
    fs.fdatasyncSync(fd);
    fs.fchmodSync(fd, 0o640);
    fs.futimesSync(fd, 1700000001, 1600000001);
    const st = fs.fstatSync(fd);
    fs.closeSync(fd);
    const text = fs.readFileSync(p, "utf8");
    fs.unlinkSync(p);
    return [st.isFile(), st.size, text, st.mode & 0o777, Math.floor(st.mtimeMs / 1000)];
});
t("fs.symlink-link-readlink", () => {
    const dir = "/tmp/qz-parity-ln-" + process.pid;
    fs.mkdirSync(dir, { recursive: true });
    const target = dir + "/target.txt", link = dir + "/link.txt", hard = dir + "/hard.txt";
    fs.writeFileSync(target, "data");
    fs.symlinkSync(target, link);
    fs.linkSync(target, hard);
    const rl = fs.readlinkSync(link);
    const isLink = fs.lstatSync(link).isSymbolicLink();
    const hardText = fs.readFileSync(hard, "utf8");
    fs.unlinkSync(link); fs.unlinkSync(hard); fs.unlinkSync(target); fs.rmdirSync(dir);
    return [rl === target, isLink, hardText];
});
ta("fs.exists callback", () => new Promise((resolve) => {
    const p = "/tmp/qz-parity-exists-" + process.pid;
    fs.writeFileSync(p, "x");
    fs.exists(p, (yes) => { fs.unlinkSync(p); fs.exists(p, (no) => resolve([yes, no])); });
}));
ta("fs.promises FileHandle", async () => {
    const p = "/tmp/qz-parity-fh-" + process.pid;
    fs.writeFileSync(p, "abc");
    const fh = await fs.promises.open(p, "r+");
    const buf = Buffer.alloc(3);
    const n = await fh.read(buf, 0, 3, 0);
    await fh.write(Buffer.from("Z"), 0, 1, 0);
    await fh.truncate(2);
    const st = await fh.stat();
    await fh.sync();
    await fh.close();
    const text = fs.readFileSync(p, "utf8");
    fs.unlinkSync(p);
    return [n, buf.toString(), st.isFile(), st.size, text];
});
ta("fs FileHandle streams", async () => {
    const p = "/tmp/qz-parity-fhs-" + process.pid;
    fs.writeFileSync(p, "stream me");
    const fh = await fs.promises.open(p, "r");
    const chunks = [];
    await new Promise((res, rej) => {
        const st = fh.createReadStream({ highWaterMark: 4 });
        st.on("data", (c) => chunks.push(String(c)));
        st.on("end", res);
        st.on("error", rej);
    });
    await fh.close();
    const fw = await fs.promises.open(p, "w");
    await new Promise((res, rej) => {
        const st = fw.createWriteStream();
        st.on("finish", res);
        st.on("error", rej);
        st.end("hello");
    });
    await fw.close();
    const text = fs.readFileSync(p, "utf8");
    fs.unlinkSync(p);
    return [chunks.join(""), chunks.length, text];
});
ta("fs.statfs-openAsBlob", async () => {
    const st = fs.statfsSync("/");
    const p = "/tmp/qz-parity-blob-" + process.pid;
    fs.writeFileSync(p, "hello blob");
    const blob = await fs.openAsBlob(p);
    const text = await blob.text();
    fs.unlinkSync(p);
    return [typeof st.type, typeof st.bsize, st.bsize > 0, st.blocks > 0, typeof st.ffree,
        text, blob.size, blob.type];
});
t("fs.cp", () => {
    const src = "/tmp/qz-parity-cp-" + process.pid, dst = src + "-dst";
    fs.mkdirSync(src + "/sub", { recursive: true });
    fs.writeFileSync(src + "/a.txt", "A");
    fs.writeFileSync(src + "/sub/b.txt", "B");
    let dirErr = "";
    try { fs.cpSync(src, dst); } catch (e) { dirErr = e.code; }
    fs.cpSync(src, dst, { recursive: true });
    const got = fs.readdirSync(dst).sort().join(",") + "|" + fs.readFileSync(dst + "/sub/b.txt", "utf8");
    let existErr = "";
    try { fs.cpSync(src + "/a.txt", dst + "/a.txt", { force: false, errorOnExist: true }); } catch (e) { existErr = e.code; }
    fs.rmSync(dst, { recursive: true, force: true });
    fs.rmSync(src, { recursive: true, force: true });
    return [dirErr, got, existErr];
});
t("fs.mkdtempDisposable", () => {
    const d = fs.mkdtempDisposableSync("/tmp/qz-parity-disp-");
    const isDir = fs.statSync(d.path).isDirectory();
    const disposeKey = (typeof Symbol === "function" && Symbol.dispose) || "dispose";
    const shape = [typeof d.path, typeof d.remove, typeof d[disposeKey]];
    d[disposeKey]();
    return [isDir, shape, fs.existsSync(d.path)];
});
ta("fs FileHandle readFile/writeFile", async () => {
    const p = "/tmp/qz-parity-fhrw-" + process.pid;
    const w = await fs.promises.open(p, "w");
    await w.writeFile("hello ");
    await w.appendFile("world");
    await w.close();
    const r = await fs.promises.open(p, "r");
    const text = await r.readFile("utf8");
    const buf = await fs.promises.open(p, "r");
    const bytes = await buf.readFile();
    await r.close();
    await buf.close();
    fs.unlinkSync(p);
    return [text, Buffer.isBuffer(bytes), bytes.length];
});
ta("fs.promises.glob", async () => {
    const dir = "/tmp/qz-parity-pglob-" + process.pid;
    fs.mkdirSync(dir + "/sub", { recursive: true });
    fs.writeFileSync(dir + "/a.txt", "x");
    fs.writeFileSync(dir + "/sub/b.txt", "x");
    const out = [];
    for await (const e of fs.promises.glob("**/*.txt", { cwd: dir })) out.push(e);
    fs.rmSync(dir, { recursive: true, force: true });
    return out.sort();
});
ta("fs.opendir", () => new Promise((resolve, reject) => {
    const d = fs.mkdtempSync("/tmp/qz-parity-dir-");
    fs.writeFileSync(d + "/a.txt", "x");
    fs.mkdirSync(d + "/sub");
    const dir = fs.opendirSync(d);
    const out = [];
    for (;;) {
        const e = dir.readSync();
        if (!e) break;
        out.push(e.name + ":" + e.isFile() + ":" + e.isDirectory());
    }
    dir.closeSync();
    fs.unlinkSync(d + "/a.txt"); fs.rmdirSync(d + "/sub"); fs.rmdirSync(d);
    resolve(out.sort());
}));
t("fs.glob", () => {
    const dir = "/tmp/qz-parity-glob-" + process.pid;
    fs.mkdirSync(dir + "/sub/deep", { recursive: true });
    fs.mkdirSync(dir + "/.hidden", { recursive: true });
    for (const f of ["a.txt", "b.md", "sub/c.txt", "sub/deep/d.txt", ".hidden/e.txt", "sub/.h.txt"])
        fs.writeFileSync(dir + "/" + f, "x");
    const pat = (p) => fs.globSync(p, { cwd: dir }).sort();
    const out = [pat("**/*.txt"), pat("*.md"), pat("sub/*.txt"), pat("{a,sub/c}.txt")];
    fs.rmSync(dir, { recursive: true, force: true });
    return out;
});
t("fs.stats-fields", () => {
    const p = "/tmp/qz-parity-stats-" + process.pid;
    fs.writeFileSync(p, "x");
    const st = fs.statSync(p);
    fs.unlinkSync(p);
    return [st.nlink >= 1, typeof st.dev, typeof st.rdev, typeof st.blksize, st.blocks >= 0];
});
t("fs.constants-native", () => [
    fs.constants.O_NOFOLLOW, fs.constants.O_DIRECTORY, fs.constants.S_IFMT,
    fs.constants.S_IFREG, fs.constants.S_IFLNK,
    typeof fs.realpathSync.native, typeof fs.realpath.native,
]);
t("fs.chown-own", () => {
    const p = "/tmp/qz-parity-own-" + process.pid;
    fs.writeFileSync(p, "x");
    fs.chownSync(p, process.getuid(), process.getgid());
    const fd = fs.openSync(p, "r+");
    fs.fchownSync(fd, process.getuid(), process.getgid());
    fs.closeSync(fd);
    const st = fs.statSync(p);
    fs.unlinkSync(p);
    return [st.uid === process.getuid(), st.gid === process.getgid(), st.isFile()];
});
t("fs.readdir-options", () => {
    const d = "/tmp/qz-parity-rd-" + process.pid;
    fs.mkdirSync(d);
    fs.writeFileSync(d + "/a.txt", "x");
    const plain = fs.readdirSync(d);
    const buf = fs.readdirSync(d, { encoding: "buffer" });
    const ent = fs.readdirSync(d, { withFileTypes: true })[0];
    fs.unlinkSync(d + "/a.txt"); fs.rmdirSync(d);
    return [plain, Buffer.isBuffer(buf[0]), buf[0].toString(), ent.name, ent.parentPath === d];
});
t("fs.lutimes", () => {
    const p = "/tmp/qz-parity-lutimes-" + process.pid;
    const l = p + "-link";
    fs.writeFileSync(p, "x");
    fs.symlinkSync(p, l);
    fs.lutimesSync(l, 1700000002, 1600000002);
    const linkMt = Math.floor(fs.lstatSync(l).mtimeMs / 1000);
    const targetMt = Math.floor(fs.statSync(p).mtimeMs / 1000);
    fs.unlinkSync(l); fs.unlinkSync(p);
    return [linkMt, targetMt !== 1600000002];
});
ta("fs.readv-writev-chmod", () => new Promise((resolve, reject) => {
    const p = "/tmp/qz-parity-vec-" + process.pid;
    fs.writeFileSync(p, "");
    const fd = fs.openSync(p, "r+");
    const nw = fs.writevSync(fd, [Buffer.from("ab"), Buffer.from("cd")], 0);
    const b1 = Buffer.alloc(2), b2 = Buffer.alloc(2);
    const nr = fs.readvSync(fd, [b1, b2], 0);
    fs.closeSync(fd);
    fs.chmod(p, 0o600, (e) => {
        if (e) return reject(e);
        const mode = fs.statSync(p).mode & 0o777;
        const isDirent = fs.readdirSync("/tmp", { withFileTypes: true }).every((e) => e instanceof fs.Dirent);
        fs.unlinkSync(p);
        resolve([nw, nr, b1.toString() + b2.toString(), mode, isDirent]);
    });
}));
ta("fs.stream classes", () => new Promise((resolve, reject) => {
    const p = "/tmp/qz-parity-stream-" + process.pid;
    const w = new fs.WriteStream(p);
    w.on("error", reject);
    w.write("hello");
    w.end(() => {
        const r = new fs.ReadStream(p);
        let data = "";
        r.on("data", (c) => { data += c; });
        r.on("error", reject);
        r.on("end", () => {
            fs.unlinkSync(p);
            resolve([data, r instanceof fs.ReadStream, w instanceof fs.WriteStream]);
        });
    });
}));
ta("fs.read-write callback", () => new Promise((resolve, reject) => {
    const p = "/tmp/qz-parity-rw-" + process.pid;
    fs.writeFileSync(p, "abcdef");
    fs.open(p, "r+", (err, fd) => {
        if (err) return reject(err);
        const buf = Buffer.alloc(3);
        fs.read(fd, buf, 0, 3, null, (e1, n1) => {
            if (e1) return reject(e1);
            fs.write(fd, Buffer.from("XY"), 0, 2, 1, (e2, n2) => {
                if (e2) return reject(e2);
                fs.write(fd, "Z", 0, (e3, n3) => {
                    if (e3) return reject(e3);
                    fs.close(fd, () => {
                        const text = fs.readFileSync(p, "utf8");
                        fs.unlinkSync(p);
                        resolve([n1, buf.toString(), n2, n3, text]);
                    });
                });
            });
        });
    });
}));

// Additional shape cases from the module surface sweep.
t("path.format", () => [
    path.format({ dir: "/x", name: "a", ext: ".md" }), path.format({ root: "/", name: "a", ext: ".md" }),
    path.format({ base: "a.txt" }), path.format({ dir: "/x/", base: "a" }),
]);
t("qs.encode-decode", () => [qs.encode({ a: 1 }), qs.decode("a=1"), qs.encode === qs.stringify, qs.decode === qs.parse]);
t("util.parseArgs", () => {
    const { parseArgs } = require("util");
    const run = (c) => {
        try { const r = parseArgs(c); return { values: r.values, positionals: r.positionals }; }
        catch (e) { return "ERR:" + e.code; }
    };
    return [
        run({ args: ["--foo", "x", "-z", "a", "-abc", "--", "--bar", "-1"], allowPositionals: true,
              options: { foo: { type: "string" }, bar: { type: "boolean" }, baz: { type: "string", short: "z", multiple: true }, a: { type: "boolean" }, b: { type: "boolean" }, c: { type: "string" } } }),
        run({ args: ["--foo"], options: { foo: { type: "string" } } }),
        run({ args: ["--foo=1"], options: { foo: { type: "boolean" } } }),
        run({ args: ["-x"], options: { foo: { type: "string", short: "x" } } }),
        run({ args: ["-abc"], options: { a: { type: "boolean" }, b: { type: "boolean" }, c: { type: "boolean" } } }),
        run({ args: ["-1"], options: {} }),
        run({ args: ["pos"], options: {}, allowPositionals: false }),
        run({ args: ["--nope"], options: {} }),
        run({ args: ["--foo", "--bar"], options: { foo: { type: "string" } } }),
        run({ args: [], options: { x: { type: "string", default: "d" }, y: { type: "boolean", default: true }, z: { type: "string", multiple: true, default: ["q"] } } }),
        run({ args: ["-abc"], options: { a: { type: "string" }, b: { type: "boolean" }, c: { type: "boolean" } } }),
        run({ args: ["pos", "--", "-x"], options: {}, allowPositionals: true }),
    ];
});
t("assert.CallTracker", () => {
    const assert = require("assert");
    const tracker = new assert.CallTracker();
    function f() {}
    const w = tracker.calls(f, 2);
    w(); w();
    let ok = "pass";
    try { tracker.verify(); } catch (e) { ok = e.name; }
    const t2 = new assert.CallTracker();
    function h() {}
    t2.calls(h, 1);
    let bad = "pass";
    try { t2.verify(); } catch (e) { bad = e.name; }
    return [typeof w, ok, bad, t2.report().length, typeof tracker.reset];
});
t("assert.partialDeepStrictEqual", () => {
    const assert = require("assert");
    const run = (a, b) => { try { assert.partialDeepStrictEqual(a, b); return "pass"; } catch (e) { return e.name; } };
    return [
        run({ a: 1, b: { c: 2, d: 3 } }, { a: 1, b: { c: 2 } }),
        run({ a: 1 }, { a: 2 }),
        run([1, 2, 3], [1, 3]),
        run([1, 2], [2, 1]),
        run(new Map([["a", 1], ["b", 2]]), new Map([["a", 1]])),
        run("x", "x"),
    ];
});
t("util.isDeepStrictEqual", () => [
    util.isDeepStrictEqual({ a: [1] }, { a: [1] }),
    util.isDeepStrictEqual({ a: 1 }, { a: "1" }),
    util.isDeepStrictEqual(NaN, NaN),
]);
t("util.inspect-depth", () => util.inspect({ a: { b: { c: { d: { e: 1 } } } } }));
t("util.inspect-hidden", () => {
    const o = { a: 1 };
    Object.defineProperty(o, "h", { value: 2, enumerable: false });
    return util.inspect(o, { showHidden: true });
});
t("util.getSystemErrorName", () => [util.getSystemErrorName(-2), util.getSystemErrorName(-13)]);
t("util.stripVTControlCharacters", () => util.stripVTControlCharacters("\u001b[31mred\u001b[0m plain"));
t("util.formatWithOptions", () => util.formatWithOptions({ colors: false }, "%s=%d", "x", 2));
t("assert.doesNotThrow", () => {
    const a = (() => { try { assert.doesNotThrow(() => 1); return "ok"; } catch (e) { return "fail"; } })();
    const b = (() => { try { assert.doesNotThrow(() => { throw new Error("x"); }); return "no"; } catch (e) { return e.code || e.name; } })();
    return [a, b];
});
t("assert.AssertionError", () => {
    const e = new assert.AssertionError({ message: "m", actual: 1, expected: 2, operator: "==" });
    return [e.name, e.code, e.message, e.actual, e.expected, e.operator];
});
t("events.listenerCount-static", () => {
    const em = new events.EventEmitter();
    em.on("x", () => {});
    return events.listenerCount(em, "x");
});
t("url.urlToHttpOptions", () => {
    const o = url.urlToHttpOptions(new URL("https://u:p@h:8/x?y=1"));
    return Object.keys(o).sort().map((k) => k + "=" + JSON.stringify(o[k]));
});

// Async cases: same order on both runtimes, printed after the sync ones.
ta("util.promisify-args", async () => {
    const fn = (a, b, c, cb) => cb(null, [a, b, c]);
    return await util.promisify(fn)(1, 2, 3);
});
ta("util.promisify-reject", async () => {
    try { await util.promisify((cb) => cb(new Error("boom")))(); return "resolved"; } catch (e) { return "rejected:" + e.message; }
});
ta("util.promisify-custom", async () => {
    const f = () => {};
    f[util.promisify.custom] = () => Promise.resolve("custom");
    return await util.promisify(f)();
});
ta("util.promisify-this", async () => {
    const obj = { v: 7, m(cb) { cb(null, this.v); } };
    return await util.promisify(obj.m.bind(obj))();
});

ta("assert.rejects", async () => {
    const v = await assert.rejects(async () => { throw new Error("boom"); }, /boom/);
    return String(v);
});
ta("assert.rejects-wrong", async () => {
    try { await assert.rejects(async () => { throw new Error("x"); }, /y/); return "resolved"; } catch (e) { return e.code || e.name; }
});
ta("assert.doesNotReject", async () => {
    const v = await assert.doesNotReject(async () => 1);
    try { await assert.doesNotReject(async () => { throw new Error("x"); }); return "resolved:" + String(v); } catch (e) { return "rejected:" + (e.code || e.name); }
});

ta("util.callbackify", async () => {
    return await new Promise((res) => util.callbackify(async (a, b) => a + b)(1, 2, (e, v) => res(e ? "err" : v)));
});
ta("util.callbackify-reject", async () => {
    return await new Promise((res) => util.callbackify(async () => { throw new Error("boom"); })((e, v) => res(e ? e.message : v)));
});

ta("events.once-args", async () => {    const em = new events.EventEmitter();
    setTimeout(() => em.emit("x", 1, "two"), 0);
    return await events.once(em, "x");
});
ta("fetch.formData-urlencoded", async () => {
    const r = new Response("a=1&b=x+y", { headers: { "content-type": "application/x-www-form-urlencoded" } });
    const fd = await r.formData();
    return [fd.get("a"), fd.get("b"), fd.has("c")];
});
ta("fetch.formData-multipart", async () => {
    const body = "--B\r\nContent-Disposition: form-data; name=\"a\"\r\n\r\n1\r\n" +
        "--B\r\nContent-Disposition: form-data; name=\"f\"; filename=\"x.txt\"\r\nContent-Type: text/plain\r\n\r\nhi\r\n--B--\r\n";
    const r = new Response(body, { headers: { "content-type": "multipart/form-data; boundary=B" } });
    const fd = await r.formData();
    const f = fd.get("f");
    return [fd.get("a"), f && f.size, await f.text()];
});
ta("fetch.formData-multipart-edge", async () => {
    const body = "--b1\r\nContent-Disposition: form-data; name=\"dup\"\r\n\r\n1\r\n" +
        "--b1\r\nContent-Disposition: form-data; name=\"dup\"\r\n\r\n2\r\n" +
        "--b1\r\nContent-Disposition: form-data; name=\"u\"\r\n\r\nh\u00e9llo \u4e16\u754c\r\n" +
        "--b1\r\nContent-Disposition: form-data; name=\"empty\"\r\n\r\n\r\n" +
        "--b1\r\nContent-Disposition: form-data; name=\"bin\"; filename=\"a.bin\"\r\nContent-Type: application/octet-stream\r\n\r\n\u0000\u0001\r\n--\r\n" +
        "--b1--\r\n";
    const fd = await new Response(body, { headers: { "content-type": "multipart/form-data; charset=utf-8; boundary=b1" } }).formData();
    const bin = fd.get("bin");
    return [fd.getAll("dup"), fd.get("u"), fd.get("empty"),
        Array.from(new Uint8Array(await bin.arrayBuffer()))];
});
ta("fetch.formData-request", async () => {
    const req = new Request("http://x/", { method: "POST", body: "k=v",
        headers: { "content-type": "application/x-www-form-urlencoded" } });
    return (await req.formData()).get("k");
});
ta("fetch.formData-invalid", async () => {
    try { await new Response("x", { headers: { "content-type": "text/plain" } }).formData(); return "no throw"; }
    catch (e) { return e.name; }
});
ta("events.once-reject", async () => {
    const em = new events.EventEmitter();
    setTimeout(() => em.emit("error", new Error("boom")), 0);
    try { await events.once(em, "x"); return "resolved"; } catch (e) { return "rejected:" + e.message; }
});

ta("als.across-immediate", async () => {
    const { AsyncLocalStorage } = require("async_hooks");
    const als = new AsyncLocalStorage();
    return await new Promise((res) => als.run({ v: 7 }, () => setImmediate(() => res(als.getStore() && als.getStore().v))));
});
ta("als.across-timeout", async () => {
    const { AsyncLocalStorage } = require("async_hooks");
    const als = new AsyncLocalStorage();
    return await new Promise((res) => als.run({ v: 8 }, () => setTimeout(() => res(als.getStore() && als.getStore().v), 0)));
});

// setImmediate is the check phase: after poll, before the next timers phase.
ta("timers.phase-order", async () => new Promise((res) => setTimeout(() => {
    const seq = [];
    setTimeout(() => { seq.push("timeout"); res(seq); }, 0);
    setImmediate(() => seq.push("immediate"));
}, 0)));
// Node drains the nextTick queue before every promise reaction; the layer's
// tick is a microtask, so a tick queued after a .then runs after it (KNOWN).
ta("process.nexttick-before-promise", async () => new Promise((res) => setTimeout(() => {
    const seq = [];
    const done = () => { if (seq.length === 2) res(seq); };
    Promise.resolve().then(() => { seq.push("promise"); done(); });
    process.nextTick(() => { seq.push("tick"); done(); });
}, 0)));
ta("timers.clear-immediate", async () => {
    const seq = [];
    const h = setImmediate(() => seq.push("ran"));
    clearImmediate(h);
    await new Promise((r) => setTimeout(r, 1));
    return seq;
});

// Streams carry every Next response, so the event order and callback contract
// are checked differentially, not just "it did not throw".
t("worker_threads.shape", () => {
    const wt = require("worker_threads");
    wt.setEnvironmentData("k", 7);
    return [typeof wt.BroadcastChannel, typeof wt.markAsUncloneable, typeof wt.markAsUntransferable,
        wt.getEnvironmentData("k"), typeof wt.SHARE_ENV, typeof wt.locks, typeof wt.resourceLimits];
});
t("events.addAbortListener", () => {
    const ac = new AbortController();
    let hits = 0;
    const d = events.addAbortListener(ac.signal, () => { hits++; });
    const disposeKey = (typeof Symbol === "function" && Symbol.dispose) || "dispose";
    const shape = typeof d[disposeKey];
    ac.abort();
    const after = hits;
    d[disposeKey]();
    return [shape, after, hits];
});
t("dns.promises-shape", () => ["lookup", "resolve", "resolve4"].map((k) => typeof require("dns").promises[k]));
ta("stream.duplexPair", async () => {
    const [a, b] = stream.duplexPair({ objectMode: true });
    const gotB = [], gotA = [];
    b.on("data", (x) => gotB.push(x));
    a.on("data", (x) => gotA.push(x));
    a.write("to-b"); b.write("to-a");
    await new Promise((r) => setTimeout(r, 50));
    a.destroy(); b.destroy();
    return [gotB, gotA];
});
t("stream.surface", () => ["isDestroyed", "isDisturbed", "isErrored", "isReadable", "isWritable",
    "addAbortSignal", "destroy", "compose", "setDefaultHighWaterMark", "getDefaultHighWaterMark",
    "Stream", "pipeline", "finished"].map((k) => k + ":" + typeof stream[k]));
ta("stream.pipeline-transform", async () => {
    const out = [];
    await new Promise((res, rej) => stream.pipeline(
        stream.Readable.from(["a", "b", "c"]),
        new stream.Transform({ transform(chunk, enc, cb) { cb(null, String(chunk).toUpperCase()); } }),
        new stream.Writable({ write(chunk, enc, cb) { out.push(String(chunk)); cb(); } }),
        (e) => (e ? rej(e) : res())
    ));
    return out;
});
ta("stream.finished", async () => {
    const p = new stream.PassThrough();
    p.resume(); // consume the readable side: finished() waits for both halves of a duplex
    const done = new Promise((res) => stream.finished(p, (e) => res(e ? "err" : "done")));
    p.end("x");
    return await done;
});
ta("stream.async-iterate", async () => {
    const out = [];
    for await (const c of stream.Readable.from([1, 2, 3], { objectMode: true })) out.push(c);
    return out;
});
ta("stream.readable-events", async () => {
    const seq = [];
    const r = new stream.Readable({ read() { this.push("x"); this.push(null); } });
    r.on("data", (d) => seq.push("data:" + d));
    r.on("end", () => seq.push("end"));
    r.on("close", () => seq.push("close"));
    await new Promise((res) => r.on("close", res));
    return seq;
});
ta("stream.write-callback-order", async () => {
    const seq = [];
    const w = new stream.Writable({
        write(c, e, cb) { seq.push("write:" + c); cb(); },
        final(cb) { seq.push("final"); cb(); },
    });
    w.write("a", () => seq.push("cb-a"));
    w.end("b", () => seq.push("cb-end"));
    await new Promise((res) => w.on("finish", res));
    return seq;
});
ta("stream.backpressure-drain", async () => {
    const seen = [];
    const w = new stream.Writable({ highWaterMark: 1, write(c, e, cb) { seen.push(String(c)); setTimeout(cb, 1); } });
    const more = w.write("a");
    const rejected = w.write("b");
    w.end("c");
    await new Promise((res) => w.on("finish", res));
    return [more, rejected, seen];
});
ta("stream.pipe-chain", async () => {
    const a = new stream.PassThrough();
    const b = new stream.PassThrough();
    const out = [];
    a.pipe(b).on("data", (d) => out.push(String(d)));
    a.end("hello");
    await new Promise((res) => b.on("end", res));
    return out;
});

ta("fs.async-roundtrip", async () => {
    const dir = "/tmp/qz-parity-async-" + process.pid + "-" + Math.random().toString(36).slice(2);
    try { fs.unlinkSync(dir + "/a.txt"); } catch (e) {}
    try { fs.rmdirSync(dir); } catch (e) {}
    fs.mkdirSync(dir, { recursive: true });
    const call = (fn, ...args) => new Promise((res, rej) => fn(...args, (e, v) => (e ? rej(e) : res(v))));
    await call(fs.writeFile, dir + "/a.txt", "hello");
    const text = await call(fs.readFile, dir + "/a.txt", "utf8");
    const names = await call(fs.readdir, dir);
    const st = await call(fs.stat, dir + "/a.txt");
    await call(fs.unlink, dir + "/a.txt");
    await call(fs.rmdir, dir);
    return [text, names, st.isFile(), st.size];
});

t("http.shape", () => [
    http.STATUS_CODES[404], http.STATUS_CODES[500],
    ["createServer", "request", "get", "Agent"].map((k) => k + ":" + typeof http[k]),
    typeof http.IncomingMessage, typeof http.ServerResponse,
]);
t("http.validate", () => {
    const http = require("http");
    const out = [];
    for (const v of ["x-ok", "bad name", "", undefined, 1]) {
        try { http.validateHeaderName(v); out.push("ok"); } catch (e) { out.push(e.code); }
    }
    for (const [n, v] of [["x", "ok"], ["x", "bad\nvalue"], ["x", undefined], ["x", 1], ["x", "é"], ["x", "\u0100"]]) {
        try { http.validateHeaderValue(n, v); out.push("ok"); } catch (e) { out.push(e.code); }
    }
    const server = http.createServer();
    out.push(server instanceof http.Server);
    const req = http.request({ host: "127.0.0.1", port: 1, path: "/" });
    out.push(req instanceof http.ClientRequest, req instanceof http.OutgoingMessage);
    req.on("error", () => {});
    req.destroy();
    return out;
});
t("http.agent-sockets", () => {
    const a = new http.Agent({ keepAlive: true, maxSockets: 3 });
    return [a.maxSockets, a.keepAlive, a.totalSocketCount, Object.keys(a.freeSockets).length];
});

(async () => {
    const asyncOut = [];
    for (const [name, fn] of asyncCases) {
        let value;
        // A case that never settles must be a visible "timeout", not a silent
        // exit: with no handles left Node exits 0 and the whole output vanishes.
        let timer;
        try {
            const timeout = new Promise((res) => { timer = setTimeout(() => res("timeout"), 5000); });
            value = await Promise.race([fn(), timeout]);
        } catch (e) {
            value = "throws:" + (e.code || e.name);
        } finally {
            clearTimeout(timer);
        }
        asyncOut.push(name + "=" + JSON.stringify(value));
    }
    console.log(syncOut.concat(asyncOut).join("\n"));
})();
