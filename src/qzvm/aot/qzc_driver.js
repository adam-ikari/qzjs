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

// JSON.parse/stringify 以前靠固定名单退 interp；现在由 emit/split.js 的成本模型
// 按 AST 边界操作密度决定切哪个循环体，不再按函数名/JSON 特判。
function buildQzc(input, wasmName, moduleName, moduleVersion) {
    const tableCap = Number(globalThis.__qzcTableCap) || 514;
    /* tsc 按扩展名选 ScriptKind：.js 走 JS 解析，顶层函数收集不到。对非 .ts 输入
     * 用一个同目录的虚拟 .ts 名读同一份源，让它按 TS 解析（JS 是 TS 的子集）。 */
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
        /* qzc 不消费 tsc 语义诊断；noCheck 去掉 zod 等大型输入的 bind/check 开销。
         * interp emit 复用 program1 的 checker，无需第二个 program。 */
        compilerOptions: { noLib: true, noCheck: true },
    });
    const funcs = result.funcMeta || [];
    if (!funcs.some(f => f.name === "main")) throw new Error("TS entry function 'main' was not emitted from " + input + "; exports: " + funcs.map(f => f.name).join(","));
    const interpNames = [...new Set([
        ...funcs.filter(f => f.mode === "interp").map(f => f.name),
        ...(result.modInterpBindings || []),
        ...(result.interpFragNames || []),
    ])];
    const imports = ["fs_read", "drain", "clock_time_get", "fd_close", "fd_write", "fd_seek", "fd_fdstat_get"]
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
    const interpBoot = result.interpJs
        ? `globalThis.__qzc_interp = (function () {\n${result.interpJs}\nreturn {${entries.join(",")}};\n})();`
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
        entry: "main",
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

/* TS → JS（擦除类型），供 `qzc --bytecode` 使用：单文件转译、不解析模块
 * （import/export 原样保留，与 bench/bytecode-aot/ts-direct.mjs 同口径）。 */
function transpileTs(input) {
    const ts = require("typescript");
    const text = fs.readFileSync(input, "utf8");
    /* 字节码模式是单个全局脚本：import 没有解析者，export 没有消费者。
     * 用 AST 位置精确删掉模块语法，再交给 tsc 擦类型。 */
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
