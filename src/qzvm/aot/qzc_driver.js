"use strict";
const path = require("path");
const fs = require("fs");
const { compileTS } = require("./emitter.js");
const loaderSource = require("./qzc_loader_source.js");
const compilerSys = {
    fileExists: file => fs.existsSync(file),
    readFile: file => fs.readFileSync(file, "utf8"),
    directoryExists: () => true,
    getDirectories: () => [],
    realpath: file => file,
    useCaseSensitiveFileNames: true,
    newLine: "\n",
};

function base64(bytes, start = 0, end = bytes.length) {
    const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let out = "";
    for (let i = start; i < end; i += 3) {
        const a = bytes[i];
        const b = i + 1 < end ? bytes[i + 1] : 0;
        const c = i + 2 < end ? bytes[i + 2] : 0;
        const n = (a << 16) | (b << 8) | c;
        out += alphabet[(n >>> 18) & 63] + alphabet[(n >>> 12) & 63];
        out += i + 1 < end ? alphabet[(n >>> 6) & 63] : "=";
        out += i + 2 < end ? alphabet[n & 63] : "=";
    }
    return out;
}

// JSON.parse/stringify used to fall back to interp via a fixed list; emit/split.js's cost model
// now picks which loop body to split by AST-boundary operation density, no longer special-casing
// by function name/JSON.
function buildQzc(input, wasmName, moduleName, moduleVersion) {
    // qzc.c reads the real table capacity from the embedded libqzvm and injects it;
    // the fallback stays undefined so compileTS uses its own INMOD_TABLE_CAP constant.
    const tableCap = Number(globalThis.__qzcTableCap) || undefined;
    /* tsc picks ScriptKind by extension: .js is parsed as JS and top-level functions are not
     * collected. For non-.ts input, use a virtual .ts name in the same directory to read the same
     * source so it is parsed as TS (JS is a subset of TS). */
    const isTs = /\.ts$/.test(input);
    const programInput = isTs ? input : input + ".ts";
    const sys = isTs ? compilerSys : {
        ...compilerSys,
        fileExists: f => f === programInput || fs.existsSync(f),
        readFile: f => f === programInput ? fs.readFileSync(input, "utf8") : fs.readFileSync(f, "utf8"),
        realpath: f => f === programInput ? programInput : f,
    };
    const result = compileTS(programInput, null, {
        inModuleLink: true,
        inModuleTableCap: tableCap,
        interpSplit: true,
        sys,
        cwd: globalThis.__qzcCwd || process.cwd(),
        /* qzc does not consume tsc semantic diagnostics; noCheck removes the bind/check cost for
         * large inputs like zod. interp emission reuses program1's checker, so no second program
         * is needed. */
        compilerOptions: { noLib: true, noCheck: true },
    });
    const funcs = result.funcMeta || [];
    // main is optional: event-driven apps may export only handlers, invoked by the host per event.
    const interpNames = [...new Set([
        ...funcs.filter(f => f.mode === "interp").map(f => f.name),
        ...(result.modInterpBindings || []),
        ...(result.interpFragNames || []),
    ])];
    const imports = ["fs_read", "drain", "clock_time_get", "fd_close", "fd_write", "fd_seek", "fd_fdstat_get",
        "sqlite_open", "sqlite_call", "sqlite_close"]
        .map(name => ({ module: "qz_host", name, kind: "function" }));
    /* The loader must execute bytecode, not generated JS source. Wrap the interp
     * bindings here; qzc compiles this wrapper with qz_compile and stores only the
     * resulting bytecode in qzc.meta. */
    const entries = interpNames.map(name => {
        if ((result.modInterpBindings || []).includes(name)) {
            const local = name.replace(/\$/g, "$local");
            return `${JSON.stringify(name)}: typeof ${name} !== "undefined" ? ${name} : (typeof ${local} !== "undefined" ? ${local} : undefined)`;
        }
        return `${JSON.stringify(name)}: typeof ${name} === "function" ? ${name} : undefined`;
    });
    /* When __module_init itself fell back to interp there is no wasm export for
     * the loader to call, so its statements would never run. Invoke it right
     * after the interp bindings are installed (it is not also a wasm export). */
    const interpModuleInit = result.interpJs && interpNames.includes("__module_init")
        ? `if (globalThis.__qzc_interp.__module_init) globalThis.__qzc_interp.__module_init();\n`
        : "";
    const interpBoot = result.interpJs
        ? `globalThis.__qzc_interp = (function () {\n${result.interpJs}\nreturn {${entries.join(",")}};\n})();\n${interpModuleInit}`
        : "";
    const entryInfo = funcs.find(f => f.name === "main");
    const entryBoot = entryInfo && entryInfo.mode === "interp" && result.interpJs
        ? `globalThis.__qzc_interp.main();`
        : "";
    const meta = {
        format: "qzc.meta",
        version: 1,
        module: moduleName || path.basename(input).replace(/\.(ts|js)$/, ""),
        moduleVersion: moduleVersion || null,
        entry: entryInfo ? "main" : null,
        target: "wasm32-qzjs",
        contentHash: "",
        imports,
        strings: result.strings || [],
        fields: result.fields || [],
        classes: result.classMeta || [],
        funcs,
        lambdas: result.lamMeta || {},
        trampSlots: [...(result.trampSlots || new Map()).entries()],
        interpBoot,
        entryBoot,
        interpNames,
        interpBindings: result.modInterpBindings || [],
        arenaEnd: result.arenaEnd,
    };
    return {
        wasm: result.wasm,
        meta: JSON.stringify(meta),
        loader: loaderSource.replace("__QZC_WASM_NAME__", JSON.stringify(wasmName)),
    };
}

const QZC_CHUNK_BYTES = 3 * 256 * 1024;

function postChunks(fields) {
    for (const [field, bytes] of fields) {
        for (let offset = 0; offset < bytes.length; offset += QZC_CHUNK_BYTES) {
            const end = Math.min(offset + QZC_CHUNK_BYTES, bytes.length);
            postMessage({ type: "qzc-chunk", field, offset, total: bytes.length,
                          data: base64(bytes, offset, end) });
        }
    }
}

function postQzcResult(out) {
    const encoder = new TextEncoder();
    postChunks([
        ["wasm", out.wasm],
        ["meta", encoder.encode(out.meta)],
        ["loader", encoder.encode(out.loader)],
    ]);
    postMessage({ type: "qzc-complete" });
}

/* TS → JS (type erasure) for `qzc --bytecode`: single-file transpile, no module resolution
 * (import/export kept as-is, same convention as bench/bytecode-aot/ts-direct.mjs). */
function transpileTs(input) {
    const ts = require("typescript");
    const text = fs.readFileSync(input, "utf8");
    /* Bytecode mode is a single global script: imports have no resolver, exports no consumer.
     * Remove module syntax precisely by AST position, then hand it to tsc for type erasure. */
    const sf = ts.createSourceFile(input, text, ts.ScriptTarget.ES2020, true, ts.ScriptKind.TS);
    const cuts = [];
    for (const st of sf.statements) {
        if (ts.isImportDeclaration(st) && !(st.importClause && st.importClause.isTypeOnly))
            throw new Error("bytecode mode is a single global script: value import/re-export is not supported (type-only imports are erased; bundle first or use --wasm)");
        if (ts.isImportDeclaration(st) || ts.isImportEqualsDeclaration(st))
            { cuts.push([st.getStart(sf), st.end]); continue; }
        if (ts.isExportDeclaration(st) && st.moduleSpecifier)
            throw new Error("bytecode mode is a single global script: value import/re-export is not supported (type-only imports are erased; bundle first or use --wasm)");
        if (ts.isExportDeclaration(st)) { cuts.push([st.getStart(sf), st.end]); continue; }
        if (ts.isExportAssignment(st)) { cuts.push([st.getStart(sf), st.expression.getStart(sf)]); continue; }
        for (const m of st.modifiers || [])
            if (m.kind === ts.SyntaxKind.ExportKeyword || m.kind === ts.SyntaxKind.DefaultKeyword)
                cuts.push([m.getStart(sf), m.end]);
    }
    let cleaned = "", at = 0;
    for (const [a, b] of cuts.sort((x, y) => x[0] - y[0])) {
        if (a < at) continue;
        cleaned += text.slice(at, a);
        at = b;
    }
    cleaned += text.slice(at);
    return ts.transpileModule(cleaned, {
        fileName: input,
        compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.None },
    }).outputText;
}

function postTranspiled(js) {
    postChunks([["js", new TextEncoder().encode(js)]]);
    postMessage({ type: "qzc-complete" });
}

if (typeof globalThis.__qzcArgv !== "undefined") {
    setTimeout(async () => {
        const trace = !!(globalThis.__qzcTraceTiming || (globalThis.env && globalThis.env.QZC_TRACE_TIMING));
        const t0 = Date.now();
        try {
            const [input, wasmName, moduleName, moduleVersion] = globalThis.__qzcArgv;
            if (!input) throw new Error("qzc driver requires an input file");
            if (globalThis.__qzcTranspileOnly) {
                postTranspiled(transpileTs(input));
                return;
            }
            await require("./qzc_encoder_kernel.js").install();
            const t1 = Date.now();
            if (!wasmName) throw new Error("qzc driver requires a wasm output name");
            const out = buildQzc(input, wasmName, moduleName, moduleVersion);
            const t2 = Date.now();
            if (trace) console.error(`qzc timing: kernel=${t1 - t0}ms build=${t2 - t1}ms driver=${t2 - t0}ms`);
            postQzcResult(out);
        } catch (error) {
            postMessage({ type: "qzc-error", error: String(error && error.name || "Error") + ": " + String(error && error.message || error) + "\n" + String(error && error.stack || "") });
        }
    }, 0);
}

module.exports = { buildQzc, postQzcResult, transpileTs };
