// Node.js API polyfill, implemented on qzjs's WinterTC globals (pure JS fills what the qzc guest lacks).
// Convention: this module never news a global class that may not exist at runtime
// (the emitter's static analysis rejects it); it only attaches implementations to
// globalThis when they are missing.
declare const require: (id: string) => unknown;

const g: any = globalThis;

// ── Virtual process system (pure JS; no host internals, no shell) ─────────
// Node's process/os/child_process surfaces are simulated over a deterministic
// process table. JS child processes are carried by the public Worker model when
// available; no real shell or host process is executed.
if (!g.__qzProcSys) {
    interface VProc {
        pid: number; ppid: number; uid: number; gid: number;
        argv: string[]; cwd: string; env: any;
        state: "running" | "exited" | "killed";
        exitCode: number | null; signal: string | null;
        memory: any; cpu: any; resource: any;
    }
    const table = new Map<number, VProc>();
    let nextPid = 1000;
    const rootCwd = (g.env && typeof g.env.PWD === "string" && g.env.PWD) || "/";
    const mkResource = (): any => ({
        userCPUTime: 0, systemCPUTime: 0, maxRSS: 0, sharedMemorySize: 0,
        unsharedDataSize: 0, unsharedStackSize: 0, minorPageFault: 0,
        majorPageFault: 0, swappedOut: 0, fsRead: 0, fsWrite: 0,
        ipcSent: 0, ipcReceived: 0, signalsCount: 0,
        voluntaryContextSwitches: 0, involuntaryContextSwitches: 0,
    });
    const mkProc = (pid: number, ppid: number, argv: string[], opts?: any): VProc => {
        const o = opts || {};
        const p: VProc = {
            pid, ppid, uid: 1000, gid: 1000, argv,
            cwd: o.cwd !== undefined ? String(o.cwd) : rootCwd,
            env: o.env !== undefined ? o.env : (g.env || {}),
            state: "running", exitCode: null, signal: null,
            memory: { rss: 0, heapTotal: 0, heapUsed: 0, external: 0, arrayBuffers: 0 },
            cpu: { user: 0, system: 0 },
            resource: mkResource(),
        };
        table.set(pid, p);
        return p;
    };
    const root = mkProc(1, 1, ["qzjs", "/"]);
    root.memory.heapUsed = 4096;
    const procSys = {
        root, table,
        create: function (argv: string[], opts?: any): VProc {
            const pid = nextPid++;
            return mkProc(pid, root.pid, argv, opts);
        },
        lookup: function (pid: any): VProc {
            const p = table.get(Number(pid));
            if (!p) {
                const e: any = new Error("kill ESRCH");
                e.code = "ESRCH";
                throw e;
            }
            return p;
        },
        kill: function (pid: any, sig: any): boolean {
            const p = procSys.lookup(pid);
            const num = typeof sig === "number" ? sig : _sigNums[String(sig)];
            if (num === undefined) throw new Error("unknown signal: " + String(sig));
            if (num === 0) return p.state === "running";
            if (p.state === "running") {
                p.state = num === 9 ? "killed" : "killed";
                p.signal = typeof sig === "string" ? sig : null;
                p.exitCode = null;
            }
            return true;
        },
        finish: function (p: VProc, code: number, sig: string | null): void {
            p.state = sig ? "killed" : "exited";
            p.exitCode = sig ? null : code;
            p.signal = sig;
        },
    };
    g.__qzProcSys = procSys;
}

// Node's global is a self-reference of globalThis.
if (!g.global) g.global = g;

// Builtin module registry: shared by require and each module's registration.
if (!g.__nodeBuiltins) g.__nodeBuiltins = {};

// Minimal require: resolves only builtins registered by the compat layer. The file/package
// loader belongs to the module system and is installed by the caller's module system when
// needed (file and package resolution are not part of this layer).
// Must come before any library that requires builtins at load time (readable-stream does).
// Node allows a trailing slash on builtin names ("stream/", "process/"), normalized
// together with "node:stream".
if (!g.require) {
    // The real module loader (qzjs's built-in require): pin the reference first; the
    // g.require below replaces it (wrapper), and dynamic chunks still need the original.
    const qzRequire: any = g.require;
    // Directory of the file currently being loaded: relative requires inside a dynamic
    // chunk resolve against it. Kept global: this file is required repeatedly, and a new
    // closure must not lose the directory the outer load is using.
    let requireDir: string | undefined = g.__qzRequireDir;
    // The module cache lives globally: the caller (and a new closure when this file is
    // required again) shares one copy, otherwise the same chunk (e.g. turbopack runtime)
    // runs twice and top-level let/const is redeclared.
    if (!g.__qzModuleCache) g.__qzModuleCache = {};
    const moduleCache: Record<string, any> = g.__qzModuleCache;
    // Normalize to an absolute path: drop "." / ".." segments (the host fs path guard
    // rejects ".." even when it does not escape the directory).
    // Node-style completion over qzjs's synchronous fs. An existing directory must load
    // its package.json "main" or its index file ('../router/utils'); reading the directory
    // itself as a file is an EISDIR. statSync is optional: without it only plain files
    // resolve, instead of guessing that a directory is a file.
    function isDir(p: string): boolean {
        if (!g.qzjs.fs.existsSync(p)) return false;
        if (typeof g.qzjs.fs.statSync !== "function") return false;
        try { return g.qzjs.fs.statSync(p).type === "directory"; } catch (e) { return false; }
    }
    function tryIndex(p: string): string | undefined {
        for (const ext of [".js", ".json", ".mjs", ".cjs"]) {
            if (g.qzjs.fs.existsSync(p + "/index" + ext)) return p + "/index" + ext;
        }
        return undefined;
    }
    // package.json "exports": a string, a conditions object, a subpath map or
    // an array of fallbacks. Node's require resolves the "." subpath with the
    // "require" condition; jiti and other loaders ask for "import"/"default".
    function exportTarget(exp: any, conditions: string[]): string | undefined {
        if (typeof exp === "string") return exp;
        if (Array.isArray(exp)) {
            for (const item of exp) { const r = exportTarget(item, conditions); if (r !== undefined) return r; }
            return undefined;
        }
        if (exp && typeof exp === "object") {
            for (const key of Object.keys(exp)) {
                if (key === "default" || conditions.indexOf(key) >= 0) {
                    const r = exportTarget(exp[key], conditions);
                    if (r !== undefined) return r;
                }
            }
        }
        return undefined;
    }
    function tryDir(p: string, depth = 0): string | undefined {
        if (depth > 5 || !isDir(p)) return undefined;
        const pkgPath = p + "/package.json";
        if (g.qzjs.fs.existsSync(pkgPath)) {
            try {
                const pkg = JSON.parse(g.qzjs.fs.readFileSync(pkgPath));
                let target: string | undefined;
                if (pkg.exports !== undefined) {
                    const exp = pkg.exports;
                    const isSubpathMap = exp && typeof exp === "object" && !Array.isArray(exp)
                        && Object.keys(exp).some((k) => k.startsWith("."));
                    // Conditions active for a CommonJS require (Node: "node", "require", "default").
                    target = exportTarget(isSubpathMap ? exp["."] : exp, ["require", "node", "default"]);
                }
                if (target === undefined && pkg.main) target = pkg.main;
                // "." would recurse into the same directory forever.
                if (target && target !== "." && target !== "./") {
                    const resolvedTarget = resolvePath(p + "/" + target);
                    const resolved = tryFile(resolvedTarget) || tryDir(resolvedTarget, depth + 1);
                    if (resolved) return resolved;
                }
            } catch (e) { /* an unreadable manifest falls through to index */ }
        }
        return tryIndex(p);
    }
    function tryFile(p: string): string | undefined {
        if (g.qzjs.fs.existsSync(p) && !isDir(p)) return p;
        for (const ext of [".js", ".json", ".mjs", ".cjs"]) {
            if (g.qzjs.fs.existsSync(p + ext)) return p + ext;
        }
        return undefined;
    }
    function resolveFsPath(p: string): string | undefined { return tryFile(p) || tryDir(p); }
    function resolveNodeModules(from: string, spec: string): string {
        let dir = from;
        while (dir.length > 1) {
            const resolved = resolveFsPath(dir + "/node_modules/" + spec);
            if (resolved) return resolved;
            dir = dir.slice(0, dir.lastIndexOf("/")) || "/";
        }
        return spec;
    }
    function resolvePath(p: string): string {
        const out: string[] = [];
        for (const seg of p.split("/")) {
            if (seg === "" || seg === ".") continue;
            if (seg === "..") out.pop();
            else out.push(seg);
        }
        return "/" + out.join("/");
    }
    // Load one CJS file with Node semantics: the module object enters the cache first
    // (circular dependencies see the unfinished exports), module/exports are injected,
    // it is eval'ed under the real filename, and removed from the cache on failure.
    function loadFile(file: string): any {
        if (moduleCache[file]) return moduleCache[file].exports;
        const mod: any = { exports: {} };
        moduleCache[file] = mod;
        const saved = [g.module, g.exports, requireDir];
        g.module = mod; g.exports = mod.exports;
        const dir = file.slice(0, file.lastIndexOf("/")) || "/";
        // Updated only for the outermost file load: a nested chunk must not clobber the outer directory afterwards.
        const outerDir = saved[2];
        requireDir = g.__qzRequireDir = dir;
        try {
            // Match Node's CJS wrapper: execute in a function scope, not the global script
            // scope. Top-level let/const/class in a global eval become global lexical
            // bindings shared across scripts, so two chunks declaring the same name get a
            // "redeclaration" (common with turbopack chunks). The wrapper prefix is only the
            // function head, so the source's first statement is still the "use strict" directive itself.
            const fnSrc = "(function (exports, require, module, __filename, __dirname) {"
                + g.qzjs.fs.readFileSync(file) + "\n})";
            const fn: any = g.qzjs.evalScript(fnSrc, file);
            fn.call(mod.exports, mod.exports, g.require, mod, file, dir);
        } catch (e) { delete moduleCache[file]; console.log("LOAD-FAIL " + file + "\n  " + (e && e.name) + ": " + (e && e.message) + "\n" + String(e && e.stack).split("\n").slice(0,10).join("\n  ")); throw e; } finally { g.module = saved[0]; g.exports = saved[1]; requireDir = g.__qzRequireDir = outerDir; }
        return mod.exports;
    }
    g.require = function (spec: unknown): unknown {
        const name = String(spec).replace(/^node:/, "").replace(/\/$/, "");
        if (g.__nodeBuiltins[name]) return g.__nodeBuiltins[name];
        // A package name (not ./ ../ or absolute) is resolved from node_modules first and
        // then handed to the caller; bundled modules are handled by the caller's own require.
        if (name.charAt(0) !== "/" && name.charAt(0) !== "." && g.require.rootDir) {
            const resolved = resolveNodeModules(g.require.rootDir, name);
            if (resolved !== name) return loadFile(resolved);
        }
        // Next requires JSON manifests by absolute path at runtime (middleware-manifest etc.).
        // Static dependencies are already bundled by esbuild; this only fills in dynamic file
        // reads: JSON goes through sync fs, with the same shape as Node's require('.json')
        // (re-parsed every time, not cached).
        if (name.charAt(0) === "/" && /\.json$/.test(name) && g.qzjs.fs.existsSync(name)) {
            return JSON.parse(g.qzjs.fs.readFileSync(name));
        }
        // Next's server code requires page/route chunks by absolute path (paths assembled at
        // runtime). Static dependencies are bundled; this only fills in dynamic loading: JSON
        // manifests via sync fs; page chunks are turbopack CJS, executed after injecting
        // module/exports with a source-named eval, and relative requires resolve against the
        // referrer's directory (like Node).
        var file = name;
        if (file.charAt(0) !== "/" && requireDir) file = resolvePath(requireDir + "/" + file);
        // Extensionless and directory relative requires ('./work-async-storage-instance',
        // '../router/utils') are completed the Node way (file, then directory main/index).
        if (file.charAt(0) === "/") file = resolveFsPath(file) || file;
        if (file.charAt(0) === "/" && g.qzjs.fs.existsSync(file)) {
            if (/\.json$/.test(file)) return JSON.parse(g.qzjs.fs.readFileSync(file));
            // Each file loads once (Node's require cache): re-running a chunk such as the
            // turbopack runtime would be a SyntaxError from top-level let/const redeclaration.
            if (/\.(js|mjs|cjs)$/.test(file) && typeof g.qzjs.evalScript === "function") return loadFile(file);
        }
        const e: any = new Error("Cannot find module '" + spec + "'");
        e.code = "MODULE_NOT_FOUND";
        throw e;
    };
    // esbuild's CJS wrapper passes (exports, module, require) per module; when a module is
    // loaded dynamically these globals must point at that module (turbopack chunks rely on it).
    g.module = { exports: {} };
    g.exports = g.module.exports;
    // require.resolve must return a really existing path: Next's require-hook treats values
    // like path.dirname(resolve("styled-jsx/package.json")) as directories at load time.
    g.require.resolve = function (spec: unknown): string { return resolveNodeModules(g.require.rootDir || "/", String(spec)); };
    // Node's require.resolve carries a filename field (the turbopack runtime uses
    // path.resolve(__filename, ...) to find its own root). Without a real file it resolves to "/",
    // making every page/route chunk required by chunk path look in the wrong place.
    (g.require.resolve as any).filename = String(g.__qzEntryDir || (g.process && g.process.cwd ? g.process.cwd() : "/")) + "/.qz-entry.js";
    g.require.cache = moduleCache;
    // Root for package resolution: the standalone output is rooted at the entry directory
    // (server.js chdirs into it). Must be assigned after require is defined: the closure
    // above reads g.require.rootDir.
    g.require.rootDir = String(g.__qzEntryDir || (typeof __dirname !== "undefined" ? __dirname
        : (g.process && g.process.cwd ? g.process.cwd() : "/")));
}
// rootDir must also be visible on the global require: this file is required repeatedly,
// and old closures / other wrappers read the same object.
g.require.rootDir = g.require.rootDir || String(g.__qzEntryDir || "/");
// Next's config/TS hook reads and writes require.extensions (see next-config-ts/require-hook):
// it reads require.extensions['.js'] as oldJSHook at load time and also does
// `delete require.extensions[ext]` when uninstalling the hook. The compat require does not
// go through the extensions mechanism; provide Node's three default entries here; if
// something really loads through them, fail loudly instead of silently succeeding.
//
// Note: deregisterHook's delete really removes these keys, while the host require's
// extensions property itself cannot be deleted (delete fails silently) and nobody
// refills it, so the next read is undefined. Hence "fill once at startup" is not
// enough: restore missing keys after every deregisterHook.
if (!g.require.extensions) g.require.extensions = {};
// Store hook values behind accessors: deregisterHook's `delete require.extensions['.js']`
// only removes the accessor, the default hook value stays in the closure below and is
// reinstalled immediately after deletion (delete on an undeletable key still returns
// true, so waiting for "the next load" is not an option).
const requireHooks: Record<string, any> = g.__qzRequireHooks || (g.__qzRequireHooks = {});
function installExtensionAccessor(ext: string): void {
    Object.defineProperty(g.require.extensions, ext, {
        configurable: true, enumerable: true,
        get: function (): any { return requireHooks[ext]; },
        set: function (v: any): void { requireHooks[ext] = v; },
    });
}
// The entry file is itself a module: the compat require is provided by the caller's
// module system, and the host loader's default exports is empty, so copy the entry's
// real exports object onto module (the real consumer of require(".js") gets the API there).
if (g.module && g.exports && g.exports !== g.module.exports) g.module.exports = g.exports;
function seedRequireExtensions(): void {
    for (const ext of [".js", ".json", ".node"]) {
        if (typeof requireHooks[ext] !== "function") {
            requireHooks[ext] = function (_mod: unknown, filename: string): never {
                throw new Error("require.extensions['" + ext + "'] is not supported by the qzjs node-compat layer: " + filename);
            };
        }
        installExtensionAccessor(ext);
    }
}
seedRequireExtensions();
// The host module loader re-runs this file on every require, so keys removed by
// deregisterHook are restored on the next load (see above).

// readable-stream is loaded later in the stream section (see the comment there): at load
// time it requires buffer / events / string_decoder / process / stream, which must be registered already.
let rs: any;

// process.nextTick: Node drains this queue completely before promise reactions,
// and callbacks queued while draining run in the same drain. One microtask drives
// the queue instead of one per callback. Known limit: a tick queued *inside* a
// promise reaction still runs after reactions that were already queued (the host
// gives no hook between microtasks). Extra arguments are forwarded -- readable-stream's
// Writable finish path calls nextTick(fn, stream, state).
const tickQueue: Array<[any, any[]]> = [];
let tickScheduled = false;
function drainTicks(): void {
    tickScheduled = false;
    try {
        while (tickQueue.length) {
            const entry = tickQueue.shift() as [any, any[]];
            entry[0].apply(undefined, entry[1]);
        }
    } finally {
        if (tickQueue.length && !tickScheduled) { tickScheduled = true; queueMicrotask(drainTicks); }
    }
}
function nextTick(fn: any, ...args: any[]): void {
    tickQueue.push([fn, args]);
    if (!tickScheduled) { tickScheduled = true; queueMicrotask(drainTicks); }
}

// Signal names accepted by process.kill (Node also accepts numbers).
const _sigNums: Record<string, number> = {
    SIGHUP: 1, SIGINT: 2, SIGQUIT: 3, SIGKILL: 9, SIGUSR1: 10, SIGUSR2: 12,
    SIGPIPE: 13, SIGTERM: 15, SIGCHLD: 17, SIGCONT: 18, SIGSTOP: 19,
};
if (!g.process) {
    g.process = {
        env: g.env || {}, platform: "linux", version: "v22.0.0", versions: { node: "22.0.0" },
        argv: ["qzjs", "/"], argv0: "qzjs",
        pid: g.__qzProcSys.root.pid,
        ppid: g.__qzProcSys.root.ppid,
        execPath: "/usr/bin/qzjs",
        kill: function (pid: any, sig?: any): boolean {
            const name = sig === undefined ? "SIGTERM" : sig;
            return g.__qzProcSys.kill(Number(pid), name);
        },
        getuid: function (): number { return g.__qzProcSys.root.uid; },
        getgid: function (): number { return g.__qzProcSys.root.gid; },
        cwd: function () { return g.__qzProcSys.root.cwd; },
        nextTick: nextTick,
        // process.exit is uncatchable in Node. The runtime has no JS-visible exit, so
        // throw a marker the qzjs CLI recognizes and turns into the real exit code;
        // a user try/catch around it could still catch it (known limit).
        exit: function (code: number): never {
            const c = code === undefined ? (g.process.exitCode || 0) : Number(code) | 0;
            g.process.exitCode = c;
            const err: any = new Error("__QZ_EXIT__" + c + "__");
            err.code = "QZ_EXIT";
            throw err;
        },
    };
}
if (!g.process.nextTick) g.process.nextTick = nextTick;
// Node's require("process") returns the same process object (readable-stream uses it).
registerBuiltin("process", g.process);
// Node's require("console") is the console object (undici's mock layer requires it).
if (g.console) {
    if (!g.console.Console) g.console.Console = function Console(): any { return g.console; };
    registerBuiltin("console", g.console);
}

// ── UTF-8 codec (pure functions) ──────────────────────────────────────────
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

// ── Other byte encodings (the base of Buffer.toString) ────────────────────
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
function isUtf8Bytes(b: Uint8Array): boolean {
    let i = 0;
    while (i < b.length) {
        const c = b[i];
        if (c < 0x80) { i++; continue; }
        let n = 0;
        if ((c & 0xe0) === 0xc0) { if (c < 0xc2) return false; n = 1; }
        else if ((c & 0xf0) === 0xe0) n = 2;
        else if ((c & 0xf8) === 0xf0) { if (c > 0xf4) return false; n = 3; }
        else return false;
        if (i + n >= b.length) return false;
        for (let j = 1; j <= n; j++) if ((b[i + j] & 0xc0) !== 0x80) return false;
        i += n + 1;
    }
    return true;
}
function isAsciiBytes(b: Uint8Array): boolean {
    for (let i = 0; i < b.length; i++) if (b[i] > 0x7f) return false;
    return true;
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
    function bufferRangeError(what: string, value: any): RangeError {
        const e: any = new RangeError(`The value of "${what}" is out of range. Received ${value}`);
        e.code = "ERR_OUT_OF_RANGE";
        return e;
    }
    function bufferTypeError(what: string, got: any): TypeError {
        const e: any = new TypeError(`The "${what}" argument must be of type number. Received ${typeof got}`);
        e.code = "ERR_INVALID_ARG_TYPE";
        return e;
    }
    function bufferSizeError(bits: number): RangeError {
        const e: any = new RangeError(`Buffer size must be a multiple of ${bits}-bits`);
        e.code = "ERR_INVALID_BUFFER_SIZE";
        return e;
    }
    // Node validates the offset (number, integer, in bounds) before touching
    // the bytes; the numeric read/write family below all share that contract.
    function checkOffset(b: Uint8Array, offset: any, size: number): number {
        const o = offset === undefined ? 0 : offset;
        if (typeof o !== "number") throw bufferTypeError("offset", o);
        if (o < 0 || o % 1 !== 0 || o + size > b.length) throw bufferRangeError("offset", o);
        return o;
    }
    function checkInt(value: any, min: number, max: number): number {
        const v = typeof value === "number" ? value : Number(value);
        if (!(v >= min && v <= max)) throw bufferRangeError("value", value);
        return v;
    }
    function checkByteLength(byteLength: any): number {
        const n = typeof byteLength === "number" ? byteLength : Number(byteLength);
        if (!(n >= 1 && n <= 6 && n % 1 === 0)) throw bufferRangeError("byteLength", byteLength);
        return n;
    }
    const BIG_ZERO = BigInt(0);
    const BIG_U64_MAX = BigInt("18446744073709551615");
    const BIG_I64_MIN = BigInt("-9223372036854775808");
    const BIG_I64_MAX = BigInt("9223372036854775807");
    function checkBig(value: any, min: any, max: any): any {
        if (typeof value !== "bigint") {
            const e: any = new TypeError('The "value" argument must be of type bigint');
            e.code = "ERR_INVALID_ARG_TYPE";
            throw e;
        }
        if (value < min || value > max) throw bufferRangeError("value", value);
        return value;
    }
    function dataViewOf(b: Uint8Array): DataView {
        return new DataView(b.buffer, b.byteOffset, b.byteLength);
    }
    class Buffer extends Uint8Array {
        static from(value: any, encoding?: any, length?: number): Buffer {
            if (value instanceof ArrayBuffer && typeof encoding === "number") {
                const view = new Uint8Array(value, encoding, length === undefined ? value.byteLength - encoding : length);
                const b = new Buffer(view.length);
                b.set(view);
                return b;
            }
            const bytes = bytesFor(value, encoding);
            const b = new Buffer(bytes.length);
            b.set(bytes);
            return b;
        }
        static alloc(n: number, fill?: any): Buffer {
            const b = new Buffer(n);
            if (fill !== undefined) b.fill(fill);
            return b;
        }
        static allocUnsafe(n: number): Buffer { return new Buffer(n); }
        // Deprecated in Node but still probed by safer-buffer, which Next bundles:
        // without it safer-buffer wraps Buffer in a shim that only forwards four
        // statics, and Buffer.isBuffer / byteLength disappear at the call site.
        static allocUnsafeSlow(n: number): Buffer { return new Buffer(n); }
        static isBuffer(v: any): boolean { return v instanceof Buffer; }
        // Node's Buffer.compare: lexicographic byte order, -1 / 0 / 1.
        static compare(a: any, b: any): number {
            const ab: Uint8Array = a instanceof Uint8Array ? a : new Uint8Array(a);
            const bb: Uint8Array = b instanceof Uint8Array ? b : new Uint8Array(b);
            const n = Math.min(ab.length, bb.length);
            for (let i = 0; i < n; i++) if (ab[i] !== bb[i]) return ab[i] < bb[i] ? -1 : 1;
            return ab.length === bb.length ? 0 : (ab.length < bb.length ? -1 : 1);
        }
        compare(other: any): number { return Buffer.compare(this, other); }
        static byteLength(value: any, encoding?: any): number { return bytesFor(value, encoding).length; }
        static isEncoding(encoding: any): boolean {
            return /^(utf-?8|hex|base64|base64url|latin1|binary|ascii)$/i.test(String(encoding));
        }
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
        write(s: string, offset?: any, length?: any, encoding?: any): number {
            if (typeof offset === "string") { encoding = offset; offset = 0; length = undefined; }
            else if (typeof length === "string") { encoding = length; length = undefined; }
            const at = offset === undefined ? 0 : Math.trunc(offset);
            if (at < 0 || at > this.length) throw bufferRangeError("offset", offset);
            const bytes = bytesFor(s, encoding);
            const avail = this.length - at;
            let n = length === undefined ? bytes.length : Math.min(Math.trunc(length), bytes.length);
            if (n > avail) n = avail;
            this.set(bytes.subarray(0, n), at);
            return n;
        }
        // Uint8Array#fill coerces a string to NaN (a zero byte), and Buffer users
        // write patterns: strings with an encoding, byte sequences, or one byte.
        fill(value: any, offset?: any, end?: any, encoding?: any): any {
            if (typeof offset === "string") { encoding = offset; offset = 0; end = this.length; }
            else if (typeof end === "string") { encoding = end; end = this.length; }
            const start = offset === undefined ? 0 : Math.trunc(offset);
            const stop = end === undefined ? this.length : Math.trunc(end);
            if (start < 0 || stop < 0) throw bufferRangeError(start < 0 ? "offset" : "end", start < 0 ? offset : end);
            const pattern = typeof value === "number" ? [value & 0xff] : bytesFor(value, encoding);
            const from = Math.min(start, this.length);
            const to = Math.min(stop, this.length);
            for (let i = from; i < to; i++) this[i] = pattern.length ? pattern[(i - from) % pattern.length] : 0;
            return this;
        }
        toJSON(): any { return { type: "Buffer", data: Array.from(this) }; }
        // Uint8Array#indexOf compares one element, so without these the layer
        // silently answers -1 for every subsequence search. Consumers such as
        // Next's indexOfUint8Array then fail to find `</head>` and prepend the
        // head insertion before the doctype. Node's argument shapes: a number is
        // one byte, a string is encoded (utf8 by default), a Buffer/Uint8Array is
        // a byte sequence; a negative offset counts from the end.
        indexOf(value: any, byteOffset?: any, encoding?: any): number {
            if (typeof byteOffset === "string") { encoding = byteOffset; byteOffset = undefined; }
            let at = byteOffset === undefined || isNaN(byteOffset) ? 0 : Math.trunc(byteOffset);
            if (at < 0) at = Math.max(this.length + at, 0);
            if (at > this.length) at = this.length;
            if (typeof value === "number") {
                const byte = value & 0xff;
                for (let i = at; i < this.length; i++) if (this[i] === byte) return i;
                return -1;
            }
            const needle = bytesFor(value, encoding);
            if (needle.length === 0) return at;
            for (let i = at; i + needle.length <= this.length; i++) {
                let j = 0;
                while (j < needle.length && this[i + j] === needle[j]) j++;
                if (j === needle.length) return i;
            }
            return -1;
        }
        lastIndexOf(value: any, byteOffset?: any, encoding?: any): number {
            if (typeof byteOffset === "string") { encoding = byteOffset; byteOffset = undefined; }
            let at = byteOffset === undefined || isNaN(byteOffset) ? this.length : Math.trunc(byteOffset);
            if (at < 0) at = this.length + at;
            if (at < 0) at = 0;
            if (at > this.length) at = this.length;
            if (typeof value === "number") {
                const byte = value & 0xff;
                for (let i = Math.min(at, this.length - 1); i >= 0; i--) if (this[i] === byte) return i;
                return -1;
            }
            const needle = bytesFor(value, encoding);
            if (needle.length === 0) return at;
            for (let i = Math.min(at, this.length - needle.length); i >= 0; i--) {
                let j = 0;
                while (j < needle.length && this[i + j] === needle[j]) j++;
                if (j === needle.length) return i;
            }
            return -1;
        }
        includes(value: any, byteOffset?: any, encoding?: any): boolean {
            return this.indexOf(value, byteOffset, encoding) !== -1;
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
        // Numeric accessors: Node's Buffer API, implemented over DataView.
        readUInt8(offset?: number): number { return this[checkOffset(this, offset, 1)]; }
        readUInt16LE(offset?: number): number { return dataViewOf(this).getUint16(checkOffset(this, offset, 2), true); }
        readUInt16BE(offset?: number): number { return dataViewOf(this).getUint16(checkOffset(this, offset, 2), false); }
        readUInt32LE(offset?: number): number { return dataViewOf(this).getUint32(checkOffset(this, offset, 4), true); }
        readUInt32BE(offset?: number): number { return dataViewOf(this).getUint32(checkOffset(this, offset, 4), false); }
        readInt8(offset?: number): number {
            const v = this[checkOffset(this, offset, 1)];
            return v > 0x7f ? v - 0x100 : v;
        }
        readInt16LE(offset?: number): number { return dataViewOf(this).getInt16(checkOffset(this, offset, 2), true); }
        readInt16BE(offset?: number): number { return dataViewOf(this).getInt16(checkOffset(this, offset, 2), false); }
        readInt32LE(offset?: number): number { return dataViewOf(this).getInt32(checkOffset(this, offset, 4), true); }
        readInt32BE(offset?: number): number { return dataViewOf(this).getInt32(checkOffset(this, offset, 4), false); }
        readUIntLE(offset: number, byteLength: number): number {
            const n = checkByteLength(byteLength);
            const o = checkOffset(this, offset, n);
            let v = 0;
            for (let i = 0; i < n; i++) v += this[o + i] * Math.pow(2, 8 * i);
            return v;
        }
        readUIntBE(offset: number, byteLength: number): number {
            const n = checkByteLength(byteLength);
            const o = checkOffset(this, offset, n);
            let v = 0;
            for (let i = 0; i < n; i++) v = v * 256 + this[o + i];
            return v;
        }
        readIntLE(offset: number, byteLength: number): number {
            const n = checkByteLength(byteLength);
            const v = this.readUIntLE(offset, n);
            return v >= Math.pow(2, 8 * n - 1) ? v - Math.pow(2, 8 * n) : v;
        }
        readIntBE(offset: number, byteLength: number): number {
            const n = checkByteLength(byteLength);
            const v = this.readUIntBE(offset, n);
            return v >= Math.pow(2, 8 * n - 1) ? v - Math.pow(2, 8 * n) : v;
        }
        readBigUInt64LE(offset?: number): any { return dataViewOf(this).getBigUint64(checkOffset(this, offset, 8), true); }
        readBigUInt64BE(offset?: number): any { return dataViewOf(this).getBigUint64(checkOffset(this, offset, 8), false); }
        readBigInt64LE(offset?: number): any { return dataViewOf(this).getBigInt64(checkOffset(this, offset, 8), true); }
        readBigInt64BE(offset?: number): any { return dataViewOf(this).getBigInt64(checkOffset(this, offset, 8), false); }
        readFloatLE(offset?: number): number { return dataViewOf(this).getFloat32(checkOffset(this, offset, 4), true); }
        readFloatBE(offset?: number): number { return dataViewOf(this).getFloat32(checkOffset(this, offset, 4), false); }
        readDoubleLE(offset?: number): number { return dataViewOf(this).getFloat64(checkOffset(this, offset, 8), true); }
        readDoubleBE(offset?: number): number { return dataViewOf(this).getFloat64(checkOffset(this, offset, 8), false); }
        writeUInt8(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 1);
            this[o] = checkInt(value, 0, 0xff) & 0xff;
            return o + 1;
        }
        writeUInt16LE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 2);
            dataViewOf(this).setUint16(o, checkInt(value, 0, 0xffff), true);
            return o + 2;
        }
        writeUInt16BE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 2);
            dataViewOf(this).setUint16(o, checkInt(value, 0, 0xffff), false);
            return o + 2;
        }
        writeUInt32LE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 4);
            dataViewOf(this).setUint32(o, checkInt(value, 0, 0xffffffff), true);
            return o + 4;
        }
        writeUInt32BE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 4);
            dataViewOf(this).setUint32(o, checkInt(value, 0, 0xffffffff), false);
            return o + 4;
        }
        writeInt8(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 1);
            const v = checkInt(value, -0x80, 0x7f);
            this[o] = v < 0 ? v + 0x100 : v;
            return o + 1;
        }
        writeInt16LE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 2);
            dataViewOf(this).setInt16(o, checkInt(value, -0x8000, 0x7fff), true);
            return o + 2;
        }
        writeInt16BE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 2);
            dataViewOf(this).setInt16(o, checkInt(value, -0x8000, 0x7fff), false);
            return o + 2;
        }
        writeInt32LE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 4);
            dataViewOf(this).setInt32(o, checkInt(value, -0x80000000, 0x7fffffff), true);
            return o + 4;
        }
        writeInt32BE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 4);
            dataViewOf(this).setInt32(o, checkInt(value, -0x80000000, 0x7fffffff), false);
            return o + 4;
        }
        writeUIntLE(value: number, offset: number, byteLength: number): number {
            const n = checkByteLength(byteLength);
            const o = checkOffset(this, offset, n);
            let v = checkInt(value, 0, Math.pow(2, 8 * n) - 1);
            for (let i = 0; i < n; i++) { this[o + i] = v % 256; v = Math.floor(v / 256); }
            return o + n;
        }
        writeUIntBE(value: number, offset: number, byteLength: number): number {
            const n = checkByteLength(byteLength);
            const o = checkOffset(this, offset, n);
            let v = checkInt(value, 0, Math.pow(2, 8 * n) - 1);
            for (let i = n - 1; i >= 0; i--) { this[o + i] = v % 256; v = Math.floor(v / 256); }
            return o + n;
        }
        writeIntLE(value: number, offset: number, byteLength: number): number {
            const n = checkByteLength(byteLength);
            let v = checkInt(value, -Math.pow(2, 8 * n - 1), Math.pow(2, 8 * n - 1) - 1);
            if (v < 0) v += Math.pow(2, 8 * n);
            return this.writeUIntLE(v, offset, n);
        }
        writeIntBE(value: number, offset: number, byteLength: number): number {
            const n = checkByteLength(byteLength);
            let v = checkInt(value, -Math.pow(2, 8 * n - 1), Math.pow(2, 8 * n - 1) - 1);
            if (v < 0) v += Math.pow(2, 8 * n);
            return this.writeUIntBE(v, offset, n);
        }
        writeBigUInt64LE(value: any, offset?: number): number {
            const o = checkOffset(this, offset, 8);
            dataViewOf(this).setBigUint64(o, checkBig(value, BIG_ZERO, BIG_U64_MAX), true);
            return o + 8;
        }
        writeBigUInt64BE(value: any, offset?: number): number {
            const o = checkOffset(this, offset, 8);
            dataViewOf(this).setBigUint64(o, checkBig(value, BIG_ZERO, BIG_U64_MAX), false);
            return o + 8;
        }
        writeBigInt64LE(value: any, offset?: number): number {
            const o = checkOffset(this, offset, 8);
            dataViewOf(this).setBigInt64(o, checkBig(value, BIG_I64_MIN, BIG_I64_MAX), true);
            return o + 8;
        }
        writeBigInt64BE(value: any, offset?: number): number {
            const o = checkOffset(this, offset, 8);
            dataViewOf(this).setBigInt64(o, checkBig(value, BIG_I64_MIN, BIG_I64_MAX), false);
            return o + 8;
        }
        writeFloatLE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 4);
            dataViewOf(this).setFloat32(o, value, true);
            return o + 4;
        }
        writeFloatBE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 4);
            dataViewOf(this).setFloat32(o, value, false);
            return o + 4;
        }
        writeDoubleLE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 8);
            dataViewOf(this).setFloat64(o, value, true);
            return o + 8;
        }
        writeDoubleBE(value: number, offset?: number): number {
            const o = checkOffset(this, offset, 8);
            dataViewOf(this).setFloat64(o, value, false);
            return o + 8;
        }
        swap16(): any {
            if (this.length % 2 !== 0) throw bufferSizeError(16);
            for (let i = 0; i + 1 < this.length; i += 2) { const t = this[i]; this[i] = this[i + 1]; this[i + 1] = t; }
            return this;
        }
        swap32(): any {
            if (this.length % 4 !== 0) throw bufferSizeError(32);
            for (let i = 0; i < this.length; i += 4) {
                let t = this[i]; this[i] = this[i + 3]; this[i + 3] = t;
                t = this[i + 1]; this[i + 1] = this[i + 2]; this[i + 2] = t;
            }
            return this;
        }
        swap64(): any {
            if (this.length % 8 !== 0) throw bufferSizeError(64);
            for (let i = 0; i < this.length; i += 8) {
                for (let j = 0; j < 4; j++) { const t = this[i + j]; this[i + j] = this[i + 7 - j]; this[i + 7 - j] = t; }
            }
            return this;
        }
    }
    g.Buffer = Buffer;
}
// Pin our own Buffer: some bundles replace globalThis.Buffer at runtime
// (Next's buffer polyfill is SafeBuffer, which lacks the static methods).
if (!g.__qzBuffer) g.__qzBuffer = g.Buffer;

// ── path ──────────────────────────────────────────────────────────────────
const path = {
    sep: "/",
    // POSIX path list separator, the counterpart of sep.
    delimiter: ":",
    // Fixed parameters rather than rest: the wasm-side dynamic method call (method_call)
    // does not pack arguments from the 5th on for now, and a rest array would lose them
    // (emitter limitation). The 8-segment path cap is enough for the demo.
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
        // Node keeps one trailing slash unless the result is the root.
        const trailing = p.length > 1 && p.endsWith("/");
        const out: string[] = [];
        for (const seg of p.split("/")) {
            if (seg === "" || seg === ".") continue;
            if (seg === "..") { if (out.length && out[out.length - 1] !== "..") out.pop(); else if (!abs) out.push(".."); }
            else out.push(seg);
        }
        let r = (abs ? "/" : "") + out.join("/") || (abs ? "/" : ".");
        if (trailing && r !== "/" && !r.endsWith("/")) r += "/";
        return r;
    },
    format: function (p: any): string {
        const o = p || {};
        const dir = o.dir || o.root;
        const base = o.base || (o.name || "") + (o.ext || "");
        if (!dir) return base;
        // Node concatenates directly only when the dir is the object's root;
        // a dir that already ends with a separator still gets another one.
        return dir === o.root ? dir + base : dir + "/" + base;
    },
    toNamespacedPath: function (p: any): any { return p; },
    _makeLong: function (p: any): any { return p; },
    parse: function (p: string): any {
        // POSIX: root, then dir/base split at the last slash, then ext/name.
        const root = p.charAt(0) === "/" ? "/" : "";
        const rest = root ? p.slice(1) : p;
        const i = rest.lastIndexOf("/");
        const base = i < 0 ? rest : rest.slice(i + 1);
        const dirPart = i < 0 ? "" : rest.slice(0, i);
        const dir = root ? "/" + dirPart : dirPart;
        const ext = path.extname(base);
        const name = ext ? base.slice(0, base.length - ext.length) : base;
        return { root: root, dir: dir, base: base, ext: ext, name: name };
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
// Node's path.posix is the same module on POSIX platforms.
if (!g.path.posix) g.path.posix = g.path;
if (!g.path.win32) g.path.win32 = g.path;
registerBuiltin("path", g.path);
registerBuiltin("path/posix", g.path.posix);
registerBuiltin("path/win32", g.path.win32);

// Node's module builtin: Next's require-hook reads prototype.require and _resolveFilename
// and patches them. Provide the minimal patchable shape; real resolution still delegates
// to the compat require.
(function (): void {
    // Node's Module constructor initializes the instance fields loaders rely on:
    // jiti does `const m = new Module(id)` and evaluates the module body with
    // `m.exports` as the CommonJS `exports` object. A bare constructor left it
    // undefined, so the first `Object.defineProperty(exports, ...)` threw
    // "not an object" and every TypeScript extension failed to load.
    const Module: any = function Module(this: any, id?: string): void {
        this.id = id === undefined ? "" : String(id);
        this.path = id === undefined ? "" : g.path.dirname(String(id));
        this.exports = {};
        this.filename = null;
        this.loaded = false;
        this.children = [];
    };
    Module.prototype.require = g.require;
    Module._resolveFilename = function (request: string): string { return g.require.resolve(request); };
    // Node's module builtin is the Module class itself: the class is its own
    // `.Module` property, and jiti constructs instances via `new mod.Module(id)`.
    Module.Module = Module;
    Module._nodeModulePaths = function (from: string): string[] {
        const out: string[] = [];
        let dir = String(from);
        while (dir.length > 1) {
            if (dir.slice(-13) !== "/node_modules") out.push((dir === "/" ? "" : dir) + "/node_modules");
            const at = dir.lastIndexOf("/");
            dir = at > 0 ? dir.slice(0, at) : "/";
        }
        out.push("/node_modules");
        return out;
    };
    // createRequire(filename): Next's edge-runtime sandbox builds a require bound
    // to the middleware bundle's own file. Builtins ignore the location; package
    // ids resolve from that file's directory through the compat resolver.
    function createRequire(filename: any): any {
        let from = String(filename && filename.href ? filename.href : filename);
        if (from.startsWith("file://")) from = decodeURIComponent(from.slice(7));
        const dir = from.slice(0, from.lastIndexOf("/")) || "/";
        const req: any = function (spec: any): any {
            const prev = g.require.rootDir;
            g.require.rootDir = dir;
            try { return g.require(spec); } finally { g.require.rootDir = prev; }
        };
        req.resolve = function (spec: any): string {
            const prev = g.require.rootDir;
            g.require.rootDir = dir;
            try { return g.require.resolve(spec); } finally { g.require.rootDir = prev; }
        };
        req.cache = g.require.cache;
        req.extensions = g.require.extensions;
        return req;
    }
    Module.createRequire = createRequire;
    Module.createRequireFromPath = createRequire;
    Module.isBuiltin = function (name: string): boolean { return !!g.__nodeBuiltins[String(name).replace(/^node:/, "")]; };
    Module.builtinModules = Object.keys(g.__nodeBuiltins);
    registerBuiltin("module", Module);
})();

// diagnostics_channel: undici (fetch inside the edge runtime) publishes its
// request lifecycle on named channels. The channel objects and subscriber list
// are all consumers need; AsyncLocalStorage integration is a no-op here.
(function (): void {
    const channels: Record<string, any> = {};
    function Channel(this: any, name: string): void {
        this.name = name;
        this._subscribers = [];
    }
    Object.defineProperty(Channel.prototype, "hasSubscribers", {
        get: function (this: any): boolean { return this._subscribers.length > 0; },
        configurable: true,
    });
    Channel.prototype.subscribe = function (this: any, fn: any): void {
        if (this._subscribers.indexOf(fn) < 0) this._subscribers.push(fn);
    };
    Channel.prototype.unsubscribe = function (this: any, fn: any): void {
        const i = this._subscribers.indexOf(fn);
        if (i >= 0) this._subscribers.splice(i, 1);
    };
    Channel.prototype.publish = function (this: any, message: any): void {
        const subs = this._subscribers.slice();
        for (let i = 0; i < subs.length; i++) {
            // Node isolates a throwing subscriber: it must not break the publisher.
            try { subs[i](message); } catch (e) { if (g.reportError) g.reportError(e); }
        }
    };
    Channel.prototype.bindStore = function (store: any, fn: any): any { return fn; };
    Channel.prototype.runStores = function (store: any, fn: any, thisArg: any, ...args: any[]): any {
        return fn.apply(thisArg, args);
    };
    function channel(name: string): any { return channels[name] || (channels[name] = new Channel(name)); }
    // tracingChannel: a bundle of start/end/asyncStart/asyncEnd/error channels.
    // Consumers that never subscribe (lru-cache) only need the shape and the
    // trace* helpers to run the callback.
    function tracingChannel(name: string): any {
        const tc: any = {
            start: channel(name + ":start"),
            end: channel(name + ":end"),
            asyncStart: channel(name + ":asyncStart"),
            asyncEnd: channel(name + ":asyncEnd"),
            error: channel(name + ":error"),
            subscribe: function (fn: any): void { tc.start.subscribe(fn); },
            unsubscribe: function (fn: any): void { tc.start.unsubscribe(fn); },
            traceSync: function (fn: any, context: any, thisArg: any, ...args: any[]): any { return fn.apply(thisArg, args); },
            tracePromise: function (fn: any, context: any, thisArg: any, ...args: any[]): any { return Promise.resolve(fn.apply(thisArg, args)); },
            traceCallback: function (fn: any, context: any, thisArg: any, ...args: any[]): any {
                const cb = args.pop();
                args.push(function (this: any, ...rest: any[]): any { return cb.apply(this, rest); });
                return fn.apply(thisArg, args);
            },
        };
        Object.defineProperty(tc, "hasSubscribers", {
            get: function (): boolean { return ["start", "end", "asyncStart", "asyncEnd", "error"].some((k) => tc[k].hasSubscribers); },
        });
        return tc;
    }
    registerBuiltin("diagnostics_channel", {
        Channel: Channel,
        channel: channel,
        tracingChannel: tracingChannel,
        subscribe: function (name: string, fn: any): void { channel(name).subscribe(fn); },
        unsubscribe: function (name: string, fn: any): void { channel(name).unsubscribe(fn); },
        hasSubscribers: function (name: string): boolean { return channel(name).hasSubscribers; },
    });
})();

// cwd is virtual state inside the compat layer: qzjs has no process-level cwd.
// next standalone's server.js first does process.chdir(__dirname), and later relative
// fs paths are resolved against process.cwd() by the compat fs module.
if (!g.process.chdir) {
    let cwd = g.process.cwd ? g.process.cwd() : "/";
    g.process.cwd = function (): string { return cwd; };
    g.process.chdir = function (p: string): void { cwd = path.resolve(cwd, String(p)); };
}

// ── EventEmitter ─────────────────────────────────────────────────────────
if (!g.EventEmitter) {
    // Must be an ES5-style function constructor: readable-stream's Stream calls
    // `EE.call(this, opts)` on the parent, which an ES class cannot do
    // （TypeError: class constructors must be invoked with 'new'）。
    type Listener = (...args: unknown[]) => void;
    interface EmitterLike {
        _events: Record<string, Listener[]>;
        _maxListeners?: number;
        on(name: string, fn: Listener): EmitterLike;
        prependListener(name: string, fn: Listener): EmitterLike;
        off(name: string, fn: Listener): EmitterLike;
    }
    function EventEmitter(this: EmitterLike): void {
        this._events = {};
    }
    EventEmitter.prototype.on = function (this: EmitterLike, name: string, fn: Listener): EmitterLike {
        (this._events[name] = this._events[name] || []).push(fn);
        return this;
    };
    EventEmitter.prototype.addListener = EventEmitter.prototype.on;
    EventEmitter.prototype.prependListener = function (this: EmitterLike, name: string, fn: Listener): EmitterLike {
        (this._events[name] = this._events[name] || []).unshift(fn);
        return this;
    };
    EventEmitter.prototype.once = function (this: EmitterLike, name: string, fn: Listener): EmitterLike {
        const self: EmitterLike = this;
        const wrap = function (...args: unknown[]): void { self.off(name, wrap); fn.apply(self, args); };
        return this.on(name, wrap);
    };
    EventEmitter.prototype.prependOnceListener = function (this: EmitterLike, name: string, fn: Listener): EmitterLike {
        const self: EmitterLike = this;
        const wrap = function (...args: unknown[]): void { self.off(name, wrap); fn.apply(self, args); };
        return this.prependListener(name, wrap);
    };
    EventEmitter.prototype.off = function (this: EmitterLike, name: string, fn: Listener): EmitterLike {
        const list = this._events[name] || [];
        this._events[name] = list.filter((x: Listener) => x !== fn);
        return this;
    };
    EventEmitter.prototype.removeListener = EventEmitter.prototype.off;
    EventEmitter.prototype.removeAllListeners = function (this: EmitterLike, name?: string): EmitterLike {
        if (name === undefined) this._events = {};
        else delete this._events[name];
        return this;
    };
    EventEmitter.prototype.listenerCount = function (this: EmitterLike, name: string): number {
        return (this._events[name] || []).length;
    };
    EventEmitter.prototype.listeners = function (this: EmitterLike, name: string): Listener[] {
        return (this._events[name] || []).slice();
    };
    EventEmitter.prototype.rawListeners = EventEmitter.prototype.listeners;
    EventEmitter.prototype.eventNames = function (this: EmitterLike): string[] {
        return Object.keys(this._events);
    };
    EventEmitter.prototype.setMaxListeners = function (this: EmitterLike, n: number): EmitterLike {
        this._maxListeners = n;
        return this;
    };
    EventEmitter.prototype.getMaxListeners = function (this: EmitterLike): number {
        return this._maxListeners === undefined ? 10 : this._maxListeners;
    };
    EventEmitter.prototype.emit = function (this: EmitterLike, name: string, ...args: unknown[]): boolean {
        // Node calls every listener with the emitter as `this`; stream internals
        // rely on it (Transform's 'prefinish' listener reads this._final).
        for (const fn of (this._events[name] || []).slice()) fn.apply(this, args);
        return true;
    };
    g.EventEmitter = EventEmitter;
}

// ── os / crypto ─────────────────────────────────────────────────────────
if (!g.os) g.os = { platform: function () { return "linux"; }, tmpdir: function () { return "/tmp"; }, EOL: "\n" };
registerBuiltin("os", g.os);
// Some hosts define crypto as a read-only getter: assign only when missing.
if (!g.crypto) g.crypto = {};
if (!g.crypto.randomUUID) {
    g.crypto.randomUUID = function (): string {
        const b = new Uint8Array(16);
        if (typeof g.crypto.getRandomValues === "function") g.crypto.getRandomValues(b);
        else for (let i = 0; i < 16; i++) b[i] = (Math.random() * 256) | 0;   // demo only, not secure randomness
        b[6] = (b[6] & 0x0f) | 0x40; b[8] = (b[8] & 0x3f) | 0x80;
        const h = Array.from(b).map((x: number) => (x < 16 ? "0" : "") + x.toString(16)).join("");
        return h.slice(0, 8) + "-" + h.slice(8, 12) + "-" + h.slice(12, 16) + "-" + h.slice(16, 20) + "-" + h.slice(20);
    };
}
// ── Other builtin modules (Node shape, implemented over qzjs globals) ────
function registerBuiltin(name: string, value: any): void {
    if (!g.__nodeBuiltins[name]) g.__nodeBuiltins[name] = value;
}

if (g.EventEmitter) {
    if (!g.EventEmitter.EventEmitter) g.EventEmitter.EventEmitter = g.EventEmitter;
    // events.once(emitter, name): a promise of the event's arguments; an "error"
    // event rejects it (Node semantics), except when waiting for "error" itself.
    if (!g.EventEmitter.once) {
        g.EventEmitter.once = function (emitter: any, name: string): any {
            return new Promise(function (resolve: any, reject: any): void {
                function onEvent(...args: any[]): void { cleanup(); resolve(args); }
                function onError(err: any): void { cleanup(); reject(err); }
                function cleanup(): void {
                    emitter.off(name, onEvent);
                    if (name !== "error") emitter.off("error", onError);
                }
                emitter.on(name, onEvent);
                if (name !== "error") emitter.on("error", onError);
            });
        };
    }
    if (!g.EventEmitter.errorMonitor) {
        g.EventEmitter.errorMonitor = typeof Symbol === "function" ? Symbol.for("nodejs.errorMonitor") : "__errorMonitor";
    }
    if (!g.EventEmitter.getEventListeners) {
        g.EventEmitter.getEventListeners = function (emitter: any, name: string): any[] {
            if (emitter && typeof emitter.rawListeners === "function") return emitter.rawListeners(name);
            return [];
        };
    }
    if (!g.EventEmitter.listenerCount) {
        g.EventEmitter.listenerCount = function (emitter: any, name: string): number {
            return emitter && typeof emitter.listenerCount === "function" ? emitter.listenerCount(name) : 0;
        };
    }
    // undici destructures these from require("events") and uses them on its
    // abort/websocket paths; Node exposes them as statics on the module.
    if (g.EventEmitter.defaultMaxListeners === undefined) g.EventEmitter.defaultMaxListeners = 10;
    if (!g.EventEmitter.getMaxListeners) {
        g.EventEmitter.getMaxListeners = function (emitter: any): number {
            return emitter && emitter._maxListeners !== undefined ? emitter._maxListeners : g.EventEmitter.defaultMaxListeners;
        };
    }
    if (!g.EventEmitter.setMaxListeners) {
        g.EventEmitter.setMaxListeners = function (n: number, ...targets: any[]): void {
            if (!targets.length) { g.EventEmitter.defaultMaxListeners = n; return; }
            for (const t of targets) if (t && typeof t === "object") t._maxListeners = n;
        };
    }
    // Node's Disposable helper: the listener runs on abort (or right after, if
    // already aborted) and the returned object removes it.
    if (!g.EventEmitter.addAbortListener) {
        g.EventEmitter.addAbortListener = function (signal: any, listener: any): any {
            const disposeKey: any = (typeof Symbol === "function" && (Symbol as any).dispose) ? (Symbol as any).dispose : "dispose";
            if (signal.aborted) {
                queueMicrotask(listener);
                return { [disposeKey]: function (): void {} };
            }
            const handler = function (): void { listener(); };
            signal.addEventListener("abort", handler, { once: true });
            return { [disposeKey]: function (): void { signal.removeEventListener("abort", handler); } };
        };
    }
    registerBuiltin("events", g.EventEmitter);
}

registerBuiltin("buffer", {
    Buffer: g.__qzBuffer,
    // Node's buffer module re-exports the web Blob/File classes (undici reads File from it).
    Blob: g.Blob,
    File: g.File,
    isUtf8: isUtf8Bytes,
    isAscii: isAsciiBytes,
    // Node supports only the single-byte/UTF encodings here (no base64/hex).
    transcode: function (source: any, fromEnc: any, toEnc: any): any {
        const ok = /^(utf8|utf-8|utf16le|ucs2|ucs-2|latin1|binary|ascii)$/i;
        if (!ok.test(String(fromEnc)) || !ok.test(String(toEnc))) {
            const e: any = new TypeError("Unknown encoding: " + (!ok.test(String(fromEnc)) ? fromEnc : toEnc));
            e.code = "U_ILLEGAL_ARGUMENT_ERROR";
            throw e;
        }
        return g.__qzBuffer.from(g.__qzBuffer.from(source).toString(fromEnc), toEnc);
    },
    atob: g.atob,
    btoa: g.btoa,
    constants: {},
    kMaxLength: 0x7fffffff,
    INSPECT_MAX_BYTES: 50,
    SlowBuffer: function (n: number): any { return g.__qzBuffer.allocUnsafeSlow(n); },
});

// url: file URL <-> path conversion is how Next reads chunk paths.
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
    URLPattern: g.URLPattern,
    fileURLToPathBuffer: function (u: any): any { return g.__qzBuffer.from(fileURLToPath(u)); },
    // Legacy url.parse/format: Next and its dependencies still call them, so the
    // object must carry Node's fields (auth, path, parsed query) instead of a
    // silent subset.
    parse: function (s: string, parseQueryString?: boolean): any {
        const u = new g.URL(s, "http://localhost");
        const auth: any = u.username || u.password
            ? decodeURIComponent(u.username) + (u.password ? ":" + decodeURIComponent(u.password) : "")
            : null;
        let query: any = u.search.slice(1);
        if (parseQueryString) {
            query = {};
            new g.URLSearchParams(u.search).forEach(function (v: string, k: string): void { query[k] = v; });
        }
        return { href: u.href, protocol: u.protocol, slashes: true, auth: auth,
            host: u.host, port: u.port, hostname: u.hostname, hash: u.hash,
            search: u.search, query: query, pathname: u.pathname,
            path: u.pathname + u.search };
    },
    format: function (u: any): string {
        if (!u || typeof u !== "object") return String(u);
        if (typeof u.href === "string" && !u.protocol && !u.host && !u.hostname && u.pathname === undefined) return u.href;
        const protocol: string = u.protocol || "";
        const auth: string = u.auth ? u.auth + "@" : "";
        let host: string = u.host || "";
        if (!host && u.hostname) host = u.hostname + (u.port ? ":" + u.port : "");
        const pathname: string = u.pathname || "";
        let search: string = u.search;
        if (search === undefined) {
            search = u.query === undefined || u.query === null ? ""
                : "?" + (typeof u.query === "string" ? u.query : new g.URLSearchParams(u.query).toString());
        }
        const path: string = u.path !== undefined ? u.path : pathname + search;
        const hash: string = u.hash || "";
        const slashes: boolean = host !== "" || auth !== "" || !!u.slashes;
        return protocol + (slashes ? "//" : "") + auth + host + path + hash;
    },
    resolve: function (from: string, to: string): string { return new g.URL(to, from).href; },
    // Node's shape for turning a WHATWG URL into http.request options.
    urlToHttpOptions: function (u: any): any {
        const o: any = { protocol: u.protocol, hostname: u.hostname, hash: u.hash,
            search: u.search, pathname: u.pathname, path: u.pathname + u.search, href: u.href };
        if (u.port) o.port = Number(u.port);
        if (u.username || u.password) {
            o.auth = decodeURIComponent(u.username) + ":" + decodeURIComponent(u.password);
        }
        return o;
    },
});

// util: inspect/format follow Node's output shape closely enough for logs and
// error messages (quoted strings, [ Array ] / { key: value } layout, depth limit
// and circular markers).
function inspectValue(v: any, depth: number, seen: any[], maxDepth?: number, showHidden?: boolean, refs?: Map<any, number>): string {
    const limit = maxDepth === undefined ? 2 : maxDepth;
    const refMap: Map<any, number> = refs || new Map();
    const t = typeof v;
    if (v === null) return "null";
    if (t === "undefined") return "undefined";
    if (t === "string") return "'" + v.replace(/\\/g, "\\\\").replace(/'/g, "\\'") + "'";
    if (t === "number") return Object.is(v, -0) ? "-0" : String(v);
    if (t === "bigint") return String(v) + "n";
    if (t === "boolean") return String(v);
    if (t === "symbol") return String(v);
    if (t === "function") return v.name ? "[Function: " + v.name + "]" : "[Function (anonymous)]";
    // Node numbers circular references on demand and prefixes every full print
    // of a numbered object with <ref *N>; the number can be assigned while
    // formatting the object itself, so the prefix is added afterwards.
    if (seen.indexOf(v) >= 0) {
        let index = refMap.get(v);
        if (index === undefined) { index = refMap.size + 1; refMap.set(v, index); }
        return "[Circular *" + index + "]";
    }
    if (depth > limit) return Array.isArray(v) ? "[Array]" : "[Object]";
    seen.push(v);
    let out: string;
    if (v instanceof Error) out = String(v.stack || (v.name + ": " + v.message)).split("\n").map((l: string) => l.trim()).join("\n");
    else if (v instanceof Date) out = v.toISOString();
    else if (Array.isArray(v)) out = v.length === 0 ? "[]" : "[ " + v.map((x: any) => inspectValue(x, depth + 1, seen, limit, showHidden, refMap)).join(", ") + " ]";
    else if (v instanceof Map) out = "Map(" + v.size + ") {}";
    else if (v instanceof Set) out = "Set(" + v.size + ") {}";
    else {
        const keys = showHidden ? Object.getOwnPropertyNames(v) : Object.keys(v);
        out = keys.length === 0 ? "{}" : "{ " + keys.map((k: string) => {
            const label = showHidden && !Object.prototype.propertyIsEnumerable.call(v, k)
                ? "[" + k + "]"
                : (/^[A-Za-z_$][A-Za-z0-9_$]*$/.test(k) ? k : "'" + k + "'");
            return label + ": " + inspectValue(v[k], depth + 1, seen, limit, showHidden, refMap);
        }).join(", ") + " }";
    }
    const ref = refMap.get(v);
    if (ref !== undefined) out = "<ref *" + ref + "> " + out;
    seen.pop();
    return out;
}
function utilFormat(f: any, args: any[]): string {
    const inspect = function (v: any): string { return inspectValue(v, 0, []); };
    if (typeof f !== "string") {
        return [f].concat(args).map(function (a: any): string { return typeof a === "string" ? a : inspect(a); }).join(" ");
    }
    let out = "";
    let i = 0;
    for (let j = 0; j < f.length; j++) {
        const c = f.charAt(j);
        if (c !== "%" || i >= args.length) { out += c; continue; }
        const k = f.charAt(j + 1);
        if (k === "%") { out += "%"; j++; continue; }
        if ("sdifjoOc".indexOf(k) < 0) { out += c; continue; }
        j++;
        const a = args[i++];
        if (k === "s") out += typeof a === "string" ? a : typeof a === "number" || typeof a === "boolean" ? String(a) : inspect(a);
        else if (k === "d") out += String(Number(a));
        else if (k === "i") out += String(parseInt(a, 10));
        else if (k === "f") out += String(parseFloat(a));
        else if (k === "j") { try { out += JSON.stringify(a); } catch (e) { out += "[Circular]"; } }
        else if (k === "o" || k === "O") out += inspect(a);
        // %c: CSS marker, ignored by Node in the console
    }
    for (; i < args.length; i++) out += " " + (typeof args[i] === "string" ? args[i] : inspect(args[i]));
    return out;
}
const promisifyCustom: any = typeof Symbol === "function" ? Symbol.for("nodejs.util.promisify.custom") : "__promisifyCustom";
const utilMod: any = {
    format: function (f: any, ...args: any[]): string { return utilFormat(f, args); },
    inspect: function (v: any, opts?: any): string {
        const o = opts || {};
        return inspectValue(v, 0, [], o.depth === undefined ? 2 : o.depth, !!o.showHidden);
    },
    // Node passes every argument through and appends the callback; a function
    // may also provide its own promisified form under util.promisify.custom
    // (Next reads setImmediate[util.promisify.custom]).
    promisify: function (fn: any): any {
        if (fn && fn[promisifyCustom]) return fn[promisifyCustom];
        const p: any = function (this: any, ...args: any[]): any {
            const self = this;
            return new Promise(function (res: any, rej: any): void {
                fn.apply(self, args.concat([function (e: any, v: any): void { if (e) rej(e); else res(v); }]));
            });
        };
        p[promisifyCustom] = fn && fn[promisifyCustom];
        return p;
    },
    inherits: function (ctor: any, sup: any): void {
        ctor.prototype = Object.create(sup.prototype);
        ctor.prototype.constructor = ctor;
        ctor.super_ = sup;
    },
    deprecate: function (fn: any): any { return fn; },
    // util.debuglog: a no-op logger unless NODE_DEBUG names the section. The
    // returned function's .enabled is computed at creation (undici reads it).
    debuglog: function (section: string, callback?: any): any {
        const patterns = String((g.process && g.process.env && g.process.env.NODE_DEBUG) || "").split(/[\s,]+/).filter(Boolean);
        let enabled = false;
        for (let i = 0; i < patterns.length; i++) {
            try { if (new RegExp("^" + patterns[i].replace(/\*/g, ".*?") + "$", "i").test(section)) { enabled = true; break; } } catch (e) { /* an invalid pattern matches nothing */ }
        }
        const fn: any = function (...args: any[]): void {
            if (!enabled) return;
            if (callback) { callback(fn, ...args); return; }
            const msg = section.toUpperCase() + ": " + utilFormat(args[0], args.slice(1));
            if (g.process && g.process.stderr && typeof g.process.stderr.write === "function") g.process.stderr.write(msg + "\n");
            else if (g.console) g.console.error(msg);
        };
        fn.enabled = enabled;
        return fn;
    },
    // isDeepStrictEqual is the public form of assert.deepStrictEqual's comparator.
    isDeepStrictEqual: function (a: any, b: any): boolean { return deepCmp(a, b, true, [], []); },
    formatWithOptions: function (opts: any, f: any, ...args: any[]): string { return utilFormat(f, args); },
    callbackify: function (fn: any): any {
        return function (this: any, ...args: any[]): void {
            const cb: any = args.pop();
            fn.apply(this, args).then(function (v: any): void {
                if (typeof cb === "function") cb(null, v);
            }, function (e: any): void {
                if (typeof cb !== "function") return;
                if (e instanceof Error) { cb(e); return; }
                const err: any = new Error("Promise was rejected with a non-error: " + String(e));
                err.code = "ERR_FALSY_VALUE_REJECTION";
                cb(err);
            });
        };
    },
    TextEncoder: g.TextEncoder,
    TextDecoder: g.TextDecoder,
    // errno -> name for the codes a caller actually branches on (libuv's table is
    // per-platform; unknown values get Node's fallback shape).
    getSystemErrorName: function (errno: number): string {
        const names: any = { "-1": "EPERM", "-2": "ENOENT", "-4": "EINTR", "-5": "EIO", "-9": "EBADF",
            "-11": "EAGAIN", "-12": "ENOMEM", "-13": "EACCES", "-14": "EFAULT", "-16": "EBUSY",
            "-17": "EEXIST", "-20": "ENOTDIR", "-21": "EISDIR", "-22": "EINVAL", "-23": "ENFILE",
            "-24": "EMFILE", "-28": "ENOSPC", "-32": "EPIPE", "-34": "ERANGE", "-36": "ENAMETOOLONG",
            "-39": "ENOTEMPTY", "-98": "EADDRINUSE", "-99": "EADDRNOTAVAIL", "-104": "ECONNRESET",
            "-105": "ENOBUFS", "-106": "EISCONN", "-107": "ENOTCONN", "-110": "ETIMEDOUT",
            "-111": "ECONNREFUSED", "-113": "EHOSTUNREACH", "-125": "ECANCELED" };
        const name = names[String(errno)];
        if (!name) {
            const e: any = new RangeError(`Unknown system error ${errno}`);
            e.code = "ERR_OUT_OF_RANGE";
            throw e;
        }
        return name;
    },
    stripVTControlCharacters: function (s: any): string {
        return String(s).replace(/\u001b\[[0-?]*[ -/]*[@-~]/g, "").replace(/\u001b\][^\u0007]*(\u0007|\u001b\\)/g, "");
    },
    // Node's parseArgs: long/short options, short groups, -- terminator,
    // strict/allowPositionals, multiple/default values and tokens.
    parseArgs: function (config: any): any {
        const cfg = config || {};
        const args: string[] = (cfg.args || g.process.argv.slice(2)).map(String);
        const options: any = cfg.options || {};
        const strict: boolean = cfg.strict !== false;
        const allowPositionals: boolean = cfg.allowPositionals === undefined ? !strict : !!cfg.allowPositionals;
        const wantTokens = !!cfg.tokens;
        const values: any = Object.create(null);
        const positionals: string[] = [];
        const tokens: any[] = [];
        const byShort: any = {};
        for (const name of Object.keys(options)) if (options[name] && options[name].short) byShort[options[name].short] = name;
        // A single-character option name is its own short alias.
        for (const name of Object.keys(options)) if (name.length === 1 && byShort[name] === undefined) byShort[name] = name;
        const err = function (code: string, msg: string): never {
            const e: any = new TypeError(msg);
            e.code = code;
            throw e;
        };
        const setValue = function (name: string, value: any): void {
            const o = options[name] || {};
            if (o.multiple) { if (!values[name]) values[name] = []; values[name].push(value); }
            else values[name] = value;
        };
        let afterTerminator = false;
        for (let i = 0; i < args.length; i++) {
            const arg = args[i];
            if (!afterTerminator && arg === "--") {
                tokens.push({ kind: "option-terminator", index: i });
                afterTerminator = true;
                continue;
            }
            if (afterTerminator || arg === "-" || arg.charAt(0) !== "-") {
                if (!allowPositionals) err("ERR_PARSE_ARGS_UNEXPECTED_POSITIONAL", "Unexpected argument '" + arg + "'. This command does not take positional arguments");
                positionals.push(arg);
                tokens.push({ kind: "positional", index: i, value: arg });
                continue;
            }
            if (arg.startsWith("--")) {
                const eq = arg.indexOf("=");
                const rawName = eq < 0 ? arg.slice(2) : arg.slice(2, eq);
                const name = rawName;
                const known = Object.prototype.hasOwnProperty.call(options, name);
                if (!known) {
                    if (strict) err("ERR_PARSE_ARGS_UNKNOWN_OPTION", "Unknown option '--" + name + "'");
                    values[name] = eq < 0 ? true : arg.slice(eq + 1);
                    tokens.push({ kind: "option", name, rawName: "--" + name, index: i });
                    continue;
                }
                const o = options[name] || {};
                if (o.type === "boolean") {
                    if (eq >= 0) err("ERR_PARSE_ARGS_INVALID_OPTION_VALUE", "Option '--" + name + "' does not take an argument");
                    setValue(name, true);
                    tokens.push({ kind: "option", name, rawName: "--" + name, index: i });
                } else {
                    let value: string;
                    const inline = eq >= 0;
                    if (inline) value = arg.slice(eq + 1);
                    else {
                        const next = args[i + 1];
                        if (next === undefined || (next.charAt(0) === "-" && next !== "-"))
                            err("ERR_PARSE_ARGS_INVALID_OPTION_VALUE", "Option '--" + name + " <value>' argument missing");
                        value = args[++i];
                    }
                    setValue(name, value);
                    tokens.push({ kind: "option", name, rawName: "--" + name, index: i, value, inlineValue: inline || undefined });
                }
                continue;
            }
            const group = arg.slice(1);
            for (let j = 0; j < group.length; j++) {
                const ch = group.charAt(j);
                const name = byShort[ch];
                if (!name) {
                    if (strict) err("ERR_PARSE_ARGS_UNKNOWN_OPTION", "Unknown option '-" + ch + "'");
                    continue;
                }
                const o = options[name] || {};
                if (o.type === "boolean") {
                    setValue(name, true);
                    tokens.push({ kind: "option", name, rawName: "-" + ch, index: i });
                    continue;
                }
                const rest = group.slice(j + 1);
                let value: string;
                if (rest) value = rest;
                else {
                    const next = args[i + 1];
                    if (next === undefined || (next.charAt(0) === "-" && next !== "-"))
                        err("ERR_PARSE_ARGS_INVALID_OPTION_VALUE", "Option '-" + ch + ", --" + name + " <value>' argument missing");
                    value = args[++i];
                }
                setValue(name, value);
                tokens.push({ kind: "option", name, rawName: "-" + ch, index: i, value });
                break;
            }
        }
        for (const name of Object.keys(options)) {
            const o = options[name];
            if (o && o.default !== undefined && !Object.prototype.hasOwnProperty.call(values, name))
                values[name] = Array.isArray(o.default) ? o.default.slice() : o.default;
        }
        return wantTokens ? { values, positionals, tokens } : { values, positionals };
    },
    types: {
        // JS cannot detect a Proxy; it is reported as its target. undici only
        // uses this to skip a fast path, so a false negative stays correct.
        isProxy: function (v: any): boolean { return false; },
        isPromise: function (v: any): boolean { return !!v && typeof v.then === "function"; },
        isDate: function (v: any): boolean { return v instanceof Date; },
        isRegExp: function (v: any): boolean { return v instanceof RegExp; },
        isNativeError: function (v: any): boolean { return v instanceof Error; },
        isMap: function (v: any): boolean { return v instanceof Map; },
        isSet: function (v: any): boolean { return v instanceof Set; },
        isAnyArrayBuffer: function (v: any): boolean { return v instanceof ArrayBuffer; },
        isArrayBufferView: function (v: any): boolean { return typeof ArrayBuffer !== "undefined" && ArrayBuffer.isView(v); },
        isTypedArray: function (v: any): boolean { return typeof ArrayBuffer !== "undefined" && ArrayBuffer.isView(v) && !(v instanceof DataView); },
        isUint8Array: function (v: any): boolean { return v instanceof Uint8Array; },
    },
};
utilMod.promisify.custom = promisifyCustom;
registerBuiltin("util", utilMod);
registerBuiltin("util/types", utilMod.types);

// assert
function assertionError(msg: string, actual?: any, expected?: any, operator?: string): any {
    const e: any = new Error(msg);
    e.name = "AssertionError";
    e.code = "ERR_ASSERTION";
    e.actual = actual;
    e.expected = expected;
    e.operator = operator;
    e.generatedMessage = msg === undefined;
    return e;
}
function isPrimitiveValue(v: any): boolean {
    return v === null || (typeof v !== "object" && typeof v !== "function");
}
// Structural equality shared by deepEqual (loose primitives) and
// deepStrictEqual (same types, Object.is). Cycles are tracked as object pairs.
function deepCmp(a: any, b: any, strict: boolean, seenA: any[], seenB: any[]): boolean {
    if (strict ? Object.is(a, b) : a == b) return true;
    if (isPrimitiveValue(a) || isPrimitiveValue(b)) return false;
    const known = seenA.indexOf(a);
    if (known !== -1) return seenB[known] === b;
    seenA.push(a); seenB.push(b);
    const tagA = Object.prototype.toString.call(a);
    const tagB = Object.prototype.toString.call(b);
    if (tagA !== tagB) return false;
    if (tagA === "[object Date]") return Object.is(a.getTime(), b.getTime());
    if (tagA === "[object RegExp]") return a.source === b.source && a.flags === b.flags;
    if (tagA === "[object Error]") return a.name === b.name && a.message === b.message;
    if (tagA === "[object Map]") {
        if (a.size !== b.size) return false;
        const entries = Array.from(a.entries());
        for (let i = 0; i < entries.length; i++) {
            const k = entries[i][0], v = entries[i][1];
            if (b.has(k)) {
                if (!deepCmp(v, b.get(k), strict, seenA, seenB)) return false;
                continue;
            }
            let found = false;
            const other = Array.from(b.entries());
            for (let j = 0; j < other.length && !found; j++) {
                if (deepCmp(k, other[j][0], strict, seenA, seenB) && deepCmp(v, other[j][1], strict, seenA, seenB)) found = true;
            }
            if (!found) return false;
        }
        return true;
    }
    if (tagA === "[object Set]") {
        if (a.size !== b.size) return false;
        const values = Array.from(a.values());
        for (let i = 0; i < values.length; i++) {
            if (b.has(values[i])) continue;
            let found = false;
            const other = Array.from(b.values());
            for (let j = 0; j < other.length && !found; j++) if (deepCmp(values[i], other[j], strict, seenA, seenB)) found = true;
            if (!found) return false;
        }
        return true;
    }
    if (ArrayBuffer.isView(a) && ArrayBuffer.isView(b)) {
        if (a.length !== b.length) return false;
        for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
        return true;
    }
    const keys = Object.keys(a);
    if (keys.length !== Object.keys(b).length) return false;
    for (let i = 0; i < keys.length; i++) {
        if (!Object.prototype.hasOwnProperty.call(b, keys[i])) return false;
        if (!deepCmp(a[keys[i]], b[keys[i]], strict, seenA, seenB)) return false;
    }
    return true;
}
// assert.partialDeepStrictEqual: expected must be a partial of actual.
// Objects: every expected key matches. Arrays: expected is an order-preserving
// subsequence of actual (Node's semantics). Other containers fall back to full
// strict comparison.
function partialCmp(actual: any, expected: any, seenA: any[], seenE: any[]): boolean {
    if (Object.is(actual, expected)) return true;
    if (isPrimitiveValue(actual) || isPrimitiveValue(expected)) return false;
    const tagA = Object.prototype.toString.call(actual);
    const tagE = Object.prototype.toString.call(expected);
    if (tagA !== tagE) return false;
    if (tagA === "[object Map]") {
        for (const [k, v] of expected.entries()) {
            if (!actual.has(k) || !partialCmp(actual.get(k), v, seenA, seenE)) return false;
        }
        return true;
    }
    if (tagA === "[object Set]") {
        const actualVals = Array.from(actual.values());
        for (const v of expected.values()) {
            if (!actualVals.some((x: any) => partialCmp(x, v, seenA, seenE))) return false;
        }
        return true;
    }
    if (tagA !== "[object Object]" && !Array.isArray(expected)) return deepCmp(actual, expected, true, [], []);
    if (Array.isArray(expected)) {
        let i = 0;
        for (let j = 0; j < actual.length && i < expected.length; j++)
            if (partialCmp(actual[j], expected[i], seenA, seenE)) i++;
        return i === expected.length;
    }
    const known = seenA.indexOf(actual);
    if (known !== -1) return seenE[known] === expected;
    seenA.push(actual); seenE.push(expected);
    for (const k of Object.keys(expected)) {
        if (!Object.prototype.hasOwnProperty.call(actual, k)) return false;
        if (!partialCmp(actual[k], expected[k], seenA, seenE)) return false;
    }
    return true;
}
const assertMod: any = function (v: any, msg?: any): void {
    if (!v) throw assertionError("The expression evaluated to a falsy value" + (msg ? ": " + msg : ""), v, true, "==");
};
assertMod.ok = assertMod;
assertMod.equal = function (a: any, b: any, msg?: any): void {
    if (a != b) throw assertionError(msg || "Expected values to be equal", a, b, "==");
};
assertMod.notEqual = function (a: any, b: any, msg?: any): void {
    if (a == b) throw assertionError(msg || "Expected values to differ", a, b, "!=");
};
assertMod.strictEqual = function (a: any, b: any, msg?: any): void {
    if (!Object.is(a, b)) throw assertionError(msg || "Expected values to be strictly equal", a, b, "strictEqual");
};
assertMod.notStrictEqual = function (a: any, b: any, msg?: any): void {
    if (Object.is(a, b)) throw assertionError(msg || "Expected values to not be strictly equal", a, b, "notStrictEqual");
};
assertMod.deepEqual = function (a: any, b: any, msg?: any): void {
    if (!deepCmp(a, b, false, [], [])) throw assertionError(msg || "Expected values to be loosely deep-equal", a, b, "deepEqual");
};
assertMod.notDeepEqual = function (a: any, b: any, msg?: any): void {
    if (deepCmp(a, b, false, [], [])) throw assertionError(msg || "Expected values not to be loosely deep-equal", a, b, "notDeepEqual");
};
assertMod.deepStrictEqual = function (a: any, b: any, msg?: any): void {
    if (!deepCmp(a, b, true, [], [])) throw assertionError(msg || "Expected values to be strictly deep-equal", a, b, "deepStrictEqual");
};
assertMod.partialDeepStrictEqual = function (actual: any, expected: any, msg?: any): void {
    if (!partialCmp(actual, expected, [], []))
        throw assertionError(msg || "Expected values to be partially deep-strict-equal", actual, expected, "partialDeepStrictEqual");
};
// assert.CallTracker (deprecated in Node, still exported): count wrapper calls
// and verify exact counts.
function CallTracker(this: any): void { this._tracked = []; }
CallTracker.prototype.calls = function (fn: any, exact?: any): any {
    const entry = { fn: fn, exact: exact === undefined ? 1 : Number(exact), actual: 0, stack: new Error().stack };
    this._tracked.push(entry);
    return function (this: any, ...args: any[]): any { entry.actual++; return fn.apply(this, args); };
};
CallTracker.prototype.report = function (): any[] {
    return this._tracked.filter((e: any): boolean => e.actual !== e.exact).map((e: any): any => ({
        message: "Expected the function to be called " + e.exact + " time(s) but it was called " + e.actual + " time(s).",
        actual: e.actual, expected: e.exact, operator: e.fn && e.fn.name, stack: e.stack,
    }));
};
CallTracker.prototype.verify = function (): void {
    const bad = this.report();
    if (!bad.length) return;
    const e: any = new Error(bad[0].message);
    e.name = "AssertionError";
    e.actual = bad[0].actual; e.expected = bad[0].expected; e.operator = bad[0].operator;
    throw e;
};
CallTracker.prototype.reset = function (): void { this._tracked = []; };
assertMod.CallTracker = CallTracker;
assertMod.notDeepStrictEqual = function (a: any, b: any, msg?: any): void {
    if (deepCmp(a, b, true, [], [])) throw assertionError(msg || "Expected values not to be strictly deep-equal", a, b, "notDeepStrictEqual");
};
assertMod.throws = function (fn: any): any {
    try { fn(); } catch (e) { return e; }
    throw assertionError("Missing expected exception");
};
assertMod.rejects = function (fn: any, err?: any, msg?: any): any {
    if (typeof err === "string") { msg = err; err = undefined; }
    const p: any = typeof fn === "function" ? fn() : fn;
    if (!p || typeof p.then !== "function") throw new TypeError("The argument passed to rejects() must be a promise or an async function");
    return p.then(function (v: any): any {
        throw assertionError(msg || "Missing expected rejection", v, err, "rejects");
    }, function (e: any): any {
        if (err === undefined) return undefined;
        let ok = false;
        if (err instanceof RegExp) ok = err.test(String(e && e.message));
        else if (typeof err === "function") ok = e instanceof err;
        else if (typeof err === "object" && err !== null) ok = deepCmp(e, err, true, [], []);
        else ok = e === err;
        if (!ok) throw assertionError(msg || "The promise rejected with the wrong error", e, err, "rejects");
        return undefined;
    });
};
assertMod.doesNotReject = function (fn: any, err?: any, msg?: any): any {
    const p: any = typeof fn === "function" ? fn() : fn;
    if (!p || typeof p.then !== "function") throw new TypeError("The argument passed to doesNotReject() must be a promise or an async function");
    return p.then(function (): any { return undefined; }, function (e: any): any {
        throw assertionError(msg || "Got unwanted rejection", e, err, "doesNotReject");
    });
};
assertMod.match = function (s: any, re: any, msg?: any): void {
    if (!(re instanceof RegExp)) throw new TypeError('The "regexp" argument must be an instance of RegExp');
    if (!re.test(String(s))) throw assertionError(msg || "The input did not match the regular expression", s, re, "match");
};
assertMod.doesNotMatch = function (s: any, re: any, msg?: any): void {
    if (!(re instanceof RegExp)) throw new TypeError('The "regexp" argument must be an instance of RegExp');
    if (re.test(String(s))) throw assertionError(msg || "The input was expected to not match the regular expression", s, re, "doesNotMatch");
};
assertMod.doesNotThrow = function (fn: any, msg?: any): any {
    try { return fn(); } catch (e: any) {
        throw assertionError(msg || "Got unwanted exception: " + (e && e.message ? e.message : e), e, undefined, "doesNotThrow");
    }
};
assertMod.ifError = function (v: any): void {
    if (!v) return;
    const msg = v && typeof v.message === "string" && v.message ? v.message : String(v);
    const e: any = assertionError("ifError got unwanted exception: " + msg);
    e.actual = v;
    throw e;
};
assertMod.fail = function (msg?: any): void { throw assertionError(String(msg || "Failed"), undefined, undefined, "fail"); };
// Node exposes the error type too; a factory keeps `new assert.AssertionError(...)` and plain calls working.
assertMod.AssertionError = function (opts: any): any {
    const o = opts || {};
    const e: any = assertionError(o.message || "Assertion failed", o.actual, o.expected, o.operator);
    if (o.code) e.code = o.code;
    if (o.cause) e.cause = o.cause;
    return e;
};
// assert/strict: equal is strictEqual, deepEqual is deepStrictEqual, as in Node.
const strictAssert: any = function (v: any, msg?: any): void { assertMod(v, msg); };
strictAssert.ok = strictAssert;
strictAssert.equal = assertMod.strictEqual;
strictAssert.notEqual = assertMod.notStrictEqual;
strictAssert.deepEqual = assertMod.deepStrictEqual;
strictAssert.notDeepEqual = assertMod.notDeepStrictEqual;
strictAssert.strictEqual = assertMod.strictEqual;
strictAssert.notStrictEqual = assertMod.notStrictEqual;
strictAssert.deepStrictEqual = assertMod.deepStrictEqual;
strictAssert.notDeepStrictEqual = assertMod.notDeepStrictEqual;
strictAssert.throws = assertMod.throws;
strictAssert.rejects = assertMod.rejects;
strictAssert.doesNotReject = assertMod.doesNotReject;
strictAssert.match = assertMod.match;
strictAssert.doesNotMatch = assertMod.doesNotMatch;
strictAssert.ifError = assertMod.ifError;
strictAssert.fail = assertMod.fail;
strictAssert.strict = strictAssert;
assertMod.strict = strictAssert;
registerBuiltin("assert", assertMod);
registerBuiltin("assert/strict", strictAssert);

// string_decoder: an incremental wrapper around TextDecoder for the text
// encodings; Node also accepts base64/base64url/hex/latin1/ascii, which
// TextDecoder does not know, so those are decoded here. A multi-byte unit split
// across chunks is buffered until the next write.
function StringDecoder(enc: any) {
    this.encoding = String(enc || "utf8").toLowerCase();
    this._dec = null;
    this._pending = new Uint8Array(0);
    if (this.encoding === "utf8" || this.encoding === "utf-8") {
        this._dec = new g.TextDecoder("utf-8");
    } else if (this.encoding === "utf16le" || this.encoding === "utf-16le" || this.encoding === "ucs2" || this.encoding === "ucs-2") {
        // decoded by hand: one UTF-16 unit may be split across chunks
    } else if (this.encoding !== "base64" && this.encoding !== "base64url" && this.encoding !== "hex" &&
               this.encoding !== "latin1" && this.encoding !== "binary" && this.encoding !== "ascii") {
        this._dec = new g.TextDecoder(this.encoding);
    }
}
StringDecoder.prototype.write = function (chunk: any): string {
    const bytes: Uint8Array = chunk instanceof Uint8Array ? chunk : new Uint8Array(chunk);
    if (this._dec) {
        try { return this._dec.decode(bytes, { stream: true }); }
        catch (e) { return this._dec.decode(bytes); }
    }
    const enc: string = this.encoding;
    if (enc === "hex") {
        let s = "";
        for (let i = 0; i < bytes.length; i++) s += (bytes[i] < 16 ? "0" : "") + bytes[i].toString(16);
        return s;
    }
    if (enc === "latin1" || enc === "binary") {
        let s = "";
        for (let i = 0; i < bytes.length; i++) s += String.fromCharCode(bytes[i]);
        return s;
    }
    if (enc === "ascii") {
        let s = "";
        for (let i = 0; i < bytes.length; i++) s += String.fromCharCode(bytes[i] & 0x7f);
        return s;
    }
    const all = new Uint8Array(this._pending.length + bytes.length);
    all.set(this._pending);
    all.set(bytes, this._pending.length);
    if (enc === "base64" || enc === "base64url") {
        const usable = all.length - (all.length % 3);
        this._pending = all.subarray(usable);
        if (!usable) return "";
        const s = base64Encode(all.subarray(0, usable));
        return enc === "base64url" ? s.replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "") : s;
    }
    const usable = all.length - (all.length % 2);
    this._pending = all.subarray(usable);
    let s = "";
    for (let i = 0; i < usable; i += 2) s += String.fromCharCode(all[i] | (all[i + 1] << 8));
    return s;
};
StringDecoder.prototype.end = function (chunk: any): string {
    let tail = "";
    if (chunk !== undefined && chunk !== null) tail = this.write(chunk);
    if (this._dec) return tail + this._dec.decode();
    const rest = this._pending;
    this._pending = new Uint8Array(0);
    const enc: string = this.encoding;
    if ((enc === "base64" || enc === "base64url") && rest.length) {
        const s = base64Encode(rest);
        return tail + (enc === "base64url" ? s.replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "") : s);
    }
    // A trailing odd byte of utf16le is dropped, like Node.
    return tail;
};
registerBuiltin("string_decoder", { StringDecoder: StringDecoder });

// os additions: deterministic simulated host facts (no internal host reads)
g.os.homedir = function (): string { return (g.process.env && g.process.env.HOME) || "/"; };
g.os.arch = function (): string { return "x64"; };
g.os.endianness = function (): string { return "LE"; };
g.os.availableParallelism = function (): number {
    const n = g.navigator && typeof g.navigator.hardwareConcurrency === "number"
        ? g.navigator.hardwareConcurrency : 1;
    return n > 0 ? n : 1;
};
g.os.cpus = function (): any[] {
    const out: any[] = [];
    for (let i = 0, n = g.os.availableParallelism(); i < n; i++)
        out.push({ model: "qzjs virtual cpu", speed: 1, times: { user: 0, nice: 0, sys: 0, idle: 0, irq: 0 } });
    return out;
};
g.os.release = function (): string { return "6.0.0-qzjs"; };
g.os.type = function (): string { return "Linux"; };
g.os.hostname = function (): string { return "qzjs"; };
g.os.freemem = function (): number { return 512 * 1024 * 1024; };
g.os.totalmem = function (): number { return 1024 * 1024 * 1024; };
g.os.uptime = function (): number { return 1; };
g.os.machine = function (): string { return "x86_64"; };
g.os.version = function (): string { return "6.0.0-qzjs"; };
g.os.devNull = "/dev/null";
g.os.constants = g.os.constants || {
    signals: { SIGHUP: 1, SIGINT: 2, SIGQUIT: 3, SIGKILL: 9, SIGUSR1: 10, SIGUSR2: 12, SIGPIPE: 13,
        SIGTERM: 15, SIGCHLD: 17, SIGCONT: 18, SIGSTOP: 19 },
    priority: { PRIORITY_LOW: 19, PRIORITY_BELOW_NORMAL: 10, PRIORITY_NORMAL: 0,
        PRIORITY_ABOVE_NORMAL: -5, PRIORITY_HIGH: -14, PRIORITY_HIGHEST: -20 },
    errno: { EPERM: 1, ENOENT: 2, ESRCH: 3, EIO: 5, EBADF: 9, EACCES: 13, EEXIST: 17, ENOTDIR: 20,
        EISDIR: 21, EINVAL: 22, ENOTEMPTY: 39, ETIMEDOUT: 110, ECONNREFUSED: 111 },
};
g.os.loadavg = function (): number[] { return [0, 0, 0]; };

// crypto: the WebCrypto globals + Node's synchronous helpers.
// createHash needs a synchronous digest; WebCrypto only has async digest, so
// implement the sha1 / sha256 Next actually uses in pure JS here.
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

// MD5 (RFC 1321): Next's shipped server runtime calls createHash("md5"), so it
// must exist synchronously. Constants are the standard table (hardcoded: the
// runtime-computed sin() form depends on libm rounding).
const MD5_K = [
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
];
const MD5_S = [
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
];
function md5(data: Uint8Array): Uint8Array {
    const l = data.length;
    const padded = new Uint8Array(((((l + 8) >> 6) + 1) << 6));
    padded.set(data);
    padded[l] = 0x80;
    const dv = new DataView(padded.buffer);
    dv.setUint32(padded.length - 8, (l * 8) >>> 0, true);
    dv.setUint32(padded.length - 4, Math.floor((l * 8) / 0x100000000), true);
    let a0 = 0x67452301, b0 = 0xefcdab89, c0 = 0x98badcfe, d0 = 0x10325476;
    const m = new Uint32Array(16);
    for (let off = 0; off < padded.length; off += 64) {
        for (let i = 0; i < 16; i++) m[i] = dv.getUint32(off + i * 4, true);
        let a = a0, b = b0, c = c0, d = d0;
        for (let i = 0; i < 64; i++) {
            let f: number, gi: number;
            if (i < 16) { f = (b & c) | (~b & d); gi = i; }
            else if (i < 32) { f = (d & b) | (~d & c); gi = (5 * i + 1) % 16; }
            else if (i < 48) { f = b ^ c ^ d; gi = (3 * i + 5) % 16; }
            else { f = c ^ (b | ~d); gi = (7 * i) % 16; }
            const sum = (a + f + MD5_K[i] + m[gi]) >>> 0;
            const s = MD5_S[i];
            a = d;
            d = c;
            c = b;
            b = (b + ((sum << s) | (sum >>> (32 - s)))) >>> 0;
        }
        a0 = (a0 + a) >>> 0; b0 = (b0 + b) >>> 0; c0 = (c0 + c) >>> 0; d0 = (d0 + d) >>> 0;
    }
    const out = new Uint8Array(16);
    const odv = new DataView(out.buffer);
    odv.setUint32(0, a0, true);
    odv.setUint32(4, b0, true);
    odv.setUint32(8, c0, true);
    odv.setUint32(12, d0, true);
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
    else if (this._algo === "md5") out = md5(all);
    else throw new Error("createHash: unsupported algorithm " + this._algo);
    if (enc === "hex") return hexEncode(out);
    if (enc === "base64") return base64Encode(out);
    return g.__qzBuffer.from(out);
};

function concatU8(a: Uint8Array, b: Uint8Array): Uint8Array {
    const out = new Uint8Array(a.length + b.length);
    out.set(a);
    out.set(b, a.length);
    return out;
}
// HMAC (RFC 2104) over the synchronous hashes above; block size is 64 for both.
function Hmac(algo: string, key: any) {
    this._algo = String(algo).toLowerCase().replace(/-/g, "");
    this._key = bytesFor(key);
    this._chunks = [] as Uint8Array[];
}
Hmac.prototype.update = function (data: any, enc?: any): any {
    this._chunks.push(bytesFor(data, enc));
    return this;
};
Hmac.prototype.digest = function (enc?: any): any {
    let total = 0;
    for (let i = 0; i < this._chunks.length; i++) total += this._chunks[i].length;
    const all = new Uint8Array(total);
    let at = 0;
    for (let i = 0; i < this._chunks.length; i++) { all.set(this._chunks[i], at); at += this._chunks[i].length; }
    const hash = this._algo === "sha1" ? sha1 : this._algo === "sha256" ? sha256 : this._algo === "md5" ? md5 : null;
    if (!hash) throw new Error("createHmac: unsupported algorithm " + this._algo);
    const block = 64;
    const k = this._key.length > block ? hash(this._key) : this._key;
    const pad = new Uint8Array(block);
    pad.set(k);
    const ipad = new Uint8Array(block);
    const opad = new Uint8Array(block);
    for (let i = 0; i < block; i++) { ipad[i] = pad[i] ^ 0x36; opad[i] = pad[i] ^ 0x5c; }
    const out = hash(concatU8(opad, hash(concatU8(ipad, all))));
    if (enc === "hex") return hexEncode(out);
    if (enc === "base64") return base64Encode(out);
    return g.__qzBuffer.from(out);
};

const cryptoMod: any = {
    webcrypto: g.crypto,
    subtle: g.crypto.subtle,
    getRandomValues: function (arr: any): any { return g.crypto.getRandomValues(arr); },
    randomUUID: function (): string { return g.crypto.randomUUID(); },
    Hash: Hash,
    createHash: function (algo: string): any { return new Hash(algo); },
    // HMAC over the same synchronous hashes (WebCrypto's HMAC is async only).
    Hmac: Hmac,
    createHmac: function (algo: string, key: any): any { return new Hmac(algo, key); },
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
    randomInt: function (min: any, max: any, cb?: any): any {
        if (max === undefined || typeof max === "function") { cb = typeof max === "function" ? max : cb; max = min; min = 0; }
        min = Math.ceil(Number(min)); max = Math.floor(Number(max));
        if (!(max > min)) throw new RangeError("The value of \"max\" is out of range. It must be greater than \"min\". Received " + max);
        const range = max - min, limit = Math.floor(0x100000000 / range) * range;
        const buf = new Uint8Array(4);
        let v: number;
        do { g.crypto.getRandomValues(buf); v = ((buf[0] << 24) >>> 0) + (buf[1] << 16) + (buf[2] << 8) + buf[3]; } while (v >= limit);
        const out = min + (v % range);
        if (typeof cb === "function") { g.process.nextTick(function (): void { cb(null, out); }); return undefined; }
        return out;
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
    // The algorithms Hash/Hmac actually implement; undici filters this list.
    getHashes: function (): string[] { return ["md5", "sha1", "sha256"]; },
};
registerBuiltin("crypto", cryptoMod);

// process streams and common fields
if (!g.process.stdout) {
    g.process.stdout = { isTTY: false, write: function (s: any): boolean { console.log(String(s).replace(/\n$/, "")); return true; },
        on: function (): any { return this; }, once: function (): any { return this; }, end: function (): void {} };
    g.process.stderr = { isTTY: false, write: function (s: any): boolean { console.error(String(s).replace(/\n$/, "")); return true; },
        on: function (): any { return this; }, once: function (): any { return this; }, end: function (): void {} };
}
if (!g.process.stdin) {
    // No host stdin exists: model an empty stream that ends once when resumed
    // (pi's non-interactive path awaits stdin's end before running the prompt).
    const stdin: any = new g.EventEmitter();
    stdin.isTTY = false;
    stdin.readable = false;
    stdin.setEncoding = function (): any { return stdin; };
    stdin.setRawMode = function (): any { return stdin; };
    stdin.resume = function (): any {
        if (!stdin._qzEnded) {
            stdin._qzEnded = true;
            g.process.nextTick(function (): void { stdin.emit("end"); });
        }
        return stdin;
    };
    stdin.pause = function (): any { return stdin; };
    stdin.read = function (): any { return null; };
    stdin.destroy = function (): void {};
    g.process.stdin = stdin;
}
if (!g.process.pid) g.process.pid = 1;
if (!g.process.ppid) g.process.ppid = 0;
if (!g.process.argv0) g.process.argv0 = "qzjs";
if (!g.process.execArgv) g.process.execArgv = [];
if (!g.process.uptime) g.process.uptime = function (): number { return 0; };
if (!g.process.memoryUsage) g.process.memoryUsage = function (): any {
    const m = g.__qzProcSys.root.memory;
    return { rss: m.rss, heapTotal: m.heapTotal, heapUsed: m.heapUsed, external: m.external, arrayBuffers: m.arrayBuffers };
};
// Monotonic clock (performance.now is ms, hrtime is ns); Date.now is not monotonic.
if (!g.process.hrtime) g.process.hrtime = function (prev?: any): any {
    const ns = Math.round(performance.now() * 1e6);
    let sec = Math.floor(ns / 1e9), nsec = ns % 1e9;
    if (prev) { sec -= prev[0]; nsec -= prev[1]; if (nsec < 0) { sec--; nsec += 1e9; } }
    return [sec, nsec];
};
if (!g.process.hrtime.bigint) {
    g.process.hrtime.bigint = function (): any { return BigInt(Math.round(performance.now() * 1e6)); };
}
if (!g.process.uptime) g.process.uptime = function (): number { return g.os && g.os.uptime ? g.os.uptime() : 0; };
if (!g.process.memoryUsage.rss) g.process.memoryUsage.rss = function (): number { return g.process.memoryUsage().rss; };
if (!g.process.availableMemory) g.process.availableMemory = function (): number { return g.os && g.os.freemem ? g.os.freemem() : 0; };
if (!g.process.constrainedMemory) g.process.constrainedMemory = function (): any { return undefined; };   // no cgroup limit is applied
if (!g.process.getActiveResourcesInfo) g.process.getActiveResourcesInfo = function (): string[] { return []; };
if (!g.process.resourceUsage) g.process.resourceUsage = function (): any {
    const r = g.__qzProcSys.root.resource;
    const out: any = {};
    for (const k of Object.keys(r)) out[k] = r[k];
    return out;
};
if (!g.process.cpuUsage) g.process.cpuUsage = function (prev?: any): any {
    const now = g.__qzProcSys.root.cpu;
    const cur = { user: now.user, system: now.system };
    if (!prev) return cur;
    return { user: cur.user - prev.user, system: cur.system - prev.system };
};
if (!g.process.release) g.process.release = { name: "node", sourceUrl: "", headersUrl: "" };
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
if (!g.process.emitWarning) {
    // Node dispatches a "warning" event, or prints "(node:pid) [Type] message"
    // to stderr when nobody listens (Next calls this for ignored options).
    g.process.emitWarning = function (warning: any, type?: any): void {
        const name = typeof type === "string" ? type : (type && type.type) || "Warning";
        const msg = warning instanceof Error ? warning.message : String(warning);
        const err: any = warning instanceof Error ? warning : new Error(msg);
        if (g.process.listenerCount && g.process.listenerCount("warning") > 0) {
            g.process.emit("warning", err);
            return;
        }
        if (g.process.stderr && typeof g.process.stderr.write === "function") {
            g.process.stderr.write("(node:" + (g.process.pid || 0) + ") [" + name + "] " + msg + "\n");
        }
    };
}
if (!g.process.umask) {
    // No process-wide mask primitive on the host. Reading reports the
    // conventional 0o022; setting cannot take effect, so say so instead of
    // pretending it did.
    g.process.umask = function (mask?: any): number {
        if (mask !== undefined) throw new Error("process.umask(mask) is not supported (node-compat)");
        return 18; // 0o022
    };
}
if (!g.process.exitCode) g.process.exitCode = 0;

// Node's setImmediate is a global; qzjs only has setTimeout.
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

// Node's timers return Timeout/Immediate objects, not the numeric id a browser
// returns: code reads .unref()/.refresh()/.hasRef() and coerces the object with
// Symbol.toPrimitive (Next's resource managers do both). Keep qzjs's numeric
// handles underneath and put the Node shape in front.
(function (): void {
    const rawSetTimeout = g.setTimeout, rawClearTimeout = g.clearTimeout;
    const rawSetInterval = g.setInterval, rawClearInterval = g.clearInterval;
    const rawSetImmediate = g.setImmediate, rawClearImmediate = g.clearImmediate;

    function unwrap(handle: any): any {
        return handle && typeof handle === "object" && handle._id !== undefined ? handle._id : handle;
    }

    function wrap(handle: any, reschedule?: (id: any) => any, cancel?: (id: any) => void): any {
        const t: any = {
            _id: handle,
            _destroyed: false,
            ref: function (): any { return t; },
            unref: function (): any { return t; },
            hasRef: function (): boolean { return !t._destroyed; },
            refresh: function (): any {
                if (!t._destroyed && reschedule && cancel) {
                    cancel(t._id);
                    t._id = reschedule(t._id);
                }
                return t;
            },
            close: function (): void {
                if (!t._destroyed && cancel) {
                    t._destroyed = true;
                    cancel(t._id);
                }
            },
        };
        // Node's Timeout coerces to the numeric id; Immediate has no primitive.
        if (cancel) {
            Object.defineProperty(t, Symbol.toPrimitive, {
                value: function (): number { return t._id; }, configurable: true,
            });
        }
        return t;
    }

    g.setTimeout = function (cb: any, ms?: any, ...args: any[]): any {
        let id = rawSetTimeout(cb, ms, ...args);
        return wrap(id, (old: any) => { id = rawSetTimeout(cb, ms, ...args); return id; }, (h: any) => rawClearTimeout(h));
    };
    g.setInterval = function (cb: any, ms?: any, ...args: any[]): any {
        let id = rawSetInterval(cb, ms, ...args);
        return wrap(id, (old: any) => { id = rawSetInterval(cb, ms, ...args); return id; }, (h: any) => rawClearInterval(h));
    };
    g.setImmediate = function (cb: any, ...args: any[]): any {
        const id = rawSetImmediate(cb, ...args);
        const t: any = wrap(id, undefined, (h: any) => rawClearImmediate(h));
        delete t[Symbol.toPrimitive];
        t._destroyed = false;
        // The underlying immediate is one-shot: the wrapper must not cancel
        // after the callback ran, but the id stays valid for a no-op clear.
        return t;
    };
    g.clearTimeout = function (handle: any): void { rawClearTimeout(unwrap(handle)); };
    g.clearInterval = function (handle: any): void { rawClearInterval(unwrap(handle)); };
    g.clearImmediate = function (handle: any): void { rawClearImmediate(unwrap(handle)); };
})();

// Node's timers module is just these globals (Next uses require("node:timers").
registerBuiltin("timers", {
    setTimeout: g.setTimeout, clearTimeout: g.clearTimeout,
    setInterval: g.setInterval, clearInterval: g.clearInterval,
    setImmediate: g.setImmediate, clearImmediate: g.clearImmediate,
});

// perf_hooks: undici's fetch reads performance from here. The observer API is
// shape only (no user timing entries are produced by the layer).
registerBuiltin("perf_hooks", {
    performance: g.performance,
    performanceTimeOrigin: 0,
    PerformanceObserver: function PerformanceObserver(this: any, cb: any): void {
        this.observe = function (): void {};
        this.disconnect = function (): void {};
        this.takeRecords = function (): any[] { return []; };
    },
    PerformanceObserverEntryList: function PerformanceObserverEntryList(this: any): void {
        this.getEntries = function (): any[] { return []; };
        this.getEntriesByType = function (): any[] { return []; };
        this.getEntriesByName = function (): any[] { return []; };
    },
    PerformanceEntry: function PerformanceEntry(): void {},
    PerformanceMark: function PerformanceMark(): void {},
    PerformanceMeasure: function PerformanceMeasure(): void {},
    constants: {
        NODE_PERFORMANCE_GC_MAJOR: 4, NODE_PERFORMANCE_GC_MINOR: 1,
        NODE_PERFORMANCE_GC_INCREMENTAL: 8, NODE_PERFORMANCE_GC_WEAKCB: 16,
        NODE_PERFORMANCE_GC_FLAGS_NO: 0, NODE_PERFORMANCE_GC_FLAGS_CONSTRUCT_RETAINED: 2,
        NODE_PERFORMANCE_GC_FLAGS_FORCED: 4, NODE_PERFORMANCE_GC_FLAGS_SYNCHRONOUS_PHANTOM_PROCESSING: 8,
        NODE_PERFORMANCE_GC_FLAGS_ALL_AVAILABLE_GARBAGE: 16, NODE_PERFORMANCE_GC_FLAGS_ALL_EXTERNAL_MEMORY: 32,
        NODE_PERFORMANCE_GC_FLAGS_SCHEDULE_IDLE: 64,
    },
});

// Node's worker_threads: in a single-threaded host it is always the main thread
// (Next's turbopack runtime only uses it to forward globals from workerData).
// Without the ability to really start threads, do not pretend:
// the Worker constructor throws instead of silently starting a fake worker.
const workerEnv = new Map();
registerBuiltin("worker_threads", {
    isMainThread: true,
    parentPort: null,
    workerData: undefined,
    threadId: 0,
    threadName: "",
    resourceLimits: {},
    SHARE_ENV: typeof Symbol === "function" ? Symbol.for("nodejs.worker_threads.SHARE_ENV") : "SHARE_ENV",
    locks: {},
    BroadcastChannel: g.BroadcastChannel,
    MessageChannel: g.MessageChannel,
    MessagePort: g.MessagePort,
    // No cross-thread transfer semantics here, so marking is a shape-preserving no-op.
    markAsUncloneable: function (v: any): any { return v; },
    markAsUntransferable: function (v: any): any { return v; },
    isMarkedAsUntransferable: function (): boolean { return false; },
    setEnvironmentData: function (k: any, v: any): void { workerEnv.set(k, v); },
    getEnvironmentData: function (k: any): any { return workerEnv.get(k); },
    Worker: function Worker(): never {
        throw new Error("worker_threads.Worker is not supported by the qzjs node-compat layer");
    },
});


// ── fs ───────────────────────────────────────────────────────────────────
// The sync surface is built on qzjs.fs sync primitives; relative paths resolve
// against the compat layer's virtual cwd first (the host process's real cwd is
// not the same as process.cwd()).
if (!g.__nodeBuiltins.fs) {
    // qzjs host exposes the full fs surface; the qzc guest only has the sync
    // read primitive, so keep the compat layer loadable there (pi AOT).
    const qfs: any = (g.qzjs && g.qzjs.fs) || {
        readFileSync: function (p: string): string { return g.__qzcReadFileSync(String(p)); },
        existsSync: function (p: string): boolean {
            try { g.__qzcReadFileSync(String(p)); return true; } catch (e) { return false; }
        },
    };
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
        this.atimeMs = info.atimeMs === undefined ? info.mtimeMs : info.atimeMs;
        this.atime = new Date(this.atimeMs);
        this.birthtime = this.mtime;
        this.ino = info.ino || 0;
        this.uid = info.uid === undefined ? 0 : info.uid;
        this.gid = info.gid === undefined ? 0 : info.gid;
        this.dev = info.dev === undefined ? 0 : info.dev;
        this.rdev = info.rdev === undefined ? 0 : info.rdev;
        this.nlink = info.nlink === undefined ? 1 : info.nlink;
        this.blksize = info.blksize === undefined ? 4096 : info.blksize;
        this.blocks = info.blocks === undefined ? 0 : info.blocks;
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
    // Node exports the Dirent class and readdir/opendir entries are instances.
    function Dirent(this: any, name: any, type: string, parentPath?: string): void {
        this.name = name;
        this.parentPath = parentPath;
        this._type = type;
    }
    Dirent.prototype.isFile = function (): boolean { return this._type === "file"; };
    Dirent.prototype.isDirectory = function (): boolean { return this._type === "directory"; };
    Dirent.prototype.isSymbolicLink = function (): boolean { return this._type === "symlink"; };
    function dirent(name: any, type: string, parentPath?: string): any { return new Dirent(name, type, parentPath); }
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
            O_NOCTTY: 256, O_NONBLOCK: 2048, O_DSYNC: 4096, O_DIRECT: 16384, O_DIRECTORY: 65536, O_NOFOLLOW: 131072,
            COPYFILE_EXCL: 1, COPYFILE_FICLONE: 2, COPYFILE_FICLONE_FORCE: 4,
            S_IFMT: 61440, S_IFREG: 32768, S_IFDIR: 16384, S_IFCHR: 8192, S_IFBLK: 24576,
            S_IFIFO: 4096, S_IFLNK: 40960, S_IFSOCK: 49152, UV_FS_O_FILEMAP: 0,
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
            if (opts && opts.withFileTypes) {
                return list.map(function (n: string): any {
                    let t = "other";
                    try { t = qfs.lstatSync(abs(p) + "/" + n).type; } catch (e) {}
                    return dirent(n, t, String(p));
                });
            }
            if (opts && opts.encoding === "buffer") return list.map(function (n: string): any { return g.__qzBuffer.from(n); });
            return list;
        },
        opendirSync: function (p: any, opts: any): any { return new Dir(p, opts); },
        opendir: function (p: any, opts: any, cb: any): void {
            if (typeof opts === "function") { cb = opts; opts = undefined; }
            g.process.nextTick(function (): void {
                try { cb(null, new Dir(p, opts)); } catch (e) { cb(e); }
            });
        },
        globSync: function (pattern: any, opts: any): any[] { return globSyncImpl(pattern, opts); },
        glob: function (pattern: any, opts: any, cb: any): void {
            if (typeof opts === "function") { cb = opts; opts = undefined; }
            g.process.nextTick(function (): void {
                try { cb(null, globSyncImpl(pattern, opts)); } catch (e) { cb(e); }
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
        statfsSync: function (p: any): any {
            const st = qfs.statfsSync(abs(p));
            return { type: st.type, bsize: st.bsize, blocks: st.blocks, bfree: st.bfree,
                     bavail: st.bavail, files: st.files, ffree: st.ffree };
        },
        openAsBlob: async function (p: any, opts: any): Promise<any> {
            const data = qfs.readFileBinarySync(abs(p));
            return new g.Blob([new Uint8Array(data)], { type: (opts && opts.type) || "" });
        },
        readlinkSync: function (p: any): string { return qfs.readlinkSync(abs(p)); },
        // The link target is stored verbatim (Node does not resolve it either).
        symlinkSync: function (target: any, p: any, type?: any): void { qfs.symlinkSync(String(target), abs(p)); },
        linkSync: function (existing: any, p: any): void { qfs.linkSync(abs(existing), abs(p)); },
        chmodSync: function (p: any, mode: any): void { qfs.chmodSync(abs(p), mode); },
        // Node accepts seconds or a Date for each timestamp; qzjs.fs takes seconds.
        utimesSync: function (p: any, atime: any, mtime: any): void {
            // Numbers are already seconds (Node); a Date is milliseconds.
            const secs = function (t: any): number { return t instanceof Date ? t.getTime() / 1000 : Number(t); };
            qfs.utimesSync(abs(p), secs(atime), secs(mtime));
        },
        lutimesSync: function (p: any, atime: any, mtime: any): void {
            const secs = function (t: any): number { return t instanceof Date ? t.getTime() / 1000 : Number(t); };
            qfs.lutimesSync(abs(p), secs(atime), secs(mtime));
        },
        fchmodSync: function (fd: any, mode: any): void { qfs.fchmodSync(Number(fd), mode); },
        chownSync: function (p: any, uid: any, gid: any): void { qfs.chownSync(abs(p), uid, gid); },
        lchownSync: function (p: any, uid: any, gid: any): void { qfs.lchownSync(abs(p), uid, gid); },
        fchownSync: function (fd: any, uid: any, gid: any): void { qfs.fchownSync(Number(fd), uid, gid); },
        futimesSync: function (fd: any, atime: any, mtime: any): void {
            const secs = function (t: any): number { return t instanceof Date ? t.getTime() / 1000 : Number(t); };
            qfs.futimesSync(Number(fd), secs(atime), secs(mtime));
        },
        copyFileSync: function (src: any, dest: any, mode: any): void {
            const flags = typeof mode === "number" ? mode : 0;
            if ((flags & 1) && qfs.existsSync(abs(dest))) {   // COPYFILE_EXCL
                const e: any = new Error("EEXIST: file already exists, copyfile '" + src + "' -> '" + dest + "'");
                e.code = "EEXIST";
                throw e;
            }
            const data = qfs.readFileBinarySync(abs(src));
            const fd = qfs.openSync(abs(dest), "w");
            try { qfs.writeSync(fd, data); } finally { qfs.closeSync(fd); }
            try { qfs.chmodSync(abs(dest), qfs.statSync(abs(src)).mode); } catch (e) {}   // Node copies the mode
        },
        // Node's cp: recursive directory copy, force/errorOnExist, filter,
        // dereference and preserveTimestamps (the remaining options keep Node's defaults).
        cpSync: function (src: any, dest: any, opts: any): void {
            const o = opts || {};
            if (o.filter && !o.filter(String(src), String(dest))) return;
            const st: any = o.dereference ? fs.statSync(src) : fs.lstatSync(src);
            if (st.isDirectory()) {
                if (!o.recursive) {
                    const e: any = new Error("Recursive option not enabled, cannot copy a directory: " + src);
                    e.code = "ERR_FS_EISDIR";
                    throw e;
                }
                fs.mkdirSync(dest, { recursive: true });
                for (const n of fs.readdirSync(src)) fs.cpSync(src + "/" + n, dest + "/" + n, o);
                return;
            }
            if (fs.existsSync(dest) && o.force === false) {
                if (o.errorOnExist) {
                    const e: any = new Error("ERR_FS_CP_EEXIST: file already exists, cp '" + src + "' -> '" + dest + "'");
                    e.code = "ERR_FS_CP_EEXIST";
                    throw e;
                }
                return;
            }
            fs.copyFileSync(src, dest);
            if (o.preserveTimestamps) {
                const s2: any = fs.statSync(src);
                fs.utimesSync(dest, s2.atimeMs / 1000, s2.mtimeMs / 1000);
            }
        },
        mkdtempDisposableSync: function (prefix: any): any {
            const dir = fs.mkdtempSync(prefix);
            const disposeKey: any = (typeof Symbol === "function" && (Symbol as any).dispose) ? (Symbol as any).dispose : "dispose";
            const handle: any = { path: dir, remove: function (): void { fs.rmSync(dir, { recursive: true, force: true }); } };
            handle[disposeKey] = handle.remove;
            return handle;
        },
        mkdtempSync: function (prefix: any): string {
            // Node appends six random characters; pad so a short base36 fraction still yields six.
            const base = String(prefix) + (Math.random().toString(36) + "000000").slice(2, 8);
            qfs.mkdirSync(base);
            return base;
        },
        truncateSync: function (p: any, len: any): void {
            const fd = qfs.openSync(abs(p), "r+");
            try { qfs.ftruncateSync(fd, Number(len) || 0); } finally { qfs.closeSync(fd); }
        },
        ftruncateSync: function (fd: any, len: any): void { qfs.ftruncateSync(Number(fd), Number(len) || 0); },
        accessSync: function (p: any, mode: any): void { qfs.accessSync(abs(p), mode); },
        openSync: function (p: any, flags: any, mode: any): number { return qfs.openSync(abs(p), flags, mode); },
        closeSync: function (fd: number): void { qfs.closeSync(fd); },
        fstatSync: function (fd: any): any { return statsOf(qfs.fstatSync(Number(fd))); },
        fsyncSync: function (fd: any): void { qfs.fsyncSync(Number(fd)); },
        // fdatasync skips metadata flushes; fsync is a safe stronger implementation.
        fdatasyncSync: function (fd: any): void { qfs.fsyncSync(Number(fd)); },
        Dirent: Dirent,
        readvSync: function (fd: number, buffers: any[], position?: number): number {
            let total = 0;
            for (let i = 0; i < buffers.length; i++) {
                const view = buffers[i] instanceof Uint8Array ? buffers[i] : new Uint8Array(buffers[i]);
                const n = fs.readSync(fd, view, 0, view.length,
                    position === undefined || position === null ? null : position + total);
                total += n;
                if (n < view.length) break;
            }
            return total;
        },
        writevSync: function (fd: number, buffers: any[], position?: number): number {
            let total = 0;
            for (let i = 0; i < buffers.length; i++) {
                const view = buffers[i] instanceof Uint8Array ? buffers[i] : new Uint8Array(buffers[i]);
                total += fs.writeSync(fd, view, 0, view.length,
                    position === undefined || position === null ? null : position + total);
            }
            return total;
        },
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
            if (typeof data === "string") {
                // Node's string form is writeSync(fd, string[, position[, encoding]]):
                // the third argument is the position, not a buffer offset.
                const ab = new TextEncoder().encode(data).slice().buffer;
                return (offset === null || offset === undefined)
                    ? qfs.writeSync(fd, ab) : qfs.pwriteSync(fd, ab, offset);
            }
            let view = data instanceof Uint8Array ? data : new Uint8Array(data);
            if (offset !== undefined && offset !== null)
                view = view.subarray(offset, length === undefined ? view.length : offset + length);
            const ab = view.slice().buffer;
            return (position === null || position === undefined)
                ? qfs.writeSync(fd, ab) : qfs.pwriteSync(fd, ab, position);
        },
        // ReadStream / WriteStream are assigned in the stream section (they
        // extend readable-stream's classes), so delegate at call time.
        createWriteStream: function (p: any, opts: any): any { return new fs.WriteStream(p, opts); },
        createReadStream: function (p: any, opts: any): any { return new fs.ReadStream(p, opts); },
        // fs.watch: polling FSWatcher (no inotify primitive). A file emits
        // "change"; a directory emits "rename" for added/removed entries.
        watch: function (p: any, opts: any, listener: any): any {
            if (typeof opts === "function") { listener = opts; opts = undefined; }
            const target = abs(p);
            const recursive = !!(opts && opts.recursive);
            const emitter: any = new g.EventEmitter();
            let prev: any = null;
            try { prev = fs.statSync(target); } catch (e) {}
            let prevNames: string[] = [];
            if (prev && prev.isDirectory()) { try { prevNames = fs.readdirSync(target); } catch (e) {} }
            // recursive: relative path -> "d" or "mtime:size"
            let prevSnap: Record<string, string> = {};
            const snapshot = function (rel: string, out: Record<string, string>): void {
                const dir = rel ? target + "/" + rel : target;
                let names: string[] = [];
                try { names = fs.readdirSync(dir); } catch (e) { return; }
                for (const n of names) {
                    const r = rel ? rel + "/" + n : n;
                    let st: any = null;
                    try { st = fs.lstatSync(dir + "/" + n); } catch (e) {}
                    if (!st) continue;
                    if (st.isDirectory()) { out[r] = "d"; snapshot(r, out); }
                    else out[r] = String(st.mtimeMs) + ":" + st.size;
                }
            };
            if (recursive) snapshot("", prevSnap);
            const timer: any = setInterval(function (): void {
                try {
                    if (recursive) {
                        const snap: Record<string, string> = {};
                        snapshot("", snap);
                        for (const k of Object.keys(snap)) if (prevSnap[k] === undefined) emitter.emit("change", "rename", k);
                        for (const k of Object.keys(prevSnap)) if (snap[k] === undefined) emitter.emit("change", "rename", k);
                        for (const k of Object.keys(snap)) {
                            if (prevSnap[k] !== undefined && prevSnap[k] !== "d" && snap[k] !== "d" && snap[k] !== prevSnap[k])
                                emitter.emit("change", "change", k);
                        }
                        prevSnap = snap;
                        return;
                    }
                    let curr: any = null;
                    try { curr = fs.statSync(target); } catch (e) {}
                    if (!curr) return;
                    if (curr.isDirectory()) {
                        const names = fs.readdirSync(target);
                        for (const n of names) if (prevNames.indexOf(n) < 0) emitter.emit("change", "rename", n);
                        for (const n of prevNames) if (names.indexOf(n) < 0) emitter.emit("change", "rename", n);
                        prevNames = names;
                    } else if (!prev || curr.mtimeMs !== prev.mtimeMs || curr.size !== prev.size) {
                        emitter.emit("change", "change", path.basename(target));
                    }
                    prev = curr;
                } catch (e) { emitter.emit("error", e); }
            }, (opts && opts.interval) || (recursive ? 100 : 200));
            if (opts && opts.persistent === false && timer && typeof timer.unref === "function") timer.unref();
            emitter.close = function (): void { clearInterval(timer); };
            emitter.ref = function (): any { return emitter; };
            emitter.unref = function (): any { if (timer && timer.unref) timer.unref(); return emitter; };
            if (listener) emitter.on("change", listener);
            return emitter;
        },
        // fs.watchFile is polling by contract (Node's default interval is 5007ms):
        // stat the path and call the listener when mtime/size changes.
        watchFile: function (p: any, opts: any, listener: any): any {
            if (typeof opts === "function") { listener = opts; opts = undefined; }
            const key = abs(p);
            if (fileWatchers[key]) return fileWatchers[key];
            const interval = (opts && opts.interval) || 5007;
            let prev: any = null;
            try { prev = fs.statSync(key); } catch (e) {}
            const timer: any = setInterval(function (): void {
                let curr: any = null;
                try { curr = fs.statSync(key); } catch (e) {}
                if (!curr) return;
                if (!prev || curr.mtimeMs !== prev.mtimeMs || curr.size !== prev.size) {
                    const before = prev; prev = curr; listener(curr, before);
                }
            }, interval);
            if (opts && opts.persistent === false && timer && typeof timer.unref === "function") timer.unref();
            const w = { close: function (): void { clearInterval(timer); delete fileWatchers[key]; } };
            fileWatchers[key] = w;
            return w;
        },
        unwatchFile: function (p: any, listener?: any): void {
            const w = fileWatchers[abs(p)];
            if (w) w.close();
        },
    };
    // FileHandle: the fs.promises.open() result, backed by the fd primitives.
    function FileHandle(this: any, fd: number): void { this.fd = fd; }
    // Node resolves these to { bytesRead, buffer } / { bytesWritten, buffer }.
    FileHandle.prototype.read = async function (buffer: any, offset: any, length: any, position: any): Promise<any> {
        return { bytesRead: fs.readSync(this.fd, buffer, offset, length, position), buffer: buffer };
    };
    FileHandle.prototype.write = async function (data: any, offset?: any, length?: any, position?: any): Promise<any> {
        const n = typeof data === "string" ? fs.writeSync(this.fd, data, offset) : fs.writeSync(this.fd, data, offset, length, position);
        return { bytesWritten: n, buffer: data };
    };
    FileHandle.prototype.readv = async function (buffers: any[], position: any): Promise<any> { return { bytesRead: fs.readvSync(this.fd, buffers, position), buffers: buffers }; };
    FileHandle.prototype.writev = async function (buffers: any[], position: any): Promise<any> { return { bytesWritten: fs.writevSync(this.fd, buffers, position), buffers: buffers }; };
    FileHandle.prototype.stat = async function (): Promise<any> { const st: any = fs.fstatSync(this.fd); return st; };
    FileHandle.prototype.truncate = async function (len: any): Promise<void> { fs.ftruncateSync(this.fd, len); };
    FileHandle.prototype.chmod = async function (mode: any): Promise<void> { fs.fchmodSync(this.fd, mode); };
    FileHandle.prototype.utimes = async function (atime: any, mtime: any): Promise<void> { fs.futimesSync(this.fd, atime, mtime); };
    FileHandle.prototype.sync = async function (): Promise<void> { fs.fsyncSync(this.fd); };
    FileHandle.prototype.datasync = async function (): Promise<void> { fs.fdatasyncSync(this.fd); };
    FileHandle.prototype.close = async function (): Promise<void> { fs.closeSync(this.fd); };
    FileHandle.prototype.createReadStream = function (opts: any): any {
        const S: any = g.__nodeBuiltins.stream;
        const self: any = this;
        const r: any = new S.Readable({ highWaterMark: opts && opts.highWaterMark, read: function (): void {} });
        const hwm = (opts && opts.highWaterMark) || 65536;
        r._read = function (): void {
            const buf: any = g.__qzBuffer.alloc(hwm);
            const n = fs.readSync(self.fd, buf, 0, hwm, null);
            if (!n) { r.push(null); return; }
            r.push(buf.subarray(0, n));
        };
        return r;
    };
    FileHandle.prototype.createWriteStream = function (opts: any): any {
        const S: any = g.__nodeBuiltins.stream;
        const self: any = this;
        return new S.Writable({ write: function (chunk: any, enc: any, cb: any): void {
            try {
                const view = typeof chunk === "string" ? new TextEncoder().encode(chunk) : new Uint8Array(chunk);
                fs.writeSync(self.fd, view);
                cb();
            } catch (e) { cb(e); }
        } });
    };
    FileHandle.prototype.readFile = async function (opts: any): Promise<any> {
        const chunks: any[] = [];
        for (;;) {
            const b: any = g.__qzBuffer.alloc(65536);
            const n = fs.readSync(this.fd, b, 0, b.length, null);
            if (!n) break;
            chunks.push(b.subarray(0, n));
        }
        const all: any = g.__qzBuffer.concat(chunks);
        const enc = typeof opts === "string" ? opts : (opts && opts.encoding);
        return enc ? all.toString(enc) : all;
    };
    FileHandle.prototype.writeFile = async function (data: any, opts: any): Promise<void> {
        fs.writeSync(this.fd, typeof data === "string" ? data : new Uint8Array(data));
    };
    FileHandle.prototype.appendFile = FileHandle.prototype.writeFile;
    fs.promises = {
        open: async function (p: any, flags: any, mode: any): Promise<any> { return new FileHandle(fs.openSync(p, flags, mode)); },
        constants: fs.constants,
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
        copyFile: async function (a: any, b: any, m: any): Promise<void> { fs.copyFileSync(a, b, m); },
        mkdtemp: async function (prefix: any): Promise<string> { return fs.mkdtempSync(prefix); },
        truncate: async function (p: any, len: any): Promise<void> { fs.truncateSync(p, len); },
        ftruncate: async function (fd: any, len: any): Promise<void> { fs.ftruncateSync(fd, len); },
        fchmod: async function (fd: any, mode: any): Promise<void> { fs.fchmodSync(fd, mode); },
        chown: async function (p: any, uid: any, gid: any): Promise<void> { fs.chownSync(p, uid, gid); },
        lchown: async function (p: any, uid: any, gid: any): Promise<void> { fs.lchownSync(p, uid, gid); },
        fchown: async function (fd: any, uid: any, gid: any): Promise<void> { fs.fchownSync(fd, uid, gid); },
        futimes: async function (fd: any, atime: any, mtime: any): Promise<void> { fs.futimesSync(fd, atime, mtime); },
        lutimes: async function (p: any, atime: any, mtime: any): Promise<void> { fs.lutimesSync(p, atime, mtime); },
        opendir: async function (p: any, opts: any): Promise<any> { return new Dir(p, opts); },
        glob: async function* (pattern: any, opts: any): any {
            for (const e of globSyncImpl(pattern, opts || {})) yield e;
        },
        cp: async function (a: any, b: any, opts: any): Promise<void> { fs.cpSync(a, b, opts); },
    };
    // Callback-style API: built on the sync implementation, with the callback on nextTick (Node's async contract).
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
    fs.utimes = nodeCallback(fs.utimesSync, fs);
    fs.copyFile = nodeCallback(fs.copyFileSync, fs);
    fs.mkdtemp = nodeCallback(fs.mkdtempSync, fs);
    fs.truncate = nodeCallback(fs.truncateSync, fs);
    fs.ftruncate = nodeCallback(fs.ftruncateSync, fs);
    fs.rename = nodeCallback(fs.renameSync, fs);
    fs.chmod = nodeCallback(fs.chmodSync, fs);
    fs.realpath = nodeCallback(fs.realpathSync, fs);
    fs.statfs = nodeCallback(fs.statfsSync, fs);
    fs.cp = nodeCallback(fs.cpSync, fs);
    (fs.realpathSync as any).native = fs.realpathSync;   // Node keeps the libuv-native form as a property
    (fs.realpath as any).native = fs.realpath;
    fs.readlink = nodeCallback(fs.readlinkSync, fs);
    fs.symlink = nodeCallback(fs.symlinkSync, fs);
    fs.link = nodeCallback(fs.linkSync, fs);
    fs.access = nodeCallback(fs.accessSync, fs);
    fs.open = nodeCallback(fs.openSync, fs);
    // read/write have Node-specific callback shapes, so they cannot use nodeCallback:
    // read(fd, buffer[, offset[, length[, position]]], cb) and
    // write(fd, buffer|string[, offset[, length[, position]]], cb).
    fs.read = function (fd: any, buffer: any, offset?: any, length?: any, position?: any, cb?: any): void {
        if (typeof offset === "function") { cb = offset; offset = 0; length = buffer.length; position = null; }
        else if (typeof length === "function") { cb = length; length = buffer.length - offset; position = null; }
        else if (typeof position === "function") { cb = position; position = null; }
        g.process.nextTick(function (): void {
            try { const n = fs.readSync(fd, buffer, offset, length, position); cb(null, n, buffer); }
            catch (e) { cb(e); }
        });
    };
    fs.write = function (fd: any, data: any, offset?: any, length?: any, position?: any, cb?: any): void {
        if (typeof data === "string") {   // write(fd, string[, position[, encoding]], cb)
            if (typeof offset === "function") { cb = offset; offset = null; }
            else if (typeof length === "function") { cb = length; length = undefined; }
            else if (typeof position === "function") { cb = position; position = null; }
            g.process.nextTick(function (): void {
                try { const n = fs.writeSync(fd, data, typeof offset === "number" ? offset : null); cb(null, n, data); }
                catch (e) { cb(e); }
            });
            return;
        }
        if (typeof offset === "function") { cb = offset; offset = 0; length = data.length; position = null; }
        else if (typeof length === "function") { cb = length; length = data.length - offset; position = null; }
        else if (typeof position === "function") { cb = position; position = null; }
        g.process.nextTick(function (): void {
            try { const n = fs.writeSync(fd, data, offset, length, position); cb(null, n, data); }
            catch (e) { cb(e); }
        });
    };
    fs.close = nodeCallback(fs.closeSync, fs);
    fs.fstat = nodeCallback(fs.fstatSync, fs);
    fs.fsync = nodeCallback(fs.fsyncSync, fs);
    fs.fdatasync = nodeCallback(fs.fdatasyncSync, fs);
    fs.fchmod = nodeCallback(fs.fchmodSync, fs);
    fs.chown = nodeCallback(fs.chownSync, fs);
    fs.lchown = nodeCallback(fs.lchownSync, fs);
    fs.fchown = nodeCallback(fs.fchownSync, fs);
    fs.futimes = nodeCallback(fs.futimesSync, fs);
    fs.lutimes = nodeCallback(fs.lutimesSync, fs);
    // Deprecated Node API: the callback receives one boolean, not (err, value).
    fs.exists = function (p: any, cb: any): void { g.process.nextTick(function (): void { cb(fs.existsSync(p)); }); };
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
    // fs.watchFile pollers, keyed by absolute path (one watcher per path, like Node).
    const fileWatchers: Record<string, any> = {};
    // fs.Dir: directory cursor over readdirSync; entries are Dirents with a
    // lazily resolved type (Node's opendir does the same per entry).
    function Dir(this: any, p: any, opts: any): void {
        this.path = String(p);
        this._names = fs.readdirSync(p, opts);
        this._i = 0;
    }
    Dir.prototype.readSync = function (): any {
        if (this._i >= this._names.length) return null;
        const n = this._names[this._i++];
        if (typeof n !== "string") return n;   // withFileTypes already returned Dirents
        let type = "other";
        try { type = qfs.lstatSync(this.path.replace(/\/$/, "") + "/" + n).type; } catch (e) {}
        return dirent(n, type, this.path);
    };
    Dir.prototype.read = function (cb: any): void {
        g.process.nextTick(() => { try { cb(null, this.readSync()); } catch (e) { cb(e); } });
    };
    Dir.prototype.closeSync = function (): void { this._i = this._names.length; };
    Dir.prototype.close = function (cb: any): void {
        this.closeSync();
        if (typeof cb === "function") g.process.nextTick(cb);
    };
    Dir.prototype[Symbol.iterator] = function* (): any {
        let e;
        while ((e = this.readSync()) !== null) yield e;
    };
    fs.Dir = Dir;

    // fs.glob(Sync): walk cwd, match with a small minimatch-style subset
    // (*, **, ?, [...] and {a,b}); dotfiles only when the segment starts with ".".
    function globToRegExp(pattern: string): RegExp {
        const expand = (p: string): string[] => {
            const m = p.match(/\{([^{}]*)\}/);
            if (!m || m.index === undefined) return [p];
            const out: string[] = [];
            for (const alt of m[1].split(",")) out.push(...expand(p.slice(0, m.index) + alt + p.slice(m.index + m[0].length)));
            return out;
        };
        const alts = expand(pattern).map((p) => {
            const segs = p.split("/").filter((x) => x !== "" && x !== ".");
            let re = "";
            for (const seg of segs) {
                if (seg === "**") { re += "(?:(?!\\.)[^/]+/)*"; continue; }
                let part = "";
                for (let j = 0; j < seg.length; j++) {
                    const ch = seg[j];
                    if (ch === "*") part += "[^/]*";
                    else if (ch === "?") part += "[^/]";
                    else if (ch === "[") {
                        const end = seg.indexOf("]", j + 1);
                        if (end > j) { let cls = seg.slice(j + 1, end); if (cls[0] === "!") cls = "^" + cls.slice(1); part += "[" + cls + "]"; j = end; }
                        else part += "\\[";
                    } else part += ch.replace(/[.+^${}()|\\]/g, "\\$&");
                }
                if (!seg.startsWith(".")) part = "(?!\\.)" + part;
                re += part + "/";
            }
            return re.replace(/\/$/, "");
        });
        return new RegExp("^(?:" + alts.join("|") + ")$");
    }
    function globSyncImpl(pattern: any, opts: any): any[] {
        const opt = opts || {};
        const cwd = opt.cwd ? abs(opt.cwd) : g.process.cwd();
        const patterns: string[] = (Array.isArray(pattern) ? pattern : [pattern]).map(String);
        const inc = globToRegExpAll(patterns);
        const excPats = opt.exclude === undefined ? null : (typeof opt.exclude === "function" ? opt.exclude : globToRegExpAll((Array.isArray(opt.exclude) ? opt.exclude : [opt.exclude]).map(String)));
        const out: any[] = [];
        const walk = (rel: string): void => {
            let names: string[];
            try { names = fs.readdirSync(rel ? cwd + "/" + rel : cwd); } catch (e) { return; }
            for (const n of names) {
                const r = rel ? rel + "/" + n : n;
                let type = "other";
                try { type = qfs.lstatSync(cwd + "/" + r).type; } catch (e) {}
                if (inc(r) && !(excPats && excPats(r))) {
                    if (opt.withFileTypes) out.push(dirent(n, type));
                    else out.push(opt.absolute ? cwd + "/" + r : r);
                }
                if (type === "directory") walk(r);
            }
        };
        walk("");
        return out;
    }
    function globToRegExpAll(patterns: string[]): (p: string) => boolean {
        const res = patterns.map(globToRegExp);
        return (p: string): boolean => res.some((re) => re.test(p));
    }

    g.__nodeBuiltins.fs = fs;
    g.__nodeBuiltins["fs/promises"] = fs.promises;
}

// ── stream (readable-stream: Node's official stream ported to userland) ──
if (!g.__nodeBuiltins.stream) {
    // readable-stream's entry requires("stream") at load time (only to get constructors
    // for the READABLE_STREAM=disable branch). The stream builtin is itself made of
    // readable-stream: put a placeholder object first so this resolution succeeds, and
    // replace it with the real exports after loading.
    g.__nodeBuiltins.stream = {};
    rs = require("readable-stream");
    // readable-stream's entry is itself the Stream constructor, the same shape as Node's require("stream").
    const streamMod: any = rs.Stream || rs.Readable;
    streamMod.Readable = rs.Readable;
    streamMod.Writable = rs.Writable;
    streamMod.Duplex = rs.Duplex;
    streamMod.Transform = rs.Transform;
    streamMod.PassThrough = rs.PassThrough;
    streamMod.pipeline = rs.pipeline;
    streamMod.finished = rs.finished;
    // duplexPair: two Duplex ends connected back-to-back (Node has it, readable-
    // stream does not). Each end writes into one PassThrough and reads the other.
    streamMod.duplexPair = function (opts: any): any {
        const o = opts || {};
        const s1: any = new rs.PassThrough(o);
        const s2: any = new rs.PassThrough(o);
        const make = function (writeTo: any, readFrom: any): any {
            const d: any = new rs.Duplex({
                objectMode: !!o.objectMode,
                write: function (chunk: any, enc: any, cb: any): void { writeTo.write(chunk, enc, cb); },
                final: function (cb: any): void { writeTo.end(cb); },
                read: function (): void {
                    let c = readFrom.read();
                    while (c !== null) { if (!d.push(c)) return; c = readFrom.read(); }
                    readFrom.once("readable", function (): void { d.read(); });
                },
                destroy: function (err: any, cb: any): void { writeTo.destroy(); readFrom.destroy(); cb(err); },
            });
            return d;
        };
        return [make(s1, s2), make(s2, s1)];
    };
    // The rest of Node's stream surface: readable-stream provides these, so
    // copy them instead of reimplementing.
    for (const key of ["isDestroyed", "isDisturbed", "isErrored", "isReadable", "isWritable",
                       "addAbortSignal", "destroy", "compose", "setDefaultHighWaterMark",
                       "getDefaultHighWaterMark", "Stream", "_isUint8Array", "_uint8ArrayToBuffer"]) {
        if (rs[key] !== undefined && streamMod[key] === undefined) streamMod[key] = rs[key];
    }
    streamMod.promises = {
        pipeline: function (...args: any[]): any {
            return new Promise(function (res: any, rej: any): void {
                rs.pipeline.apply(null, args.concat([function (e?: any): void { if (e) rej(e); else res(); }]));
            });
        },
        finished: function (s: any): any {
            return new Promise(function (res: any, rej: any): void {
                rs.finished(s, function (e?: any): void { if (e) rej(e); else res(); });
            });
        },
    };
    g.__nodeBuiltins.stream = streamMod;
    // process.stdout/stderr: exact-byte Writable streams over the host fds
    // (console.log would add newlines and always go through the console). The
    // early placeholder is replaced here once the stream module exists.
    {
        const makeStdio = function (fd: number, writeFn: any): any {
            const w: any = new rs.Writable({
                write: function (chunk: any, enc: any, cb: any): void {
                    try { writeFn(typeof chunk === "string" ? chunk : new TextDecoder().decode(chunk)); cb(); }
                    catch (e) { cb(e); }
                }
            });
            w.fd = fd; w.isTTY = false;
            return w;
        };
        const writeSim = function (label: string, s: string): void {
            if (label === "stderr") console.error(s.endsWith("\n") ? s.slice(0, -1) : s);
            else console.log(s.endsWith("\n") ? s.slice(0, -1) : s);
        };
        g.process.stdout = makeStdio(1, function (s: string): void { writeSim("stdout", s); });
        g.process.stderr = makeStdio(2, function (s: string): void { writeSim("stderr", s); });
    }
    // fs.ReadStream / fs.WriteStream: real readable-stream subclasses. graceful-fs
    // wraps them with `fs$ReadStream.apply(this)` and inherits their prototype, so
    // they must initialize `this` (readable-stream is ES5-callable), not return a
    // different object.
    const fsb: any = g.__nodeBuiltins.fs;
    const absStreamPath = function (p: any): string {
        return path.isAbsolute(String(p)) ? String(p) : path.resolve(g.process.cwd(), String(p));
    };
    function ReadStream(this: any, p: any, opts: any): any {
        if (!(this instanceof ReadStream)) return new (ReadStream as any)(p, opts);
        rs.Readable.call(this, opts);
        const self: any = this;
        const file = absStreamPath(p);
        const hwm = (opts && opts.highWaterMark) || 65536;
        let fd = -1;
        this.path = String(p);
        this.fd = null;
        this.bytesRead = 0;
        const openFd = function (): void { if (fd < 0) fd = fsb.openSync(file, "r"); self.fd = fd; };
        this._read = function (): void {
            try {
                openFd();
                const buf: any = g.__qzBuffer.alloc(hwm);
                const n = fsb.readSync(fd, buf, 0, hwm, null);
                if (!n) { self.push(null); return; }
                self.bytesRead += n;
                self.push(buf.subarray(0, n));
            } catch (e) { self.destroy(e); }
        };
        this._destroy = function (err: any, cb: any): void {
            try { if (fd >= 0) fsb.closeSync(fd); } catch (e) {}
            cb(err);
        };
        g.process.nextTick(function (): void {
            try { openFd(); self.emit("open", fd); self.emit("ready"); } catch (e) { self.destroy(e); }
        });
    }
    ReadStream.prototype = Object.create(rs.Readable.prototype);
    ReadStream.prototype.constructor = ReadStream;
    function WriteStream(this: any, p: any, opts: any): any {
        if (!(this instanceof WriteStream)) return new (WriteStream as any)(p, opts);
        rs.Writable.call(this, opts);
        const self: any = this;
        const file = absStreamPath(p);
        const flags = (opts && opts.flags) || "w";
        let fd = -1;
        this.path = String(p);
        this.fd = null;
        this.bytesWritten = 0;
        const openFd = function (): void { if (fd < 0) fd = fsb.openSync(file, flags); self.fd = fd; };
        this._write = function (chunk: any, enc: any, cb: any): void {
            try {
                openFd();
                const view = typeof chunk === "string" ? new TextEncoder().encode(chunk) : new Uint8Array(chunk);
                self.bytesWritten += fsb.writeSync(fd, view);
                cb();
            } catch (e) { cb(e); }
        };
        this._destroy = function (err: any, cb: any): void {
            try { if (fd >= 0) fsb.closeSync(fd); } catch (e) {}
            cb(err);
        };
        g.process.nextTick(function (): void {
            try { openFd(); self.emit("open", fd); self.emit("ready"); } catch (e) { self.destroy(e); }
        });
    }
    WriteStream.prototype = Object.create(rs.Writable.prototype);
    WriteStream.prototype.constructor = WriteStream;
    fsb.ReadStream = ReadStream;
    fsb.WriteStream = WriteStream;

    registerBuiltin("stream/promises", streamMod.promises);
    registerBuiltin("stream/web", {
        ReadableStream: g.ReadableStream,
        ReadableStreamBYOBReader: g.ReadableStreamBYOBReader,
        ReadableStreamBYOBRequest: g.ReadableStreamBYOBRequest,
        ReadableByteStreamController: g.ReadableByteStreamController,
        ReadableStreamDefaultReader: g.ReadableStreamDefaultReader,
        ReadableStreamDefaultController: g.ReadableStreamDefaultController,
        WritableStream: g.WritableStream,
        WritableStreamDefaultWriter: g.WritableStreamDefaultWriter,
        WritableStreamDefaultController: g.WritableStreamDefaultController,
        TransformStream: g.TransformStream,
        ByteLengthQueuingStrategy: g.ByteLengthQueuingStrategy,
        CountQueuingStrategy: g.CountQueuingStrategy,
        TextEncoderStream: g.TextEncoderStream,
        TextDecoderStream: g.TextDecoderStream,
    });

    // readable-stream's fromWeb/toWeb rely on the optional web-streams-adapter; without it
    // the call throws TypeError (Readable.fromWeb is unavoidable in Next's render pipeline).
    // Provide the adapter from qzjs's global WHATWG streams: web read -> node read pumps
    // with an async iterator, node read -> web read uses pull.
    function fromWebAdapter(webStream: { [Symbol.asyncIterator](): AsyncIterator<unknown> }, opts?: { objectMode?: boolean }): any {
        const out = new rs.Readable({
            objectMode: opts?.objectMode === true,
            read: function (): void {},
        });
        (async function (): Promise<void> {
            const it = webStream[Symbol.asyncIterator]();
            for (;;) {
                const n = await it.next();
                if (n.done) { out.push(null); return; }
                out.push(n.value);
            }
        })().catch(function (e: unknown) { out.destroy(e); });
        return out;
    }

    function toWebAdapter(nodeStream: any): any {
        const controller: { current: { enqueue: (chunk: unknown) => void; close: () => void; error: (e: unknown) => void } | null } = { current: null };
        // The web controller rejects a second close()/enqueue after it settled, and pull
        // can run again after the readable side closed: settle exactly once.
        let settled = false;
        function pump(): void {
            if (settled) return;
            const chunk = nodeStream.read();
            if (chunk !== null) { controller.current?.enqueue(chunk); return; }
            // readableEnded is true only after the end event; after push(null) _readableState.ended is already true.
            if (nodeStream.readableEnded || nodeStream._readableState?.ended) {
                settled = true;
                controller.current?.close();
                return;
            }
            nodeStream.once("readable", pump);
        }
        nodeStream.once("error", function (e: any): void {
            if (settled) return;
            settled = true;
            controller.current?.error(e);
        });
        return new g.ReadableStream({
            start: function (c: { enqueue: (chunk: unknown) => void; close: () => void; error: (e: unknown) => void }): void { controller.current = c; },
            pull: pump,
            cancel: function (): void { settled = true; nodeStream.destroy(); },
        });
    }

    // Use the upstream implementation when present; without web-streams-adapter it throws TypeError("... is not a function").
    function withFallback<T extends unknown[], R>(
        primary: ((...args: T) => R) | undefined,
        fallback: (...args: T) => R,
    ): (...args: T) => R {
        return function (...args: T): R {
            if (primary) {
                try { return primary(...args); } catch (e) {
                    if (e instanceof TypeError === false || String(e.message).indexOf("not a function") < 0) throw e;
                }
            }
            return fallback(...args);
        };
    }
    rs.Readable.fromWeb = withFallback(rs.Readable.fromWeb, fromWebAdapter);
    rs.Readable.toWeb = withFallback(rs.Readable.toWeb, toWebAdapter);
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
    // Node exposes the request/response constructors on the module, and
    // libraries use them for `instanceof` checks and prototype patching. The
    // factories below build real instances of these constructors.
    let IncomingMessageCtor: any;
    let ServerResponseCtor: any;
    function getIncomingMessageCtor(): any {
        if (IncomingMessageCtor) return IncomingMessageCtor;
        const S: any = g.__nodeBuiltins.stream;
        function IncomingMessage(this: any, requestObj: any): void {
            const req: any = this;
            // Node's IncomingMessage is a Readable; use readable-stream rather than a plain emitter.
            S.Readable.call(req, { read: function (): void {} });
            req.method = requestObj.method;
            req.url = requestObj.url;
            req.httpVersion = "1.1";
            req.httpVersionMajor = 1;
            req.httpVersionMinor = 1;
            // Node's headers is a plain object with Object.prototype; qzjs's parser
            // deliberately returns null-prototype objects for safety, so convert here.
            req.headers = {};
            req.rawHeaders = [];
            if (requestObj.headers) {
                for (const k in requestObj.headers) {
                    req.headers[k] = requestObj.headers[k];
                    req.rawHeaders.push(k, requestObj.headers[k]);
                }
            }

            req.complete = false;
            req.socket = { remoteAddress: "127.0.0.1", remoteFamily: "IPv4",
                destroy: function (): void {}, setTimeout: function (): any { return this; }, on: function (): any { return this; } };
            req.connection = req.socket;
            req.setEncoding = function (): any { return req; };
            g.process.nextTick(function (): void {
                const body = requestObj.body;
                if (!body) { req.complete = true; req.push(null); return; }
                const reader = body.getReader();
                function pump(): void {
                    reader.read().then(function (r: any): void {
                        if (r.done) { req.complete = true; req.push(null); return; }
                        req.push(g.__qzBuffer.from(r.value));
                        pump();
                    }, function (e: any): void { req.destroy(e); });
                }
                pump();
            });
        }
        Object.setPrototypeOf(IncomingMessage.prototype, S.Readable.prototype);
        Object.defineProperty(IncomingMessage.prototype, "constructor", { value: IncomingMessage, writable: true, configurable: true });
        IncomingMessageCtor = IncomingMessage;
        return IncomingMessageCtor;
    }

    function incomingMessage(requestObj: any): any {
        return new (getIncomingMessageCtor())(requestObj);
    }

    function getServerResponseCtor(): any {
        if (ServerResponseCtor) return ServerResponseCtor;
        const S: any = g.__nodeBuiltins.stream;
        // Node's ServerResponse is a Writable; finish/close/backpressure all go to readable-stream.
        function ServerResponse(this: any, done: any): void {
            const res: any = this;
            S.Writable.call(res, {
                write: function (chunk: any, enc: any, cb: any): void {
                    res._chunks.push(toBytes(chunk, enc));
                    cb();
                },
            });
            res.statusCode = 200;
            res.statusMessage = "";
            res.headersSent = false;
            res._headers = {};
            res._chunks = [];
            let sent = false;
            res.setHeader = function (k: string, v: any): any {
                res._headers[String(k).toLowerCase()] = v; return res;
            };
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
            // Node flushes through writeHead (_implicitHeader): hooks installed on writeHead
            // (on-headers, e.g. Next's compression) must run before headersSent flips, or they
            // see headersSent=true and drop their header.
            res.flushHeaders = function (): void { res._implicitHeader(); };
            res.flush = function (): void {};
            res._implicitHeader = function (): void { res.writeHead(res.statusCode, res.statusMessage); };
            res.writeContinue = function (): void {};
            Object.defineProperty(res, "finished", {
                get: function (): boolean { return res.writableEnded; },
                configurable: true,
            });
            const origEnd = res.end;
            res.end = function (chunk?: any, enc?: any, cb?: any): any {
                return origEnd.call(res, chunk, enc, function (): void {
                    if (!sent) {
                        sent = true;
                        done({ status: res.statusCode, statusText: res.statusMessage,
                            headers: res._headers, _body: concatBytes(res._chunks) });
                    }
                    if (typeof cb === "function") cb();
                });
            };
        }
        Object.setPrototypeOf(ServerResponse.prototype, S.Writable.prototype);
        Object.defineProperty(ServerResponse.prototype, "constructor", { value: ServerResponse, writable: true, configurable: true });
        ServerResponseCtor = ServerResponse;
        return ServerResponseCtor;
    }

    function serverResponse(done: any): any {
        return new (getServerResponseCtor())(done);
    }

    function Agent(opts?: any) {
        this.options = opts || {};
        this.keepAlive = !!(opts && opts.keepAlive);
        this.maxSockets = (opts && opts.maxSockets) || Infinity;
        // Node's Agent keeps these containers from construction; consumers read
        // them directly (Object.keys(agent.freeSockets), agent.totalSocketCount).
        this.sockets = {};
        this.freeSockets = {};
        this.requests = {};
        this.totalSocketCount = 0;
    }
    Agent.prototype.destroy = function (): void {};

    // Server/ClientRequest/OutgoingMessage are exported classes in Node; consumers use
    // them for instanceof checks. They are EventEmitter subclasses here.
    function Server(this: any): void { g.EventEmitter.call(this); }
    Server.prototype = Object.create(g.EventEmitter.prototype);
    Server.prototype.constructor = Server;
    function OutgoingMessage(this: any): void { g.EventEmitter.call(this); }
    OutgoingMessage.prototype = Object.create(g.EventEmitter.prototype);
    OutgoingMessage.prototype.constructor = OutgoingMessage;
    function ClientRequest(this: any): void { OutgoingMessage.call(this); }
    ClientRequest.prototype = Object.create(OutgoingMessage.prototype);
    ClientRequest.prototype.constructor = ClientRequest;
    function createServer(opts: any, listener?: any): any {
        if (typeof opts === "function") { listener = opts; opts = {}; }
        const server: any = new Server();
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
                            // Next's request handler is async: a rejected promise must not be dropped,
                            // or the serve callback never resolves and the client waits forever.
                            const ret = listener ? listener(req, res) : server.emit("request", req, res);
                            if (ret && typeof ret.then === "function") {
                                ret.then(undefined, function (e: any): void {
                                    // QuickJS stacks are frames-only: keep the message head.
                                    const st = e && e.stack ? String(e.stack) : "";
                                    const head = e && e.name ? String(e.name) + (e.message ? ": " + String(e.message) : "") : String(e);
                                    console.log("HTTP-REJECT " + (st.indexOf(head) >= 0 ? st : head + (st ? "\n" + st : "")));
                                    if (!res.writableEnded) {
                                        if (!res.headersSent) res.statusCode = 500;
                                        res.end(String((e && e.message) || e));
                                    }
                                });
                            }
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
        // Node accepts either request(url[, options]) or request(options).
        if (url && typeof url === "object") { opts = url; url = undefined; }
        let target: string;
        if (typeof url === "string") {
            target = url;
        } else {
            const o = opts || {};
            const protocol = o.protocol || "http:";
            const host = o.hostname || o.host || "localhost";
            const pathPart = String(o.path || "/");
            target = String(protocol) + "//" + host + (o.port ? ":" + o.port : "")
                + (pathPart.charAt(0) === "/" ? pathPart : "/" + pathPart);
        }
        const req: any = new ClientRequest();
        const chunks: any[] = [];
        req.write = function (c: any): boolean { chunks.push(toBytes(c)); return true; };
        req.setHeader = function (): any { return req; };
        req.getHeader = function (): any { return undefined; };
        req.removeHeader = function (): void {};
        req.abort = req.destroy = function (): void {
            if (timeoutId !== null) { g.clearTimeout(timeoutId); timeoutId = null; }
            req.emit("abort");
        };
        // Node's ClientRequest.setTimeout: arm a timer, emit "timeout" (the
        // proxy's callback destroys the request), and drop it once the response
        // or an error arrives.
        let timeoutId: any = null;
        req.setTimeout = function (ms: number, cb?: any): any {
            if (cb) req.once("timeout", cb);
            if (timeoutId !== null) g.clearTimeout(timeoutId);
            timeoutId = g.setTimeout(function (): void { req.emit("timeout"); }, ms);
            return req;
        };
        req.end = function (body?: any): void {
            if (body !== undefined && body !== null) req.write(body);
            const payload = concatBytes(chunks);
            const o: any = { method: (opts && opts.method) || "GET", headers: (opts && opts.headers) || {} };
            if (payload.length) o.body = payload;
            globalThis.fetch(target, o).then(function (r: any): void {
                if (timeoutId !== null) { g.clearTimeout(timeoutId); timeoutId = null; }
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
                // Node's ClientRequest is also an emitter: the response arrives
                // as a "response" event (httpxy's proxy subscribes to it).
                req.emit("response", res);
                r.arrayBuffer().then(function (ab: any): void {
                    if (ab.byteLength) res.emit("data", g.__qzBuffer.from(new Uint8Array(ab)));
                    res.emit("end");
                }, function (e: any): void { res.emit("error", e); });
            }, function (e: any): void {
                if (timeoutId !== null) { g.clearTimeout(timeoutId); timeoutId = null; }
                req.emit("error", e);
            });
        };
        // Node assigns a socket and emits "socket" before the request goes out;
        // proxies wait for it before piping the request body (httpxy does).
        // There is no real socket object here, only the event and a stand-in
        // with the fields consumers read.
        g.process.nextTick(function (): void {
            const socket: any = {
                pending: false, writable: true, destroyed: false,
                remoteAddress: "127.0.0.1", remoteFamily: "IPv4",
                on: function (): any { return socket; }, once: function (): any { return socket; },
                setTimeout: function (): any { return socket; },
                destroy: function (): void { socket.destroyed = true; },
            };
            req.emit("socket", socket);
        });
        return req;
    }
    function get(url: any, opts: any, cb?: any): any { const r = request(url, opts, cb); r.end(); return r; }
    const httpMod: any = {
        createServer: createServer, Agent: Agent, globalAgent: new Agent({ keepAlive: true }),
        Server: Server, ClientRequest: ClientRequest, OutgoingMessage: OutgoingMessage,
        IncomingMessage: getIncomingMessageCtor(),
        ServerResponse: getServerResponseCtor(),
        request: request, get: get, maxHeaderSize: 16384,
        validateHeaderName: function (name: any): void {
            if (typeof name !== "string" || !/^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/.test(name)) {
                const e: any = new TypeError('Header name must be a valid HTTP token ["' + String(name) + '"]');
                e.code = "ERR_INVALID_HTTP_TOKEN";
                throw e;
            }
        },
        validateHeaderValue: function (name: any, value: any): void {
            httpMod.validateHeaderName(name);
            if (value === undefined) {
                const e: any = new TypeError('Invalid value "undefined" for header "' + name + '"');
                e.code = "ERR_HTTP_INVALID_HEADER_VALUE";
                throw e;
            }
            const str = String(value);
            for (let i = 0; i < str.length; i++) {
                const c = str.charCodeAt(i);
                if (c === 9 || (c >= 0x20 && c <= 0xff && c !== 0x7f)) continue;   // HTAB and printable/8-bit
                const e: any = new TypeError('Invalid character in header content ["' + name + '"]');
                e.code = "ERR_INVALID_CHAR";
                throw e;
            }
        },
        setMaxIdleHTTPParsers: function (n: any): void {
            if (typeof n !== "number" || !isFinite(n) || n < 0) throw new RangeError("Invalid value for setMaxIdleHTTPParsers");
        },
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
        IncomingMessage: getIncomingMessageCtor(),
        ServerResponse: getServerResponseCtor(),
        request: request, get: get,
    };
    registerBuiltin("https", httpsMod);
    // http2: the shape Next's proxy loader (httpxy) reads at load time. Real
    // h2 serving/client work is qzjs.http2's job; the entry points fail loudly
    // instead of silently pretending.
    registerBuiltin("http2", {
        createServer: function (): any { throw new Error("http2.createServer is not supported (node-compat)"); },
        createSecureServer: function (): any { throw new Error("http2.createSecureServer is not supported (node-compat)"); },
        connect: function (): any { throw new Error("http2.connect is not supported (node-compat)"); },
        Http2ServerRequest: function () {},
        Http2ServerResponse: function () {},
        Http2Session: function () {},
        Http2Stream: function () {},
        sensitiveHeaders: Symbol.for("nodejs.http2.sensitiveHeaders"),
        constants: { NGHTTP2_REFUSED_STREAM: 7 },
    });
    // Same strictness as Node (inet_pton): no leading zeros or octets > 255,
    // at most one "::", 1-4 hex digits per group, an IPv4 tail counts as two
    // groups, and a zone id is accepted for IPv6.
    function isIPv4Fn(s: any): boolean {
        const parts = String(s).split(".");
        if (parts.length !== 4) return false;
        for (let i = 0; i < 4; i++) {
            if (!/^(0|[1-9]\d{0,2})$/.test(parts[i])) return false;
            if (Number(parts[i]) > 255) return false;
        }
        return true;
    }
    function isIPv6Fn(s: any): boolean {
        let str = String(s);
        const zone = str.indexOf("%");
        if (zone >= 0) str = str.slice(0, zone);
        if (str.indexOf(":") < 0) return false;
        const dbl = str.indexOf("::");
        if (dbl >= 0 && str.indexOf("::", dbl + 1) >= 0) return false;
        const okGroup = function (x: string, last: boolean): boolean {
            return (last && isIPv4Fn(x)) || /^[0-9a-fA-F]{1,4}$/.test(x);
        };
        if (dbl >= 0) {
            const head = str.slice(0, dbl), tail = str.slice(dbl + 2);
            const groups = (head ? head.split(":") : []).concat(tail ? tail.split(":") : []);
            if (groups.length >= 8) return false;
            return groups.every(function (x: string, i: number): boolean { return okGroup(x, i === groups.length - 1); });
        }
        const groups = str.split(":");
        if (groups.length !== 8) return false;
        return groups.every(function (x: string, i: number): boolean { return okGroup(x, i === 7); });
    }
    // net.Socket / net.Server are real constructors (instanceof works); the
    // no-op socket methods keep shape-only consumers alive. Connecting is still
    // unsupported (createServer/connect throw).
    function Socket(this: any, opts?: any): void {
        g.EventEmitter.call(this);
        this.destroyed = false; this.connecting = false;
        this.readable = true; this.writable = true;
        this.remoteAddress = undefined; this.remoteFamily = undefined; this.remotePort = undefined;
    }
    Socket.prototype = Object.create(g.EventEmitter.prototype);
    Socket.prototype.constructor = Socket;
    Socket.prototype.destroy = function (): void { this.destroyed = true; };
    Socket.prototype.setTimeout = function (_ms?: any, cb?: any): any { if (typeof cb === "function") this.once("timeout", cb); return this; };
    Socket.prototype.write = function (): boolean { return true; };
    Socket.prototype.end = function (): void {};
    Socket.prototype.setNoDelay = function (): any { return this; };
    Socket.prototype.setKeepAlive = function (): any { return this; };
    Socket.prototype.ref = function (): any { return this; };
    Socket.prototype.unref = function (): any { return this; };
    Socket.prototype.address = function (): any { return {}; };
    function NetServer(this: any, listener?: any): void {
        g.EventEmitter.call(this);
        if (typeof listener === "function") this.on("connection", listener);
    }
    NetServer.prototype = Object.create(g.EventEmitter.prototype);
    NetServer.prototype.constructor = NetServer;
    NetServer.prototype.listen = function (): any { throw new Error("net.Server.listen is not supported (node-compat)"); };
    NetServer.prototype.close = function (cb?: any): any { if (typeof cb === "function") g.process.nextTick(cb); return this; };
    NetServer.prototype.address = function (): any { return {}; };
    // autoSelectFamily defaults are runtime state; the HTTP client does not
    // consult them yet, but the get/set contract (validation) is real.
    let autoSelectFamily = true;
    let autoSelectFamilyAttemptTimeout = 250;
    registerBuiltin("net", {
        isIPv4: isIPv4Fn,
        isIPv6: isIPv6Fn,
        isIP: function (s: any): number { return isIPv4Fn(s) ? 4 : isIPv6Fn(s) ? 6 : 0; },
        Socket: Socket,
        Server: NetServer,
        Stream: g.EventEmitter,
        createServer: function (): any { throw new Error("net.createServer is not supported (node-compat)"); },
        connect: function (): any { throw new Error("net.connect is not supported (node-compat)"); },
        createConnection: function (): any { throw new Error("net.createConnection is not supported (node-compat)"); },
        getDefaultAutoSelectFamily: function (): boolean { return autoSelectFamily; },
        setDefaultAutoSelectFamily: function (v: any): void {
            if (typeof v !== "boolean") {
                const e: any = new TypeError("The \"val\" argument must be of type boolean. Received " + typeof v);
                e.code = "ERR_INVALID_ARG_TYPE";
                throw e;
            }
            autoSelectFamily = v;
        },
        getDefaultAutoSelectFamilyAttemptTimeout: function (): number { return autoSelectFamilyAttemptTimeout; },
        setDefaultAutoSelectFamilyAttemptTimeout: function (v: any): void {
            const n = Number(v);
            if (typeof v !== "number" || Number.isNaN(n)) {
                const e: any = new TypeError("The \"value\" argument must be of type number. Received " + typeof v);
                e.code = "ERR_INVALID_ARG_TYPE";
                throw e;
            }
            if (n <= 0 || n > 2147483647) {
                const e: any = new RangeError("The value of \"value\" is out of range. It must be >= 0 && <= 2147483647. Received " + n);
                e.code = "ERR_OUT_OF_RANGE";
                throw e;
            }
            autoSelectFamilyAttemptTimeout = n < 10 ? 10 : n;
        },
    });
    registerBuiltin("tls", {
        connect: function (): any { throw new Error("tls.connect is not supported (node-compat)"); },
        createServer: function (): any { throw new Error("tls.createServer is not supported (node-compat)"); },
    });
    registerBuiltin("constants", { F_OK: 0, R_OK: 4, W_OK: 2, X_OK: 1, O_RDONLY: 0, O_WRONLY: 1, O_RDWR: 2 });
    // Virtual child_process: virtual process table + no shell. Commands are
    // looked up in an empty virtual executable table; not found -> exit 127.
    const makeSpawnResult = function (command: string, args: string[], opts: any): any {
        const o = opts || {};
        const argv = [String(command)].concat(args || []);
        const proc = g.__qzProcSys.create(argv, { cwd: o.cwd ? String(o.cwd) : undefined, env: o.env });
        const stderrText = "not found: " + String(command) + "\\n";
        g.__qzProcSys.finish(proc, 127, null);
        let stdout: any = g.__qzBuffer.alloc(0);
        let stderr: any = g.__qzBuffer.from(stderrText);
        if (o.encoding && o.encoding !== "buffer") { stdout = stdout.toString(o.encoding); stderr = stderr.toString(o.encoding); }
        return {
            pid: proc.pid, output: [null, stdout, stderr], stdout, stderr,
            status: 127, signal: null, error: null,
        };
    };
    const childProcessMod: any = {
        spawn: function (command: any, args?: any, options?: any): any {
            if (args && !Array.isArray(args)) { options = args; args = []; }
            const o = options || {};
            const proc = g.__qzProcSys.create([String(command)].concat(args || []), { cwd: o.cwd ? String(o.cwd) : undefined, env: o.env });
            const ev: any = g.EventEmitter ? new g.EventEmitter() : {};
            ev.pid = proc.pid;
            ev.kill = function (sig?: any): boolean { return g.__qzProcSys.kill(proc.pid, sig === undefined ? "SIGTERM" : sig); };
            if (g.EventEmitter) {
                g.process.nextTick(function (): void {
                    g.__qzProcSys.finish(proc, 127, null);
                    ev.emit("exit", 127, null);
                    ev.emit("close", 127, null);
                });
            }
            return ev;
        },
        spawnSync: function (command: any, args?: any, options?: any): any {
            if (args && !Array.isArray(args)) { options = args; args = []; }
            return makeSpawnResult(command, args || [], options || {});
        },
        exec: function (command: any, options: any, cb: any): any {
            if (typeof options === "function") { cb = options; options = {}; }
            const o = options || {};
            const argv = String(command).trim().split(/\s+/).filter(Boolean);
            const proc = g.__qzProcSys.create(argv, { cwd: o.cwd ? String(o.cwd) : undefined, env: o.env });
            const stdout = g.__qzBuffer.alloc(0);
            const stderr = g.__qzBuffer.from("not found: " + String(command) + "\\n");
            g.__qzProcSys.finish(proc, 127, null);
            const err: any = new Error("Command failed: " + command);
            err.status = 127; err.signal = null; err.pid = proc.pid;
            err.stdout = stdout; err.stderr = stderr;
            g.process.nextTick(function (): void { if (cb) cb(err, stdout, stderr); });
            return { pid: proc.pid };
        },
        execSync: function (command: any, options: any): any {
            const o = options || {};
            const argv = String(command).trim().split(/\s+/).filter(Boolean);
            const proc = g.__qzProcSys.create(argv, { cwd: o.cwd ? String(o.cwd) : undefined, env: o.env });
            const stderr = g.__qzBuffer.from("not found: " + String(command) + "\\n");
            g.__qzProcSys.finish(proc, 127, null);
            const err: any = new Error("Command failed: " + command);
            err.status = 127; err.signal = null; err.pid = proc.pid;
            err.stdout = g.__qzBuffer.alloc(0); err.stderr = stderr;
            throw err;
        },
        execFile: function (file: any, args?: any, options?: any, cb?: any): any {
            return childProcessMod.spawn(file, args, options, cb);
        },
        execFileSync: function (file: any, args?: any, options?: any): any {
            if (args && !Array.isArray(args)) { options = args; args = []; }
            const r: any = childProcessMod.spawnSync(file, args || [], options || {});
            if (r.status !== 0) {
                const e: any = new Error("Command failed: " + file + " " + (args || []).join(" "));
                e.status = r.status; e.signal = r.signal; e.pid = r.pid;
                e.stdout = r.stdout; e.stderr = r.stderr;
                throw e;
            }
            return r.stdout;
        },
        fork: function (modulePath: any, args?: any, options?: any): any {
            if (args && !Array.isArray(args)) { options = args; args = []; }
            const o = options || {};
            const argv = [String(modulePath)].concat(args || []);
            const proc = g.__qzProcSys.create(argv, { cwd: o.cwd ? String(o.cwd) : undefined, env: o.env });
            const ev: any = g.EventEmitter ? new g.EventEmitter() : {};
            ev.pid = proc.pid;
            let done = false;
            const finish = function (code: number, sig: string | null): void {
                if (done) return;
                done = true;
                if (worker) { try { worker.terminate(); } catch (e) {} worker = null; }
                g.__qzProcSys.finish(proc, code, sig);
                ev.emit("exit", code, sig);
                ev.emit("close", code, sig);
            };
            ev.kill = function (sig?: any): boolean {
                const name = sig === undefined ? "SIGTERM" : sig;
                if (done) return false;
                try { if (worker) worker.terminate(); } catch (e) {}
                return g.__qzProcSys.kill(proc.pid, name);
            };
            let worker: any = null;
            try {
                const fsmod: any = g.qzjs && g.qzjs.fs;
                const abs = path.isAbsolute(String(modulePath)) ? String(modulePath)
                    : path.resolve(g.process.cwd(), String(modulePath));
                if (fsmod && typeof fsmod.existsSync === "function" && fsmod.existsSync(abs) &&
                    typeof g.Worker === "function") {
                    const wrapper = "/tmp/qzjs-fork-" + g.process.pid + "-" + proc.pid + ".js";
                    const moduleUrl = "file://" + abs;
                    const childArgv = [String(g.process.execPath || "qzjs"), abs].concat(args || []);
                    const childCwd = o.cwd ? String(o.cwd) : g.process.cwd();
                    const childEnv = o.env !== undefined ? o.env : (g.process.env || {});
                    const src =
                        "(function(){\n" +
                        "var _handlers = [];\n" +
                        "globalThis.process = {\n" +
                        "  argv: " + JSON.stringify(childArgv) + ",\n" +
                        "  cwd: function(){ return " + JSON.stringify(childCwd) + "; },\n" +
                        "  env: " + JSON.stringify(childEnv || {}) + ",\n" +
                        "  send: function(m){ postMessage(m); },\n" +
                        "  on: function(ev, fn){ if (ev === 'message') { _handlers.push(fn); if (typeof onmessage === 'undefined') { onmessage = function(e){ for (var i=0;i<_handlers.length;i++) _handlers[i](e.data); }; } } return this; },\n" +
                        "  once: function(ev, fn){ return this.on(ev, fn); },\n" +
                        "  exit: function(code){ postMessage({ __qz_fork_exit__: (code === undefined ? 0 : Number(code)) }); close(); }\n" +
                        "};\n" +
                        "globalThis.onmessage = function(e){ for (var i=0;i<_handlers.length;i++) _handlers[i](e.data); };\n" +
                        "importScripts(" + JSON.stringify(moduleUrl) + ");\n" +
                        "})();\n";
                    fsmod.writeFileSync(wrapper, src);
                    worker = new g.Worker("file://" + wrapper);
                    try { fsmod.unlinkSync(wrapper); } catch (e) {}
                    ev.send = function (msg: any): boolean { try { worker.postMessage(msg); return true; } catch (e) { return false; } };
                    worker.onmessage = function (e: any): void {
                        const d = e && e.data;
                        if (d && typeof d === "object" && d.__qz_fork_exit__ !== undefined) {
                            finish(Number(d.__qz_fork_exit__) || 0, null);
                            return;
                        }
                        ev.emit("message", d);
                    };
                    worker.onerror = function (e: any): void {
                        ev.emit("error", e);
                        finish(1, null);
                    };
                    return ev;
                }
            } catch (e) {
                try { if (worker) worker.terminate(); } catch (e2) {}
                worker = null;
            }
            /* Fallback: no Worker-backed execution available; virtual process exits 127. */
            if (g.EventEmitter) {
                g.process.nextTick(function (): void {
                    const r = makeSpawnResult(String(modulePath), args || [], o);
                    finish(r.status, null);
                });
            }
            ev.send = function (): boolean { return false; };
            return ev;
        },
    };
    registerBuiltin("child_process", childProcessMod);
    // v8's heap statistics deliberately carry no real data; shape only, memory monitors read 0.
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
    // readline: line splitting over an input stream plus the terminal helpers.
    // The terminal helpers are no-ops on a non-TTY; pi imports readline while
    // building its TUI even when it only prints --version.
    function createReadlineInterface(opts: any): any {
        const input = opts && opts.input;
        const output = opts && opts.output;
        const iface: any = new g.EventEmitter();
        let buf = "";
        if (input && typeof input.on === "function") {
            input.on("data", function (d: any): void {
                buf += String(d);
                let i;
                while ((i = buf.indexOf("\n")) >= 0) {
                    const line = buf.slice(0, i).replace(/\r$/, "");
                    buf = buf.slice(i + 1);
                    iface.emit("line", line);
                }
            });
            input.on("end", function (): void {
                if (buf) { iface.emit("line", buf); buf = ""; }
                iface.emit("close");
            });
        }
        iface.question = function (q: string, cb: any): void {
            if (output && output.write) output.write(q);
            iface.once("line", function (line: string): void { cb(line); });
        };
        iface.setPrompt = function (): void {};
        iface.prompt = function (): void {};
        iface.pause = function (): any { return iface; };
        iface.resume = function (): any { return iface; };
        iface.close = function (): void { iface.emit("close"); };
        iface.write = function (d: any): void { if (output && output.write) output.write(d); };
        return iface;
    }
    registerBuiltin("readline", {
        createInterface: createReadlineInterface,
        Interface: function () {},
        clearLine: function (stream: any, dir: any, cb?: any): boolean { if (cb) cb(); return true; },
        clearScreenDown: function (stream: any, cb?: any): boolean { if (cb) cb(); return true; },
        cursorTo: function (stream: any, x: any, y?: any, cb?: any): boolean { if (typeof y === "function") { cb = y; } if (cb) cb(); return true; },
        moveCursor: function (stream: any, dx: any, dy: any, cb?: any): boolean { if (cb) cb(); return true; },
        emitKeypressEvents: function (): void {},
    });
    registerBuiltin("readline/promises", {
        createInterface: function (opts: any): any {
            const iface: any = createReadlineInterface(opts);
            iface.question = function (q: string): Promise<string> {
                return new Promise(function (resolve: any): void {
                    if (opts && opts.output && opts.output.write) opts.output.write(q);
                    iface.once("line", resolve);
                });
            };
            return iface;
        },
    });
    // vm: contexts are sandbox objects used as the scope of a direct eval (with).
    // This is not V8's realm isolation -- var declarations do not land on the
    // sandbox and there is no separate global object -- but it makes
    // `globalThis` inside the evaluated code resolve to the sandbox, which is
    // what Next's edge sandbox relies on (it patches constructors per context).
    const vmMod: any = {
        // A function body, so `with` is legal even though this file is an ES module.
        // After the eval, top-level function/var declarations are copied onto the
        // sandbox: a real vm context makes them globals, while a direct eval leaves
        // them in this function's variable environment.
        __runWithContext: new Function("ctx", "code", `
            var names = [];
            var re = /(?:^|\\n)\\s*(?:async\\s+)?function\\s+([A-Za-z_$][A-Za-z0-9_$]*)|(?:^|\\n)\\s*var\\s+([A-Za-z_$][A-Za-z0-9_$]*)/g;
            var m;
            while ((m = re.exec(code))) names.push(m[1] || m[2]);
            var result;
            with (ctx) { result = eval(code); }
            for (var i = 0; i < names.length; i++) {
                try { var v = eval(names[i]); if (v !== undefined) ctx[names[i]] = v; } catch (e) {}
            }
            return result;
        `),
        createContext: function (sandbox?: any, options?: any): any {
            const ctx = sandbox && typeof sandbox === "object" ? sandbox : {};
            // A real vm context has its own realm globals; the with-scope only
            // covers identifier lookup, not property reads like context.Error
            // (Next patches context.Error.prepareStackTrace). Copy the standard
            // constructors so property access finds them too.
            const names = ["Object", "Function", "Array", "Number", "Boolean", "String", "Symbol", "Date", "RegExp",
                "Error", "EvalError", "RangeError", "ReferenceError", "SyntaxError", "TypeError", "URIError",
                "JSON", "Math", "Promise", "Map", "Set", "WeakMap", "WeakSet", "Proxy", "Reflect",
                "ArrayBuffer", "DataView", "Uint8Array", "Int8Array", "Uint8ClampedArray", "Int16Array",
                "Uint16Array", "Int32Array", "Uint32Array", "Float32Array", "Float64Array",
                "BigInt64Array", "BigUint64Array", "BigInt", "parseInt", "parseFloat", "isNaN", "isFinite",
                "encodeURIComponent", "decodeURIComponent", "encodeURI", "decodeURI"];
            for (let i = 0; i < names.length; i++) {
                const name = names[i];
                if (name in ctx || g[name] === undefined) continue;
                Object.defineProperty(ctx, name, { value: g[name], writable: true, enumerable: false, configurable: true });
            }
            Object.defineProperty(ctx, "__qz_vm_context__", { value: true, enumerable: false, configurable: true });
            // A real vm context has its own Error constructor, so patching it (Next's
            // stack formatter) cannot affect host errors. The proxy keeps that
            // separation: prepareStackTrace is stored aside instead of on the host Error.
            if (g.Error) {
                const formatter: any = { fn: undefined };
                ctx.Error = new Proxy(g.Error, {
                    get: function (target: any, prop: any, receiver: any): any {
                        if (prop === "prepareStackTrace") return formatter.fn;
                        return Reflect.get(target, prop, receiver);
                    },
                    set: function (target: any, prop: any, value: any): boolean {
                        if (prop === "prepareStackTrace") { formatter.fn = value; return true; }
                        target[prop] = value; return true;
                    },
                });
            }
            return ctx;
        },
        isContext: function (ctx: any): boolean { return !!(ctx && ctx.__qz_vm_context__); },
        runInContext: function (code: any, ctx: any, options?: any): any {
            if (!ctx || typeof ctx !== "object") return (0, eval)(String(code));
            return vmMod.__runWithContext(ctx, String(code));
        },
        runInThisContext: function (code: any): any { return (0, eval)(String(code)); },
        runInNewContext: function (code: any, sandbox?: any): any { return vmMod.runInContext(code, vmMod.createContext(sandbox || {})); },
        compileFunction: function (code: any, params: any, options: any): any {
            return new Function((params || []).join(","), String(code));
        },
        Script: function (this: any, code: any) {
            this.runInThisContext = function (): any { return (0, eval)(String(code)); };
            this.runInNewContext = function (sandbox: any): any { return vmMod.runInContext(code, vmMod.createContext(sandbox || {})); };
            this.runInContext = function (ctx: any): any { return vmMod.runInContext(code, ctx); };
        },
    };
    registerBuiltin("vm", vmMod);
    registerBuiltin("timers/promises", {
        setImmediate: function (v?: any): any { return new Promise(function (res: any): void { setTimeout(function (): void { res(v); }, 0); }); },
        setTimeout: function (ms: number, v?: any): any { return new Promise(function (res: any): void { setTimeout(function (): void { res(v); }, ms); }); },
    });
    registerBuiltin("querystring", {        parse: function (s: any): any {            const out: any = {};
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
                // Node renders null/undefined as the empty string ("k="), it does not drop them.
                const vals = Array.isArray(v) ? v : [v];
                for (let i = 0; i < vals.length; i++) {
                    const val = vals[i] === null || vals[i] === undefined ? "" : String(vals[i]);
                    parts.push(encodeURIComponent(k) + "=" + encodeURIComponent(val));
                }
            }
            return parts.join("&");
        },
        escape: function (s: any): string { return encodeURIComponent(String(s)); },
        unescape: function (s: any): string { return decodeURIComponent(String(s)); },
    });
    if (g.__nodeBuiltins.querystring) {
        // Node's aliases: encode is stringify, decode is parse (the same functions).
        g.__nodeBuiltins.querystring.encode = g.__nodeBuiltins.querystring.stringify;
        g.__nodeBuiltins.querystring.decode = g.__nodeBuiltins.querystring.parse;
    }
    const dnsPromises: any = {
        lookup: function (): any { return Promise.resolve({ address: "127.0.0.1", family: 4 }); },
        resolve: function (): any { return Promise.resolve(["127.0.0.1"]); },
        resolve4: function (): any { return Promise.resolve(["127.0.0.1"]); },
    };
    registerBuiltin("dns", {
        lookup: function (host: any, opts: any, cb: any): void {
            if (typeof opts === "function") { cb = opts; }
            cb(null, "127.0.0.1", 4);
        },
        resolve: function (host: any, cb: any): void { cb(null, ["127.0.0.1"]); },
        resolve4: function (host: any, cb: any): void { cb(null, ["127.0.0.1"]); },
        promises: dnsPromises,
    });
    registerBuiltin("dns/promises", dnsPromises);
    // zlib: the streaming entries are Transform streams over the public
    // CompressionStream / DecompressionStream. The synchronous and one-shot
    // callback entries cannot be built from an async stream API, so they fail
    // loudly instead of returning the input unchanged (a silent wrong value:
    // the caller would label the bytes gzip/deflate when they are not).
    const zlibNotSupported = function (name: string): any {
        return function (): any { throw new Error("zlib." + name + " is not supported (node-compat): qzjs has no synchronous compression API"); };
    };
    function zlibBytes(chunk: any, enc?: any): Uint8Array {
        if (typeof chunk === "string") return enc === "latin1" || enc === "binary" ? latin1Encode(chunk) : utf8Encode(chunk);
        if (chunk instanceof Uint8Array) return chunk;
        if (chunk instanceof ArrayBuffer) return new Uint8Array(chunk);
        return utf8Encode(String(chunk));
    }
    function webZlibTransform(StreamCtor: any, format: string): any {
        const S: any = g.__nodeBuiltins.stream;
        const web: any = new StreamCtor(format);
        const writer = web.writable.getWriter();
        const reader = web.readable.getReader();
        let markDrained: any;
        const drained = new Promise<void>(function (resolve: any): void { markDrained = resolve; });
        const t: any = new S.Transform({
            transform: function (chunk: any, enc: any, cb: any): void {
                writer.write(zlibBytes(chunk, enc)).then(function (): void { cb(); }, cb);
            },
            flush: function (cb: any): void {
                writer.close().then(function (): Promise<void> { return drained; }).then(function (): void { cb(); }, cb);
            },
        });
        // Node's zlib streams expose flush(); the host compressor is one-shot
        // (it emits at close), so there is nothing to flush early - but callers
        // such as Next's compression middleware call it and would throw.
        t.flush = function (kind: any, cb: any): void {
            if (typeof kind === "function") cb = kind;
            if (typeof cb === "function") cb();
        };
        // Push compressed output as soon as the web stream produces it; the loop ends
        // when close() completes the stream.
        (function pump(): void {
            reader.read().then(function (r: any): void {
                if (r.done) { markDrained(); return; }
                t.push(g.__qzBuffer.from(r.value));
                pump();
            }, function (): void { markDrained(); });
        })();
        return t;
    }
    const zlibMod: any = {
        constants: { Z_NO_FLUSH: 0, Z_SYNC_FLUSH: 2, Z_FINISH: 4, Z_DEFAULT_COMPRESSION: -1, Z_OK: 0, Z_STREAM_END: 1 },
        deflateSync: zlibNotSupported("deflateSync"), inflateSync: zlibNotSupported("inflateSync"),
        gzipSync: zlibNotSupported("gzipSync"), gunzipSync: zlibNotSupported("gunzipSync"),
        brotliCompressSync: zlibNotSupported("brotliCompressSync"), brotliDecompressSync: zlibNotSupported("brotliDecompressSync"),
        createGzip: function (): any { return webZlibTransform(g.CompressionStream, "gzip"); },
        createGunzip: function (): any { return webZlibTransform(g.DecompressionStream, "gzip"); },
        createDeflate: function (): any { return webZlibTransform(g.CompressionStream, "deflate"); },
        createInflate: function (): any { return webZlibTransform(g.DecompressionStream, "deflate"); },
        createDeflateRaw: function (): any { return webZlibTransform(g.CompressionStream, "deflate-raw"); },
        createInflateRaw: function (): any { return webZlibTransform(g.DecompressionStream, "deflate-raw"); },
        deflate: zlibNotSupported("deflate"), inflate: zlibNotSupported("inflate"),
        gzip: zlibNotSupported("gzip"), gunzip: zlibNotSupported("gunzip"),
    };
    // The stream classes are constructors in Node; the factories return the same
    // stream objects, so `new zlib.Gzip()` works through them.
    for (const k of ["Gzip", "Gunzip", "Deflate", "Inflate", "DeflateRaw", "InflateRaw", "Unzip"])
        zlibMod[k] = zlibMod["create" + k];
    registerBuiltin("zlib", zlibMod);
    // inspector is unsupported by contract: url() returns undefined, meaning no debugger attached.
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
    // AsyncLocalStorage: context is propagated by the engine across promise reactions
    // (qzjs.asyncContext). When the host lacks it, degrade to a single-store approximation.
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

// OpenTelemetry: Next bundles @opentelemetry/api as an optional dependency. With no real
// exports, provide a no-op shape so tracing code can call it without changing behavior.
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

// V8 CallSite shape completion: QuickJS's call site lacks methods that libraries such as depd call directly.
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
