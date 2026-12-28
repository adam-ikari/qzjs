#!/usr/bin/env node
/* build.js -- AOT compilation pipeline (main entry of the JS toolchain).
 * Subcommands:
 *   build.js build <src.ts> [prefix]   # all-in-one: TS → wasm → wamrc AOT → glue.js
 *   build.js compile <src.ts> <prefix> # compile only: TS → <prefix>.wasm + .strings.json + .meta.json
 *   build.js glue <prefix>                            # glue only: generate <prefix>.glue.js (external form)
 *
 * Artifact form (split, no embedded base64, to avoid source bloat):
 *   <prefix>.glue.js  +  <prefix>.wasm + <prefix>.aot
 * At runtime glue.js reads the sibling .wasm/.aot asynchronously via globalThis.qzjs.fs.readFileBinary.
 * Run it directly with `qzjs <prefix>.glue.js`. __call(name, args) converts automatically per funcMeta:
 * num (bare f64) vs tagged (qz._fromJS/qz._toJS). wamrc is the only external compile backend (LLVM AOT,
 * cannot be ported to JS), invoked via child_process; its path can be overridden with the WAMRC env var.
 */
"use strict";
const { compileTS } = require("./emitter.js");
const fs = require("fs");
const path = require("path");
const { execSync } = require("child_process");
// wamrc lookup order: WAMRC env var > wamrc on PATH > the fixed path inside the old demo
function resolveWamrc() {
    if (process.env.WAMRC) return process.env.WAMRC;
    const onPath = (() => { try { return execSync("command -v wamrc", { encoding: "utf8" }).trim(); } catch { return ""; } })();
    if (onPath) return onPath;
    const legacy = "/home/gem/project/perry_wasm_demo/.deps/wamr/wamr-compiler/build/wamrc";
    if (fs.existsSync(legacy)) return legacy;
    return "wamrc";
}

// Intermediate artifacts go to the project's build/aot/ (consistent with the CMake build/); AOT_OUT_DIR overrides
function outDir() {
    return process.env.AOT_OUT_DIR || path.join(__dirname, "..", "..", "..", "build", "aot");
}

function extractMakeQzvm() {
    const src = fs.readFileSync(path.join(__dirname, "qzvm.js"), "utf8");
    const end = src.indexOf("\nmodule.exports");
    // Slice from "use strict"; to include the module-level constants makeQzvm depends on (TAG/buf)
    const start = src.indexOf('"use strict";');
    if (start < 0 || end < 0) throw new Error("qzvm.js: cannot find makeQzvm");
    return src.slice(start, end);
}

// --mem <MiB>: linear memory limit (default 40). Affects memory pages, the bump arena ceiling and the literal segment base.
function memOpt() {
    const i = process.argv.indexOf("--mem");
    const v = i >= 0 ? Number(process.argv[i + 1]) : 0;
    if (i >= 0 && !(v > 0)) { console.error("--mem requires a positive MiB value"); process.exit(2); }
    return v ? { memMiB: v } : {};
}

// Parse --main "fn(a, b); fn2(c)" → [{name, args}]
function parseMain(spec) {
    const calls = [];
    const re = /([A-Za-z_$][\w$]*)\(([^)]*)\)/g;
    let m;
    while ((m = re.exec(spec))) {
        const args = m[2].split(",").filter(s => s.trim() !== "").map(s => Number(s.trim()));
        calls.push({ name: m[1], args });
    }
    return calls;
}


// Disassemble .wasm into a readable .wat intermediate (for audit/debug; skipped if wasm2wat is missing).
// Note: this is the wasm text before wamrc AOT, not wamrc's AOT output.
function emitWat(prefix) {
    try {
        execSync(`wasm2wat --enable-all "${prefix}.wasm" -o "${prefix}.wat"`, { stdio: "pipe" });
        return true;
    } catch {
        return false;
    }
}

function genGlue(prefix, mainCalls, wasmOnly) {
    const strings = JSON.parse(fs.readFileSync(prefix + ".strings.json", "utf8"));
    const metaObj = JSON.parse(fs.readFileSync(prefix + ".meta.json", "utf8"));
    const meta = metaObj.funcs;
    const lams = metaObj.lams || {};
    const classes = metaObj.classes || [];
    // interp fallback: functions listed with funcMeta.mode === "interp" are not compiled to wasm;
    // they run the transpiled JS. modInterpBindings: module-level consts captured by suspended
    // closures -- the function stays in wasm and the closure value goes through interp_fn_value,
    // so the interpJs copy must expose these names for bindInterp injection.
    const modInterpBindings = metaObj.modInterpBindings || [];
    const interpNames = [...new Set([...meta.filter(m => m.mode === "interp").map(m => m.name), ...modInterpBindings])];
    const interpBindingNames = new Set(modInterpBindings);
    const interpEntries = interpNames.map(n => interpBindingNames.has(n)
        ? `${n}: typeof ${n} !== "undefined" ? ${n} : undefined`       // host-backed const may be an object/string
        : `${n}: typeof ${n} === "function" ? ${n} : undefined`);
    const interpFile = prefix + ".interp.js";
    const interpJs = (interpNames.length && fs.existsSync(interpFile)) ? fs.readFileSync(interpFile, "utf8") : "";
    const makeQzvm = extractMakeQzvm();
    const basename = path.basename(prefix);   // glue reads sibling external files (not embedded)
    // Main body: --main generates per-call lines; otherwise the __main hook (appended by the user)
    const mainBody = (mainCalls && mainCalls.length)
        ? mainCalls.map(c => `console.log("${c.name}(${c.args.join(",")}) =", __call("${c.name}", [${c.args.join(",")}]));`).join("\n")
        // __qz exposes to __main: GC/debug probes need qz.gc(exports, roots) and handle conversion.
        : `if (typeof globalThis.__main === "function") globalThis.__main(__call, __ex, qz);`;
    // wasmOnly (--no-aot): WAMR debug-interp rejects AOT instances outright, so debug runs must load
    // bytecode only.
    const note = wasmOnly ? `this file + ${basename}.wasm (wasm-only)` : `this file + ${basename}.wasm + ${basename}.aot`;
    const load = wasmOnly
        ? `__fs.readFileBinary("${basename}.wasm").then(bytes =>
  WebAssembly.instantiate(bytes, { qz }).then(({ instance }) => {`
        : `Promise.all([
  __fs.readFileBinary("${basename}.wasm"),
  __fs.readFileBinary("${basename}.aot"),
]).then(([bytes, aot]) =>
  WebAssembly.instantiate(bytes, { qz }, { aot }).then(({ instance }) => {`;
    let glue = `${makeQzvm}
// ── generated artifact: ${basename} (split form: ${note}, same directory) ──
const qz = makeQzvm(${JSON.stringify(strings)}, ${JSON.stringify({ ...(metaObj.arena ? { arenaEnd: metaObj.arena } : {}), ...(metaObj.fields && metaObj.fields.length ? { fields: metaObj.fields } : {}) })});
const __meta = ${JSON.stringify(meta)};
const __lams = ${JSON.stringify(lams)};
const __classes = ${JSON.stringify(classes)};
const __fs = globalThis.qzjs && globalThis.qzjs.fs;
// interp → wasm fragment call bridge: after function splitting, interp fragments call wasm fragments by name.
// __wasmExports is injected after instance creation; mode is looked up in __meta; num passes bare numbers, tagged goes through _fromJS/_toJS.
let __wasmExports = null;
const __wasmCall = (name, args) => {
  const f = __wasmExports && __wasmExports[name];
  if (typeof f !== "function") throw new Error("wasm fragment missing: " + name);
  const m = __meta.find(x => x.name === name);
  const mode = m ? m.mode : "num";
  const conv = mode === "num" ? args : args.map(a => qz._fromJS(a));
  qz.setInWasm(true);
  let r;
  try { r = f(...conv); } finally { qz.setInWasm(false); }
  qz.take_err();
  return mode === "num" ? r : qz._toJS(r);
};
// interp fallback functions: the transpiled JS (types removed) is evaluated in a closure and taken out by name.
// Semantically equivalent to the wasm path (same TS source), just running on the host interpreter instead of AOT machine code.
const __interp = (function () {
${interpJs}
return { ${interpEntries.join(", ")} };
})();
${load}
    const __ex = instance.exports;
    __wasmExports = __ex;   // so __wasmCall can call split-out wasm fragments from interp fragments
    if (__ex.memory) qz.bindMem(__ex.memory);   // all-interp artifacts have no memory (empty wasm module)
    if (__ex.__bump) qz.bindBump(__ex.__bump);
    qz.bindClosures(__ex, __lams);
    qz.bindInterp(__interp);        // before bindClasses: interp_fn_value in __module_init needs the table injected
    qz.bindClasses(__ex, __classes);
    // __call(name, args): convert automatically per funcMeta: num (bare) vs tagged (_fromJS/_toJS).
    // qz.gc throws while a wasm frame is live (local handles are not scannable; see inWasm in qzvm.js).
    const __call = (name, args) => {
      const m = __meta.find(f => f.name === name);
      if (!m) throw new Error("unknown export: " + name);
      // interp mode: the body runs on the host interpreter (transpiled JS); params/returns are bare JS values, no qz conversion.
      if (m.mode === "interp") {
        const fn = __interp[name];
        if (typeof fn !== "function") throw new Error("interp function missing: " + name);
        return fn(...args);
      }
      if (__ex.__bump_reset) __ex.__bump_reset();
      // wasm exports have fixed arity: omitted args are undefined in JS semantics (NaN in num mode,
      // matching "omitted then used in arithmetic"), so pad to the parameter count -- otherwise wasm
      // treats missing args as 0 and default params/typeof checks all go wrong (audit_diff has long
      // padded args by this convention).
      const nPar = m.params === undefined ? args.length : m.params;
      const raw = args.slice(0, nPar);
      while (raw.length < nPar) raw.push(m.mode === "num" ? NaN : undefined);
      const conv = m.mode === "num" ? raw : raw.map(a => qz._fromJS(a));
      qz.setInWasm(true);
      let r;
      try { r = __ex[name](...conv); } finally { qz.setInWasm(false); }
      // Host exit for cross-function throw: the callee writes the uncaught exception into __err and
      // returns normally. We must poll here once, otherwise the exception is silently swallowed and
      // the caller gets undefined (audit_diff already takes errors by this convention; glue once
      // missed it → two paths over the same artifact behaved differently).
      qz.take_err();
      // **No automatic GC**: arbitrary host-side i64 locals (including handles obtained in __main via
      // __ex.f() directly) cannot be enumerated, so automatic triggering would inevitably miss roots →
      // live objects overwritten (measured: a closure returned undefined after churn). Collection must be
      // explicit from the caller via qz.gc(__ex, roots), with roots covering every live handle.
      return m.async ? Promise.resolve(m.mode === "num" ? r : qz._toJS(r)) : (m.mode === "num" ? r : qz._toJS(r));
    };
    // ── main logic (--main) ──
    ${mainBody}
  })
).catch(e => { console.error("AOT load failed:", (e && e.message) || String(e)); });
`;
    fs.writeFileSync(prefix + ".glue.js", glue);
    console.log(`glue ok: ${prefix}.glue.js (${note}${wasmOnly ? "" : " read via fs.readFileBinary"})`);
}

const cmd = process.argv[2];
if (cmd === "build") {
    const src = process.argv[3];
    if (!src) { console.error("usage: build.js build <src.ts> [prefix]"); process.exit(2); }
    const nameArg = process.argv[4];
    const name = (nameArg && !nameArg.startsWith("--")) ? nameArg : path.basename(src).replace(/\.ts$/, "");
    const prefix = path.join(outDir(), name);
    const wamrc = resolveWamrc();
    fs.mkdirSync(outDir(), { recursive: true });
    // --interp <fn1,fn2>: these functions are not compiled to wasm and run on the host JS interpreter.
    const interpIdx = process.argv.indexOf("--interp");
    const interp = interpIdx >= 0 ? process.argv[interpIdx + 1].split(",").filter(Boolean) : [];
    const r = compileTS(src, prefix + ".wasm", { debug: process.argv.includes("--debug"), interp, ...memOpt() });
    fs.writeFileSync(prefix + ".strings.json", JSON.stringify(r.strings));
    fs.writeFileSync(prefix + ".meta.json", JSON.stringify({ funcs: r.funcMeta, lams: r.lamMeta || {}, classes: r.classMeta || [], arena: r.arenaEnd, fields: r.fields || [], modInterpBindings: r.modInterpBindings || [] }));
    if (r.interpJs) fs.writeFileSync(prefix + ".interp.js", r.interpJs);
    const nInterp = r.funcMeta.filter(m => m.mode === "interp").length;
    console.log(`compile ok: ${prefix}.wasm (${fs.statSync(prefix + ".wasm").size} B) strings=${r.strings.length} funcs=${r.funcMeta.length}${nInterp ? ` interp=${nInterp}` : ""}`);
    if (emitWat(prefix)) console.log(`  wat: ${prefix}.wat`);
    // --target <arch> [--target-abi <abi>]: cross-compile .aot for 32-bit devices (armv7/riscv32/i386 etc.)
    const tIdx = process.argv.indexOf("--target");
    const abiIdx = process.argv.indexOf("--target-abi");
    const targetFlag = tIdx >= 0 ? ` --target=${process.argv[tIdx + 1]}` : "";
    const abiFlag = abiIdx >= 0 ? ` --target-abi=${process.argv[abiIdx + 1]}` : "";
    execSync(`"${wamrc}"${targetFlag}${abiFlag} -o "${prefix}.aot" "${prefix}.wasm"`, { stdio: "inherit" });
    console.log(`✓ wamrc AOT${tIdx >= 0 ? " --target=" + process.argv[tIdx + 1] : ""}${abiIdx >= 0 ? " --target-abi=" + process.argv[abiIdx + 1] : ""}`);
    const mainIdx = process.argv.indexOf("--main");
    const mainCalls = mainIdx >= 0 ? parseMain(process.argv[mainIdx + 1]) : [];
    const wasmOnly = process.argv.includes("--no-aot");
    genGlue(prefix, mainCalls, wasmOnly);
    console.log(`== done: ${prefix}.glue.js (run: qzjs ${prefix}.glue.js)`);
} else if (cmd === "compile") {
    const src = process.argv[3];
    const nameArg = process.argv[4];
    const name = (nameArg && !nameArg.startsWith("--")) ? nameArg : path.basename(src).replace(/\.ts$/, "");
    const prefix = path.join(outDir(), name);
    fs.mkdirSync(outDir(), { recursive: true });
    const interpIdx2 = process.argv.indexOf("--interp");
    const interp2 = interpIdx2 >= 0 ? process.argv[interpIdx2 + 1].split(",").filter(Boolean) : [];
    const r = compileTS(src, prefix + ".wasm", { debug: process.argv.includes("--debug"), interp: interp2, ...memOpt() });
    fs.writeFileSync(prefix + ".strings.json", JSON.stringify(r.strings));
    fs.writeFileSync(prefix + ".meta.json", JSON.stringify({ funcs: r.funcMeta, lams: r.lamMeta || {}, classes: r.classMeta || [], arena: r.arenaEnd, fields: r.fields || [], modInterpBindings: r.modInterpBindings || [] }));
    if (r.interpJs) fs.writeFileSync(prefix + ".interp.js", r.interpJs);
    const nInterp2 = r.funcMeta.filter(m => m.mode === "interp").length;
    console.log(`compile ok: ${prefix}.wasm (${fs.statSync(prefix + ".wasm").size} B) strings=${r.strings.length} funcs=${r.funcMeta.length}${nInterp2 ? ` interp=${nInterp2}` : ""}`);
    if (emitWat(prefix)) console.log(`  wat: ${prefix}.wat`);
} else if (cmd === "glue") {
    const mainIdx = process.argv.indexOf("--main");
    const mainCalls = mainIdx >= 0 ? parseMain(process.argv[mainIdx + 1]) : [];
    const wasmOnly = process.argv.includes("--no-aot");
    genGlue(process.argv[3], mainCalls, wasmOnly);
} else {
    console.error("usage: build.js build|compile|glue ...");
    console.error("  build  <src.ts> [prefix] [--main \"fn(a);fn2(b)\"] [--target <arch> --target-abi <abi>] [--debug]");
    console.error("  compile <src.ts> [prefix] [--debug]   # produce .wasm/.wat/.strings.json/.meta.json (no wamrc)");
    console.error("  --mem <MiB>: linear memory limit (default 40; in-module form is decided by libqzvm --initial-memory)");
    console.error("  --debug: emit the name section (function names) + DWARF debug sections (.debug_*) for wat/wasm disassembly/lldb source debugging (does not affect execution)");
    console.error("  --no-aot: glue loads only .wasm (pure bytecode) -- WAMR debug-interp rejects AOT instances, so debug runs need this mode");
    console.error("  glue <prefix> [--main \"fn(a)\"] [--no-aot]");
    process.exit(2);
}
