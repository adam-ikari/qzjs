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

function buildQzc(input, wasmName, moduleName, moduleVersion) {
    const tableCap = Number(globalThis.__qzcTableCap) || 514;
    const result = compileTS(input, null, {
        inModuleLink: true,
        inModuleTableCap: tableCap,
        sys: compilerSys,
        cwd: globalThis.__qzcCwd || process.cwd(),
        compilerOptions: { noLib: true },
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
        try {
            await require("./qzc_encoder_kernel.js").install();
            const [input, wasmName, moduleName, moduleVersion] = globalThis.__qzcArgv;
            if (!input || !wasmName) throw new Error("qzc driver requires input and wasm output name");
            postQzcResult(buildQzc(input, wasmName, moduleName, moduleVersion));
        } catch (error) {
            postMessage({ type: "qzc-error", error: String(error && error.name || "Error") + ": " + String(error && error.message || error) + "\n" + String(error && error.stack || "") });
        }
    }, 0);
}

module.exports = { buildQzc, postQzcResult };
