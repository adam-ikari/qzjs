// Builtin-module parity cases: run as-is on Node (the oracle) and through the
// compat layer on qzjs. Only deterministic, version-stable results belong here;
// each line is `<name>=<JSON>` so the driver can diff the two outputs line by line.
const path = require("path");
const url = require("url");
const qs = require("querystring");
const util = require("util");
const assert = require("assert");
const events = require("events");
const { StringDecoder } = require("string_decoder");

const out = [];
function t(name, fn) {
    let value;
    try {
        value = fn();
    } catch (e) {
        value = "throws:" + (e.code || e.name);
    }
    out.push(name + "=" + JSON.stringify(value));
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

t("qs.parse", () => qs.parse("a=1&b=x%20y&c&d=2&a=3"));
t("qs.stringify", () => qs.stringify({ a: 1, b: "x y", c: undefined, d: [1, 2] }));

t("sd.split-utf8", () => {
    const d = new StringDecoder("utf8");
    return d.write(Buffer.from([0xe2])) + d.write(Buffer.from([0x82, 0xac])) + d.end();
});
t("sd.invalid", () => new StringDecoder("utf8").write(Buffer.from([0x41, 0x80, 0x42])));

t("util.format", () => util.format("%s:%d:%j", "x", 42, { a: 1 }));
t("util.inspect", () => util.inspect({ a: [1, 2], b: "s" }));
t("util.types.isPromise", () => [util.types.isPromise(Promise.resolve()), util.types.isPromise({})]);

t("assert.throws-type", () => {
    try { assert.throws(() => { throw new TypeError("x"); }, TypeError); return "ok"; } catch (e) { return "fail"; }
});
t("assert.throws-value", () => {
    try { assert.throws(() => { throw new Error("boom"); }, /boom/); return "ok"; } catch (e) { return "fail"; }
});

t("events.once", () => typeof events.once);
t("events.listenerCount", () => {
    const em = new events.EventEmitter();
    em.on("x", () => {});
    em.on("x", () => {});
    return em.listenerCount("x");
});

t("buffer.concat", () => Buffer.concat([Buffer.from("ab"), Buffer.from("cd")]).toString("hex"));
t("buffer.isBuffer", () => [Buffer.isBuffer(Buffer.from("x")), Buffer.isBuffer(new Uint8Array(1))]);

console.log(out.join("\n"));
