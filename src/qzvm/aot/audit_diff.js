// Differential audit (oracle = real JS): same TS source → (a) tsc strips types then new Function runs JS;
// (b) AOT-compile to wasm and run, comparing case by case. Each case is compiled **independently**
// (a bad construct only affects itself, not masking the others).
// Usage: node src/qzvm/aot/audit_diff.js [corpus file] (default audit_corpus.js).
// Criterion: silent wrong value > loud error -- both sides throwing counts as "consistent" (both unimplemented/erroring).
const E = require("/home/gem/project/qzjs/src/qzvm/aot/emitter.js");
const { makeQzvm } = require("/home/gem/project/qzjs/src/qzvm/aot/qzvm.js");
const ts = require("typescript");
const fs = require("fs");
const path = require("path");
const os = require("os");

const corpus = require(process.argv[2] ? require("path").resolve(process.argv[2]) : require("path").join(__dirname, "../../../test/aot-corpus/audit_corpus.js"));

function jsFn(src, fn) {
  const out = ts.transpileModule(src, { compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.CommonJS } }).outputText;
  const exp = {};
  new Function("exports", out.replace(/^\s*(exports\.\w+ = void 0;)/gm, "$1"))(exp);
  return exp[fn];
}

(async () => {
  const rows = [];
  for (const c of corpus) {
    const file = path.join(os.tmpdir(), "qz_aot_case.ts"), wasm = path.join(os.tmpdir(), "qz_aot_case.wasm");
    let got, aotErr = null, exp, jsErr = null;
    try {
      fs.writeFileSync(file, c.ts + "\n");
      const r = E.compileTS(file, wasm, {});
      const qz = makeQzvm(r.strings, { fields: r.fields });
      const { instance } = await WebAssembly.instantiate(fs.readFileSync(wasm), { qz });
      if (instance.exports.memory) qz.bindMem(instance.exports.memory);
      if (instance.exports.__bump) qz.bindBump(instance.exports.__bump);
      qz.bindClosures(instance.exports, r.lamMeta);
      // interp functions as value channel: must be injected before bindClasses (which triggers __module_init)--
      // inside __module_init, `const g = af` calls qz.interp_fn_value to get the interpJs copy handle.
      if (r.interpJs) {
        const iNames = [...(r.funcMeta || []).filter(f => f.mode === "interp").map(f => f.name), ...(r.modInterpBindings || [])];
        if (iNames.length) {
          const imap = new Function(r.interpJs + "\nreturn { " + iNames.map(n => n + ": typeof " + n + ' === "function" ? ' + n + " : undefined").join(", ") + " };")();
          qz.bindInterp(imap);
        }
      }
      qz.bindClasses(instance.exports, r.classMeta);
      const m = (r.funcMeta || []).find(f => f.name === c.fn);
      if (m && m.mode === "interp") {
        // interp functions are not in wasm (async/generator suspend semantics run on the host JS copy):
        // evaluated through the same path as build.js glue; params/returns are bare JS values.
        const rec = new Function(r.interpJs + `\nreturn typeof ${c.fn} === "function" ? ${c.fn} : undefined;`)();
        if (typeof rec !== "function") throw new Error("interp function missing: " + c.fn);
        const res = rec(...(c.args || []));
        got = res && typeof res.then === "function" ? await res : res;
      } else {
        // wasm exports have fixed arity: the caller (glue/tests) must pad to the parameter count
        // (JS omitting args = undefined; num mode cannot represent undefined → pad NaN, matching
        // JS arithmetic after omitted args).
        const raw = (c.args || []).slice();
        const nPar = m ? m.params : raw.length;
        while (raw.length < nPar) raw.push(m && m.mode === "num" ? NaN : undefined);
        // num functions take f64 parameters: passing the tagged i64 bits (a BigInt)
        // throws "Cannot convert a BigInt value to a number" before the wasm runs.
        const args = m && m.mode === "num" ? raw.slice(0, nPar) : raw.slice(0, nPar).map(x => qz._fromJS(x));
        const res = instance.exports[c.fn](...args);
        if (qz.take_err) qz.take_err();          // host exit for cross-function throw (glue convention)
        got = m && m.mode === "num" ? res : qz._toJS(res);
      }
    } catch (e) { aotErr = "AOT:" + String(e.message).split("\n")[0].slice(0, 70); }
    try {
      const fn = jsFn(c.ts, c.fn);
      let res = fn(...(c.args || []));
      if (res && typeof res.then === "function") res = await res;   // async oracle: same await as AOT
      exp = res && typeof res === "object" ? JSON.parse(JSON.stringify(res)) : res;
    } catch (e) { jsErr = "JS:" + String(e.message).split("\n")[0].slice(0, 40); }
    const j = (v) => (typeof v === "number" ? (Number.isNaN(v) ? "NaN" : !isFinite(v) ? (v > 0 ? "Infinity" : "-Infinity") : (Object.is(v, -0) ? "-0" : String(v))) : JSON.stringify(v));
    /* Known-gap registry (corpus entry `unsupported: "reason"`): AOT must fail explicitly (loud)
     * to pass; silently returning a wrong value is still a failure (loud error acceptable,
     * silent wrong value not). */
    if (c.unsupported) {
      rows.push({ name: c.name || c.fn, ok: !!aotErr, got: aotErr || j(got), exp: "unsupported: " + c.unsupported });
      continue;
    }
    /* Unspecified-behavior registry (corpus entry `impldiff` + `want`): ES does not specify
     * sort results under a contradictory comparator (non-strict weak order), nor comparison call
     * counts. Both tiers are given a unique deterministic value by our own deterministic merge and
     * may differ from the oracle (V8) -- this pins **our own** value: changing the algorithm and
     * silently reordering gets caught here, whereas envdiff-style "different means pass" hides regressions. */
    if (c.impldiff) {
      rows.push({ name: c.name || c.fn, ok: !aotErr && j(got) === j(c.want),
                  got: aotErr || j(got), exp: "impldiff(pinned " + j(c.want) + "): " + c.impldiff });
      continue;
    }
    const same = (aotErr || jsErr)
      ? (!!aotErr === !!jsErr)
      : (typeof got === "number" && typeof exp === "number")
        ? Object.is(got, exp) || (Number.isNaN(got) && Number.isNaN(exp))
        : j(got) === j(exp);
    rows.push({ name: c.name || c.fn, ok: same, got: aotErr || j(got), exp: jsErr || j(exp) });
  }
  const bad = rows.filter(r => !r.ok);
  for (const r of bad) console.log(`DIFF ${r.name.padEnd(28)} wasm=${r.got}  js=${r.exp}`);
  console.log(`\n${rows.length - bad.length}/${rows.length} match, ${bad.length} diff`);
})();
