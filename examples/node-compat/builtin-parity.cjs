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
const { StringDecoder } = require("string_decoder");

const syncOut = [];
const asyncCases = [];
function t(name, fn) {
    let value;
    try {
        value = fn();
    } catch (e) {
        value = "throws:" + (e.code || e.name);
    }
    syncOut.push(name + "=" + JSON.stringify(value));
}
function ta(name, fn) { asyncCases.push([name, fn]); }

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

t("crypto.sha256", () => crypto.createHash("sha256").update("abc").digest("hex"));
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
    const dir = "/tmp/qz-parity-fixture";
    try { fs.unlinkSync(dir + "/a.txt"); } catch (e) {}
    try { fs.unlinkSync(dir + "/sub/b.txt"); } catch (e) {}
    try { fs.rmdirSync(dir + "/sub"); } catch (e) {}
    try { fs.rmdirSync(dir); } catch (e) {}
    fs.mkdirSync(dir + "/sub", { recursive: true });
    fs.writeFileSync(dir + "/a.txt", "hello");
    fs.writeFileSync(dir + "/sub/b.txt", "x");
    const names = fs.readdirSync(dir).sort();
    const stFile = fs.statSync(dir + "/a.txt");
    const stDir = fs.statSync(dir);
    const text = fs.readFileSync(dir + "/a.txt", "utf8");
    fs.unlinkSync(dir + "/a.txt");
    fs.unlinkSync(dir + "/sub/b.txt");
    fs.rmdirSync(dir + "/sub");
    fs.rmdirSync(dir);
    return [names, stFile.isFile(), stDir.isDirectory(), text];
});

// Additional shape cases from the module surface sweep.
t("path.format", () => [
    path.format({ dir: "/x", name: "a", ext: ".md" }), path.format({ root: "/", name: "a", ext: ".md" }),
    path.format({ base: "a.txt" }), path.format({ dir: "/x/", base: "a" }),
]);
t("qs.encode-decode", () => [qs.encode({ a: 1 }), qs.decode("a=1"), qs.encode === qs.stringify, qs.decode === qs.parse]);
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
ta("events.once-reject", async () => {
    const em = new events.EventEmitter();
    setTimeout(() => em.emit("error", new Error("boom")), 0);
    try { await events.once(em, "x"); return "resolved"; } catch (e) { return "rejected:" + e.message; }
});

(async () => {
    const asyncOut = [];
    for (const [name, fn] of asyncCases) {
        let value;
        try {
            value = await fn();
        } catch (e) {
            value = "throws:" + (e.code || e.name);
        }
        asyncOut.push(name + "=" + JSON.stringify(value));
    }
    console.log(syncOut.concat(asyncOut).join("\n"));
})();
