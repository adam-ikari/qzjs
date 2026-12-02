"use strict";
const path = require("path");
const fs = require("fs");
const { compileTS } = require("./emitter.js");
const loaderSource = require("./qzc_loader_source.js");
const ts = require("typescript");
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

// JSON.parse/stringify 产宿主对象：每次属性读写都要跨 qz.* 边界，wasm 化在该负载上
// 是负优化（CI 实测 jsonWork 的 wasm-AOT 仅 0.50× qzjs 解释）。与旧 AOT 工具链的
// --interp 名单对齐：本体留原生 JS 在 guest 里跑，调用方仍经 interp_fn_value 调它。
function hostJsonFunctions(input) {
    const source = compilerSys.readFile(input);
    const sf = ts.createSourceFile(input, source, ts.ScriptTarget.ES2020, true, ts.ScriptKind.TS);
    const names = new Set();
    const scan = (node, visit) => {
        if (ts.isCallExpression(node) && ts.isPropertyAccessExpression(node.expression)
            && ts.isIdentifier(node.expression.expression)
            && node.expression.expression.text === "JSON"
            && node.expression.name.text === "parse")
            visit();
        ts.forEachChild(node, child => scan(child, visit));
    };
    const visit = node => {
        if (ts.isFunctionDeclaration(node) && node.name && node.body) {
            let heavy = false;
            scan(node.body, () => { heavy = true; });
            if (heavy) names.add(node.name.text);
        }
        ts.forEachChild(node, visit);
    };
    visit(sf);
    return [...names];
}

function buildQzc(input, wasmName, moduleName, moduleVersion) {
    const tableCap = Number(globalThis.__qzcTableCap) || 514;
    const result = compileTS(input, null, {
        inModuleLink: true,
        inModuleTableCap: tableCap,
        interp: hostJsonFunctions(input),
        sys: compilerSys,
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
    ])];
    const imports = ["fs_read", "drain", "clock_time_get", "fd_close", "fd_write", "fd_seek", "fd_fdstat_get"]
        .map(name => ({ module: "qz_host", name, kind: "function" }));
    const meta = {
        format: "qzc.meta",
        version: 1,
        module: moduleName || path.basename(input).replace(/\.ts$/, ""),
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
        interpJs: result.interpJs || "",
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

function postQzcResult(out) {
    const encoder = new TextEncoder();
    const fields = [
        ["wasm", out.wasm],
        ["meta", encoder.encode(out.meta)],
        ["loader", encoder.encode(out.loader)],
    ];
    for (const [field, bytes] of fields) {
        for (let offset = 0; offset < bytes.length; offset += QZC_CHUNK_BYTES) {
            const end = Math.min(offset + QZC_CHUNK_BYTES, bytes.length);
            postMessage({ type: "qzc-chunk", field, offset, total: bytes.length,
                          data: base64(bytes, offset, end) });
        }
    }
    postMessage({ type: "qzc-complete" });
}

if (typeof globalThis.__qzcArgv !== "undefined") {
    setTimeout(async () => {
        const trace = !!(globalThis.__qzcTraceTiming || (globalThis.env && globalThis.env.QZC_TRACE_TIMING));
        const t0 = Date.now();
        try {
            await require("./qzc_encoder_kernel.js").install();
            const t1 = Date.now();
            const [input, wasmName, moduleName, moduleVersion] = globalThis.__qzcArgv;
            if (!input || !wasmName) throw new Error("qzc driver requires input and wasm output name");
            const out = buildQzc(input, wasmName, moduleName, moduleVersion);
            const t2 = Date.now();
            if (trace) console.error(`qzc timing: kernel=${t1 - t0}ms build=${t2 - t1}ms driver=${t2 - t0}ms`);
            postQzcResult(out);
        } catch (error) {
            postMessage({ type: "qzc-error", error: String(error && error.name || "Error") + ": " + String(error && error.message || error) + "\n" + String(error && error.stack || "") });
        }
    }, 0);
}

module.exports = { buildQzc, postQzcResult };
