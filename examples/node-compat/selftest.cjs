// Node-compat self-test: exercises the layer's own semantics (no Next needed).
// Bundled together with the layer by selftest.mjs and run on qzjs; it must stay
// usable on a mock-libuv build, so it does not open sockets.
require("./index.ts");

const fs = require("fs");
const { Writable, Readable, PassThrough } = require("stream");

let failures = 0;
function check(name, fn) {
    try {
        fn();
        console.log("ok   " + name);
    } catch (e) {
        failures++;
        console.log("FAIL " + name + ": " + ((e && e.stack) || e));
    }
}
function eq(name, got, want) {
    const a = JSON.stringify(got), b = JSON.stringify(want);
    if (a !== b) throw new Error(name + " = " + a + ", want " + b);
}

const pending = [];
function checkAsync(name, fn) { pending.push({ name, fn }); }

async function run() {
    // The host has no stdin: the layer models an empty stream that ends once on
    // resume (pi's non-interactive path awaits stdin's end).
    checkAsync("process.stdin ends on resume", async () => {
        await new Promise((resolve, reject) => {
            process.stdin.once("end", resolve);
            process.stdin.resume();
            setTimeout(() => reject(new Error("stdin did not end")), 1000);
        });
    });
    // process.nextTick forwards the arguments after the callback (Node contract;
    // readable-stream's Writable finish path depends on it).
    checkAsync("process.nextTick forwards arguments", async () => {
        const got = await new Promise((resolve) => process.nextTick((a, b) => resolve([a, b]), 1, 2));
        eq("nextTick args", got, [1, 2]);
    });

    // Node drains the nextTick queue before promise reactions, including ticks
    // queued while draining: one microtask per callback would interleave p1.
    checkAsync("nextTick drains before promise reactions", async () => {
        const order = [];
        await new Promise((resolve) => {
            process.nextTick(() => {
                order.push("t1");
                process.nextTick(() => { order.push("t2"); resolve(); });
            });
            Promise.resolve().then(() => order.push("p1"));
        });
        eq("nextTick order (first two)", order.slice(0, 2), ["t1", "t2"]);
    });

    // A Writable must emit finish and call end()'s callback; before the nextTick
    // fix neither happened because needFinish received undefined.
    checkAsync("Writable end reaches finish", async () => {
        const chunks = [];
        const w = new Writable({ write(chunk, enc, cb) { chunks.push(String(chunk)); cb(); } });
        const finished = new Promise((resolve, reject) => { w.on("finish", resolve); w.on("error", reject); });
        const callback = new Promise((resolve) => w.end("hello", resolve));
        await Promise.all([finished, callback]);
        eq("written chunks", chunks, ["hello"]);
    });

    // pipe() end-to-end through readable-stream.
    checkAsync("PassThrough pipe", async () => {
        const pt = new PassThrough();
        let out = "";
        pt.on("data", (c) => { out += String(c); });
        const ended = new Promise((resolve) => pt.on("end", resolve));
        pt.write("ab");
        pt.end("cd");
        await ended;
        eq("piped text", out, "abcd");
    });

    // Directory require: file, package main, index (Node's LOAD_AS_DIRECTORY).
    check("require completes directory targets", () => {
        const dir = "/tmp/qz-compat-selftest-" + String(process.pid);
        fs.mkdirSync(dir + "/pkg-main", { recursive: true });
        fs.writeFileSync(dir + "/pkg-main/package.json", JSON.stringify({ main: "lib/entry.js" }));
        fs.mkdirSync(dir + "/pkg-main/lib", { recursive: true });
        fs.writeFileSync(dir + "/pkg-main/lib/entry.js", "module.exports = { via: 'main' };");
        fs.mkdirSync(dir + "/pkg-index", { recursive: true });
        fs.writeFileSync(dir + "/pkg-index/index.js", "module.exports = { via: 'index' };");
        // package.json "exports" without "main": Node resolves the "." entry with
        // the require condition (typebox ships import/default only).
        fs.mkdirSync(dir + "/pkg-exports", { recursive: true });
        fs.writeFileSync(dir + "/pkg-exports/package.json", JSON.stringify({
            exports: { ".": { import: "./esm.mjs", require: "./cjs-entry.js", default: "./fallback.js" } }
        }));
        fs.writeFileSync(dir + "/pkg-exports/cjs-entry.js", "module.exports = { via: 'exports-require' };");
        fs.writeFileSync(dir + "/pkg-exports/esm.mjs", "export default { via: 'exports-import' };");
        fs.writeFileSync(dir + "/pkg-exports/fallback.js", "module.exports = { via: 'exports-default' };");
        fs.writeFileSync(dir + "/plain.js", "module.exports = { value: 7 };");
        eq("package main", require(dir + "/pkg-main").via, "main");
        eq("index file", require(dir + "/pkg-index").via, "index");
        eq("package exports", require(dir + "/pkg-exports").via, "exports-require");
        eq("extensionless file", require(dir + "/plain").value, 7);
    });

    // Buffer encodings round-trip.
    check("Buffer encodings", () => {
        eq("hex", Buffer.from("6869", "hex").toString("utf8"), "hi");
        eq("base64", Buffer.from("hi").toString("base64"), "aGk=");
        eq("latin1", Buffer.from([0xe9]).toString("latin1"), "\u00e9");
        eq("byteLength", Buffer.byteLength("h\u00e9"), 3);
        // safer-buffer (bundled by Next) only trusts Buffer when this exists.
        eq("allocUnsafeSlow", Buffer.isBuffer(Buffer.allocUnsafeSlow(2)), true);
    });

    // Streaming zlib over the host's CompressionStream / DecompressionStream.
    if (process.env.QZ_LEAN === "1") console.log("skip zlib gzip round-trip (lean build)");
    else checkAsync("zlib gzip round-trip", async () => {
        const zlib = require("zlib");
        function through(stream, input) {
            return new Promise((resolve, reject) => {
                const chunks = [];
                stream.on("data", (c) => chunks.push(c));
                stream.on("end", () => resolve(Buffer.concat(chunks)));
                stream.on("error", reject);
                stream.end(input);
            });
        }
        const input = Buffer.from("hello hello hello");
        const gz = await through(zlib.createGzip(), input);
        if (gz.length === 0 || gz[0] !== 0x1f || gz[1] !== 0x8b) throw new Error("not gzip: " + gz.toString("hex"));
        eq("gunzip", (await through(zlib.createGunzip(), gz)).toString(), "hello hello hello");
    });

    // watchFile is polling by contract: a size change fires the listener.
    checkAsync("fs.watchFile polls changes", async () => {
        const p = "/tmp/qz-compat-watch-" + String(process.pid);
        fs.writeFileSync(p, "a");
        await new Promise((resolve, reject) => {
            const timer = setTimeout(() => reject(new Error("watchFile did not fire")), 2000);
            fs.watchFile(p, { interval: 20 }, (curr, prev) => {
                if (curr.size === prev.size) return;
                clearTimeout(timer);
                fs.unwatchFile(p);
                fs.unlinkSync(p);
                resolve();
            });
            setTimeout(() => fs.writeFileSync(p, "ab"), 40);
        });
    });

    // fs.watch polls: a new file in a watched directory emits "rename".
    checkAsync("fs.watch sees a new file", async () => {
        const d = "/tmp/qz-compat-watchdir-" + String(process.pid);
        fs.mkdirSync(d, { recursive: true });
        await new Promise((resolve, reject) => {
            const timer = setTimeout(() => reject(new Error("watch did not fire")), 3000);
            const w = fs.watch(d, (ev, name) => {
                if (ev === "rename" && name === "x.txt") {
                    clearTimeout(timer);
                    w.close();
                    fs.unlinkSync(d + "/x.txt");
                    fs.rmdirSync(d);
                    resolve();
                }
            });
            setTimeout(() => fs.writeFileSync(d + "/x.txt", "x"), 50);
        });
    });

    // recursive watch polls the whole tree and reports nested paths.
    checkAsync("fs.watch recursive sees nested file", async () => {
        const d = "/tmp/qz-compat-watchrec-" + String(process.pid);
        fs.mkdirSync(d + "/sub", { recursive: true });
        await new Promise((resolve, reject) => {
            const timer = setTimeout(() => reject(new Error("recursive watch did not fire")), 3000);
            const w = fs.watch(d, { recursive: true, interval: 50 }, (ev, name) => {
                if (ev === "rename" && name === "sub/x.txt") {
                    clearTimeout(timer);
                    w.close();
                    fs.unlinkSync(d + "/sub/x.txt");
                    fs.rmdirSync(d + "/sub");
                    fs.rmdirSync(d);
                    resolve();
                }
            });
            setTimeout(() => fs.writeFileSync(d + "/sub/x.txt", "x"), 100);
        });
    });

    // Async fs callback surface resolves through nextTick.
    checkAsync("fs callback API", async () => {
        const text = await new Promise((resolve, reject) => {
            fs.readFile("/tmp/qz-compat-selftest-" + String(process.pid) + "/pkg-index/index.js", "utf8",
                (err, data) => err ? reject(err) : resolve(data));
        });
        if (text.indexOf("via: 'index'") < 0) throw new Error("unexpected content: " + text);
    });

    for (const t of pending) {
        try {
            await t.fn();
            console.log("ok   " + t.name);
        } catch (e) {
            failures++;
            console.log("FAIL " + t.name + ": " + ((e && e.stack) || e));
        }
    }
    // The fixture tree under /tmp is this script's own; the outer driver only
    // removes its bundle dir, so clean it here (killed runs are handled by
    // tmpdir.mjs's stale sweep on the next run).
    try { fs.rmSync("/tmp/qz-compat-selftest-" + String(process.pid), { recursive: true, force: true }); } catch (e) {}
    console.log(failures === 0 ? "\nALL PASS" : "\n" + failures + " FAILED");
}

run();
