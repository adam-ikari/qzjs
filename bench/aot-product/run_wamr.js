#!/usr/bin/env node
// bench/aot-product/run_wamr.js — 同负载多档：qzjs-interp / node-JS / bun /
// bun-compile / quickjs / tsc-wasm-interp / tsc-wasm-AOT / qzc-wasm-interp /
// qzc-wasm-AOT。
// WAMR 经 qzjs ext_wamr（fast-interp + AOT）。tsc 档是 emitter 产品 + libqzvm.wasm
// 经 wasm-merge 合并；qzc 档是 qzc 自己产出的 JS+wasm（已内嵌 qzc.meta）。
//
// 测量协议（brain aot-roadmap, 2026-11-25）：wasm JIT 与 AOT 必须分别测，每档都要同时
// 与 qzjs 纯解释、node、bun 比较。BUN 非空时追加 bun 与 bun --compile 两档；
// QJS 非空时追加 QuickJS 对照。wasm-JIT 档（node WebAssembly / V8 TurboFan）由
// run_inmod.mjs 单独提供，不混为一档。
// Usage: QZC=... QJS=... BUN=... node bench/aot-product/run_wamr.js [--json out.json]
const { readFileSync, writeFileSync, statSync, mkdirSync, rmSync, existsSync } = require('fs');
const { spawnSync } = require('child_process');
const { fileURLToPath } = require('url');

const ROOT = process.env.QZJS_ROOT || __dirname + '/../../';
const QZJS = process.env.QZJS || ROOT + 'build-master/qzjs';
const QZC = process.env.QZC || '';   // 空值时跳过 qzc 两档，保持旧调用兼容
const WAMRC = process.env.WAMRC || ROOT + 'deps/wamr/wamr-compiler/build/wamrc';
const MERGE_BIN = process.env.WASM_MERGE || '/home/gem/emsdk/upstream/bin/wasm-merge';
const QJS = process.env.QJS || '';   // 裸 QuickJS（deps/quickjs-ng 的 qjs）：隔离 qzjs 宿主开销
const BUN = process.env.BUN || '';   // Bun：同时跑源码与 bun build --compile 两档
const JSON_OUT = (() => {
  const i = process.argv.indexOf('--json');
  return i >= 0 ? process.argv[i + 1] : (process.env.AOT_JSON_OUT || '');
})();
const SRC = __dirname + '/workloads/aotp.ts';
// 生成物不进源码树：编译产物写到 build/aot-product/（QZ_OUT_DIR 可覆盖）。
const OUT_DIR = process.env.QZ_OUT_DIR || __dirname + '/../../build/aot-product';
mkdirSync(OUT_DIR, { recursive: true });
const PROD = OUT_DIR + '/aotp_inmod.wasm';
const LIB = process.env.LIBQZVM || ROOT + 'build-inmod/src/qzvm/libqzvm.wasm';
const MERGED = '/tmp/aotp_merged.wasm';
const AOT = '/tmp/aotp_merged.aot';

const LOADS = [
  ['computeWork', 200000, 'num'],
  ['jsonWork', 50000, 'tagged'],
  ['validationWork', 20000, 'tagged'],
  ['mixedWork', 200000, 'tagged'],
  ['hpackIntBatch', 200000, 'num'],
  ['varintBatch', 200000, 'num'],
  ['hashBatch', 200000, 'num'],
  ['policyGate', 20000, 'tagged'],
];

// 1. compile product + merge
const { compileTS } = require(ROOT + 'src/qzvm/aot/emitter.js');
// 不手工标注热点：interpSplit 的成本模型自动把分配型热循环移入 interp。
const tCompile = Date.now();
const info = compileTS(SRC, PROD, { inModuleLink: true, interpSplit: true });
const compileMs = Date.now() - tCompile;
const strings = info.strings || [];
// build mode map from funcMeta
const modes = {};
for (const f of (info.funcMeta || [])) modes[f.name] = f.mode;
console.error('strings:', strings.length, 'modes:', JSON.stringify(modes));

// merge
const mergeArgs = [MERGE_BIN, LIB, 'qz', PROD, 'prod', '--rename-export-conflicts', '-o', MERGED];
const tMerge = Date.now();
spawnSync(MERGE_BIN, [LIB, 'qz', PROD, 'prod', '--rename-export-conflicts', '-o', MERGED], { cwd: ROOT, stdio: 'pipe' });
const mergeMs = Date.now() - tMerge;
if (!statSync(MERGED).size) { console.error('merge failed'); process.exit(1); }
console.error('merged:', statSync(MERGED).size, 'bytes');

// 2. wamrc AOT
rmSync(AOT, { force: true });   // 上一次运行的 .aot 不能掩盖本次 wamrc 失败
const tAot = Date.now();
const wamrcR = spawnSync(WAMRC, ['-o', AOT, MERGED], { encoding: 'utf8', timeout: 120000, stdio: 'pipe' });
const aotMs = Date.now() - tAot;
if (wamrcR.status !== 0) {
  console.error('wamrc failed:', (wamrcR.stderr || '').slice(0, 200));
} else {
  console.error('aot:', statSync(AOT).size, 'bytes');
}
// 构建期维度：耗时 + 产物大小（与运行时 p50/p95 一起进 artifact）。
const buildSizes = {
  product_wasm: statSync(PROD).size,
  libqzvm_wasm: statSync(LIB).size,
  merged_wasm: statSync(MERGED).size,
  aot: existsSync(AOT) ? statSync(AOT).size : 0,
  interp_js: (info.interpJs || '').length,
};
console.error('SUMMARY build_ms:', JSON.stringify({ compile: compileMs, merge: mergeMs, wamrc: aotMs }));
console.error('SUMMARY sizes:', JSON.stringify(buildSizes));

// 用 fork+wait4 拿子进程峰值 RSS（spawnSync 拿不到 ru_maxrss），与 baseline_ci.mjs 同法。
function runPeak(cmd, args, cwd) {
  const py = `
import os, sys, json, time, tempfile
cmd = json.loads(sys.argv[1]); cwd = sys.argv[2]
out = tempfile.TemporaryFile(); err = tempfile.TemporaryFile()
t0 = time.time()
pid = os.fork()
if pid == 0:
    os.dup2(out.fileno(), 1); os.dup2(err.fileno(), 2)
    os.chdir(cwd)
    os.execvp(cmd[0], cmd)
_, st, ru = os.wait4(pid, 0)
out.seek(0); err.seek(0)
print(json.dumps({"rss_kib": ru.ru_maxrss, "wall_s": round(time.time()-t0, 4), "status": st,
                  "child_stdout": out.read().decode("utf-8", "replace"),
                  "child_stderr": err.read().decode("utf-8", "replace")}))
`;
  const r = spawnSync('python3', ['-c', py, JSON.stringify([cmd, ...args]), cwd], { encoding: 'utf8', timeout: 15 * 60 * 1000 });
  const line = (r.stdout || '').trim().split('\n').pop();
  let peak;
  try { peak = JSON.parse(line); } catch { throw new Error(`runPeak failed: ${(r.stderr || r.stdout || '').trim()}`); }
  if (peak.status !== 0) throw new Error(`process failed status=${peak.status}: ${(peak.child_stderr || '').slice(0, 2000)}`);
  return peak;
}

function attachPeak(parsed, peak) {
  for (const row of (Array.isArray(parsed) ? parsed : [parsed]))
    if (row && typeof row === 'object') { row.proc_rss_kib = peak.rss_kib; row.proc_wall_s = peak.wall_s; }
  return parsed;
}

// 3. generate WAMR harness
function genHarness(wasmPath, tag) {
  const isAot = wasmPath.endsWith('.aot');
  return `
var MEM;
var STRINGS = ${JSON.stringify(strings)};
var MODES = ${JSON.stringify(modes)};
var INTERP = (function(){ ${info.interpJs || ''}
  return { jsonWork: typeof jsonWork === "function" ? jsonWork : null };
})();
var TAG = ${JSON.stringify(tag)};
var LOADS = ${JSON.stringify(LOADS.map(([n, a]) => [n, a]))};
function setStrTab(L) {
  var names = STRINGS;
  var tbl = 4 + names.length * 8;
  var bb = names.reduce(function(a,n){return a+n.length;},0);
  var base = L.alloc(tbl + bb + 16);
  var dv = new DataView(MEM.buffer), cur = base + tbl;
  dv.setUint32(base, names.length, true);
  for (var i=0;i<names.length;i++) {
    dv.setUint32(base+4+i*8, cur, true);
    dv.setUint32(base+8+i*8, names[i].length, true);
    for (var j=0;j<names[i].length;j++) new Uint8Array(MEM.buffer,cur,names[i].length)[j]=names[i].charCodeAt(j);
    cur += names[i].length;
  }
  L.__set_strtab(base);
}
var box = function(x){var d=new DataView(new ArrayBuffer(8));d.setFloat64(0,x);return d.getBigInt64(0);};
var unbox = function(b){var d=new DataView(new ArrayBuffer(8));d.setBigInt64(0,BigInt.asIntN(64,b));return d.getFloat64(0);};
var nm = function(r){return(typeof r==='bigint')?unbox(r):r;};
var callFn = function(name, arg) {
  var mode = MODES[name];
  if (mode === 'interp') return INTERP[name](arg);   // jsonWork / validationWork 回退 interp（裸 JS 值）
  if (mode === 'tagged') return L[name](box(arg));
  return L[name](arg);
};
var L;
globalThis.qzjs.fs.readFileBinary(${JSON.stringify(wasmPath)}).then(function(bytes) {
  try {
    var mod = new WebAssembly.Module(bytes);
    var inst = new WebAssembly.Instance(mod, {
      wasi_snapshot_preview1: {
        clock_time_get:function(id,p,ptr){if(MEM){var d=new DataView(MEM.buffer);d.setUint32(ptr,0,true);d.setUint32(ptr+4,0,true);}return 0;},
        fd_close:function(){return 0;},
        fd_write:function(fd,iovs,n,nptr){if(MEM){var d=new DataView(MEM.buffer);d.setUint32(nptr,0,true);}return 0;},
        fd_seek:function(fd,off,wh,nptr){if(MEM){var d=new DataView(MEM.buffer);d.setUint32(nptr,0,true);d.setUint32(nptr+4,0,true);}return 0;},
        fd_fdstat_get:function(){return 0;}
      },
      qz_host: { drain:function(){return 0;}, fs_read:function(){return -1;} }
    });
    MEM = inst.exports.memory;
    L = inst.exports;
    var rt = L.qz_create(0, 0);
    if (!rt) { console.log("RESULT " + JSON.stringify({tag: TAG, error: "qz_create failed"})); return; }
    setStrTab(L);
    var out = [];
    for (var li=0; li<LOADS.length; li++) {
      var name = LOADS[li][0], arg = LOADS[li][1];
      var checkVal = null, err = null;
      try { checkVal = nm(callFn(name, arg)); } catch(e) { err = String(e && e.message || e); }
      if (err) { out.push({tag: TAG, load: name, N: arg, error: err.slice(0,60)}); continue; }
      var ts = [];
      for (var r=0; r<5; r++) { var t = performance.now(); callFn(name, arg); ts.push(performance.now()-t); }
      ts.sort(function(a,b){return a-b;});
      out.push({tag: TAG, load: name, N: arg, p50_ms: +ts[2].toFixed(3), p95_ms: +ts[4].toFixed(3), check: checkVal});
    }
    console.log("RESULT " + JSON.stringify(out));
  } catch(e) {
    console.log("RESULT " + JSON.stringify({tag: TAG, error: String(e && e.message || e).slice(0,80)}));
  }
}).catch(function(e){ console.log("RESULT " + JSON.stringify({tag: TAG, error: "READ:" + String(e).slice(0,60)})); });
`;
}

function runQzjs(jsCode, tag, cwd) {
  const f = '/tmp/aotp_' + tag + '.js';
  writeFileSync(f, jsCode);
  const peak = runPeak(QZJS, [f], cwd || ROOT);
  if ((peak.child_stderr || '').includes('qzc: using sibling AOT'))
    console.error('qzc: using sibling AOT');
  const m = (peak.child_stdout || '').match(/RESULT (\[.*\]|\{.*\})/);
  if (!m) { console.error(tag, 'no RESULT. stderr:', (peak.child_stderr||'').slice(0,200)); return []; }
  return attachPeak(JSON.parse(m[1]), peak);
}

// node-JS 对照档：同一份 interpSrc（等价 JS）直接跑在 node/V8 上。
function runNode(jsCode, tag) {
  const f = '/tmp/aotp_' + tag + '.js';
  writeFileSync(f, jsCode);
  const peak = runPeak(process.execPath, [f], ROOT);
  const m = (peak.child_stdout || '').match(/RESULT (\[.*\]|\{.*\})/);
  if (!m) { console.error(tag, 'no RESULT. stderr:', (peak.child_stderr||'').slice(0,200)); return []; }
  return attachPeak(JSON.parse(m[1]), peak);
}

// Bun 对照：同一份 interpSrc 跑源码（bun）或 bun build --compile 单文件（bun-compile）。
function runBunEngine(jsCode, tag, compile) {
  const f = '/tmp/aotp_' + tag + '.js';
  writeFileSync(f, jsCode);
  let bin = BUN, args = [f];
  if (compile) {
    const out = '/tmp/aotp_bun_compiled';
    rmSync(out, { force: true });
    const b = spawnSync(BUN, ['build', f, '--compile', '--outfile', out], {
      encoding: 'utf8', timeout: 600000, cwd: ROOT,
    });
    if (b.status !== 0 || !existsSync(out)) {
      console.error(tag, 'bun build failed:', (b.stderr || b.stdout || '').slice(-300));
      return [];
    }
    bin = out; args = [];
  }
  const peak = runPeak(bin, args, ROOT);
  const m = (peak.child_stdout || '').match(/RESULT (\[.*\]|\{.*\})/);
  if (!m) { console.error(tag, 'no RESULT. stderr:', (peak.child_stderr || '').slice(0, 200)); return []; }
  return attachPeak(JSON.parse(m[1]), peak).map(row => ({ ...row, tag }));
}

// 裸 QuickJS 对照：同一份 interpSrc 直接跑在 qjs 上，不经过 qzjs 宿主。
// qjs 没有 performance 全局，补一个 Date.now 垫片（精度毫秒，够对照用）。
function runQjsEngine(jsCode, tag) {
  const f = '/tmp/aotp_' + tag + '.js';
  writeFileSync(f, 'var performance = globalThis.performance || { now: function () { return Date.now(); } };\n' + jsCode);
  const peak = runPeak(QJS, [f], ROOT);
  const m = (peak.child_stdout || '').match(/RESULT (\[.*\]|\{.*\})/);
  if (!m) { console.error(tag, 'no RESULT. stderr:', (peak.child_stderr||'').slice(0,200)); return []; }
  return attachPeak(JSON.parse(m[1]), peak);
}

// qzc 档：同一份负载追加 main() 计时驱动，由 qzc 编成 JS+wasm；AOT 档只把 loader
// 的 WebAssembly.instantiate 补上第三参数，业务 wasm 字节与 interp 档完全相同。
// guest 内无 performance.now（qzvm 不注入 polyfill），故用 Date.now 毫秒计时。
function qzcBenchSource() {
  // emitter 不支持把函数值赋给局部变量（fn = computeWork 静默得 0 句柄），
  // 所以按 workload 名展开成直接调用分支；语义与 JS 档完全一致。
  const branches = LOADS.map(([name], i) => `    ${i ? 'else if' : 'if'} (name === "${name}") {
      var t0 = Date.now();
      check = ${name}(arg);
      var unit = Date.now() - t0;
      var reps = 1;
      if (unit <= 0) reps = 100;
      else if (unit < 5) reps = (5 / unit) | 0;
      if (reps > 100) reps = 100;
      if (reps < 1) reps = 1;
      for (var r = 0; r < 5; r++) {
        var start = Date.now();
        for (var k = 0; k < reps; k++) ${name}(arg);
        ts.push((Date.now() - start) / reps);
      }
    }`).join('\n');
  return readFileSync(SRC, 'utf8') + `
export function main(): void {
  var loads = ${JSON.stringify(LOADS.map(([n, a]) => [n, a]))};
  var out = [];
  for (var li = 0; li < loads.length; li++) {
    var name = loads[li][0];
    var arg = loads[li][1];
    var check = 0;
    var ts = [];
${branches}
    ts.sort(function (a, b) { return a - b; });
    out.push({ tag: "qzc", load: name, N: arg, p50_ms: ts[2], p95_ms: ts[4], check: check });
  }
  console.log("RESULT " + JSON.stringify(out));
}
`;
}

function runQzcTiers() {
  const out = { interp: [], aot: [] };
  if (!QZC) return out;
  const dir = '/tmp/aotp_qzc';
  mkdirSync(dir, { recursive: true });
  const src = dir + '/main.ts';
  const prefix = dir + '/main';
  writeFileSync(src, qzcBenchSource());
  const compiled = spawnSync(QZC, [src, '-o', prefix], { encoding: 'utf8', timeout: 600000 });
  if (compiled.status !== 0 || !statSync(prefix + '.wasm', { throwIfNoEntry: false })) {
    console.error('qzc compile failed:', (compiled.stderr || compiled.stdout || '').slice(-500));
    return { interp: [{ tag: 'qzc-interp', error: 'qzc compile failed' }], aot: [{ tag: 'qzc-AOT', error: 'qzc compile failed' }] };
  }
  rmSync(prefix + '.aot', { force: true });   // 防止上一轮 .aot 让 interp 档偷偷走原生码
  out.interp = runQzjs(readFileSync(prefix + '.js', 'utf8'), 'qzc-interp', dir)
    .map(row => ({ ...row, tag: 'qzc-interp' }));

  const aotPath = prefix + '.aot';
  const wamrcR = spawnSync(WAMRC, ['-o', aotPath, prefix + '.wasm'], { encoding: 'utf8', timeout: 600000 });
  if (wamrcR.status !== 0 || !statSync(aotPath, { throwIfNoEntry: false })) {
    console.error('qzc wamrc failed:', (wamrcR.stderr || wamrcR.stdout || '').slice(-300));
    out.aot = [{ tag: 'qzc-AOT', error: 'wamrc failed — no .aot' }];
    return out;
  }
  // qzc loader 会自动消费同目录 sibling .aot；基准不再 patch loader。
  out.aot = runQzjs(readFileSync(prefix + '.js', 'utf8'), 'qzc-AOT', dir)
    .map(row => ({ ...row, tag: 'qzc-AOT' }));
  return out;
}

// 4. qzjs interp baseline
function interpSrc(loads) {
  return `
function jsonWork(n){ const src='{"id":7,"name":"alice","tags":["a","b","c"],"vals":[1,2,3,4]}'; let t=0;
  for(let i=0;i<n;i++){ const o=JSON.parse(src); const m={id:o.id+i,name:o.name,total:o.vals[0]+o.vals[1]+o.vals[2]+o.vals[3]}; t=t+m.id+m.total+m.name.length; } return t; }
function computeWork(n){ let s=0; for(let i=0;i<n;i++){ const a=i%1000; const v=a*a; s=(s+v-((v/7)|0)+((i*3)%13))%1000003; } return s; }
function validate(v){ if(v===null||typeof v!=="object") return -1; let e=0;
  if(typeof v.name!=="string") e=e+1; else if(v.name.length<2) e=e+1;
  if(typeof v.age!=="number") e=e+1; else if(v.age<0) e=e+1;
  if(typeof v.email!=="string") e=e+1; else if(v.email.indexOf("@")<0) e=e+1; return e; }
function mixedWork(n){ const cfg={mul:3}; const base=cfg.mul; let s=0; for(let i=0;i<n;i++){ const a=i%1000; const v=a*a; s=(s+v-((v/7)|0)+((i*3)%13))%1000003; } return s+(base>0?0:1); }
function validationWork(n){ const good={name:"Alice",age:30,email:"a@b.com"}; const bad={name:"",age:200,email:"nope"}; let t=0;
  for(let i=0;i<n;i++){ if((i%2)===0) t=t+validate(good); else t=t+validate(bad); } return t; }

function hpackIntBatch(n){ let t=0; for(let i=0;i<n;i++){ let v=(i*7919)>>>0; let len=1; while(v>0x7f){ v=v>>>7; len=len+1; } t=t+len; } return t; }
function varintBatch(n){ let t=0; for(let i=0;i<n;i++){ let v=(i*104729)%2147483647; let len=1; while(v>0x7f){ v=v>>>7; len=len+1; } t=t+len; } return t; }
function hashBatch(n){ let h=2166136261%16777216; for(let i=0;i<n;i++){ h=(h^(i*7919))%16777216; h=(h*33)%16777216; } return h; }
function policyScore(c){ let s=0; if(c.retry<0)s=s+1; if(c.timeout>5000)s=s+1; if(c.name.length<3)s=s+1; return s; }
function policyGate(n){ const strict={retry:3,timeout:1000,name:"strict-mode"},loose={retry:-1,timeout:9000,name:"x"}; let t=0; for(let i=0;i<n;i++){ if((i%2)===0)t=t+policyScore(strict); else t=t+policyScore(loose); } return t; }
const L = ${JSON.stringify(loads.map(([n,a])=>[n,a]))};
const FN = { computeWork, jsonWork, validationWork, mixedWork, hpackIntBatch, varintBatch, hashBatch, policyGate };
const out = [];
for (const [name, arg] of L) { if (!FN[name]) { out.push({ load: name, skip: true }); continue; } FN[name](arg);
  const ts=[]; for(let r=0;r<5;r++){ const t=performance.now(); FN[name](arg); ts.push(performance.now()-t); }
  ts.sort((a,b)=>a-b); out.push({tag:"qzjs-interp", load: name, N: arg, p50_ms:+ts[2].toFixed(3), p95_ms:+ts[4].toFixed(3)}); }
console.log("RESULT " + JSON.stringify(out));
`;
}

// Run all six tiers (QZC 为空时退化为原四档)
console.error('\n=== running qzjs interp ===');
const interpRes = runQzjs(interpSrc(LOADS), 'interp');

console.error('=== running node-JS (V8 JS reference) ===');
const nodeRes = runNode(interpSrc(LOADS), 'node-js');

console.error('=== running bun / bun --compile (JSC reference) ===');
const bunRes = BUN ? runBunEngine(interpSrc(LOADS), 'bun', false) : [];
const bunCompileRes = BUN ? runBunEngine(interpSrc(LOADS), 'bun-compile', true) : [];

console.error('=== running quickjs (reference interpreter) ===');
const quickjsRes = QJS ? runQjsEngine(interpSrc(LOADS), 'quickjs') : [];

console.error('=== running tsc-wasm interp (WAMR fast-interp) ===');
const tscInterpRes = runQzjs(genHarness(MERGED, 'tsc-wasm-interp'), 'tsc-wasm-interp');

console.error('=== running tsc-wasm AOT (wamrc) ===');
let tscAotRes = [];
if (existsSync(AOT) && statSync(AOT).size) {
  tscAotRes = runQzjs(genHarness(AOT, 'tsc-wasm-AOT'), 'tsc-wasm-AOT');
} else {
  tscAotRes = [{tag:'tsc-wasm-AOT', error:'wamrc failed — no .aot'}];
}

console.error('=== running qzc-wasm interp / AOT ===');
const qzcTiers = runQzcTiers();

// 5. build table
const tiers = [
  { tag: 'qzjs-interp', data: interpRes },
  { tag: 'node-JS', data: nodeRes },
  ...(BUN ? [{ tag: 'bun', data: bunRes }, { tag: 'bun-compile', data: bunCompileRes }] : []),
  ...(QJS ? [{ tag: 'quickjs', data: quickjsRes }] : []),
  { tag: 'tsc-wasm-interp', data: tscInterpRes },
  { tag: 'tsc-wasm-AOT', data: tscAotRes },
  { tag: 'qzc-wasm-interp', data: qzcTiers.interp },
  { tag: 'qzc-wasm-AOT', data: qzcTiers.aot },
];
const loads = LOADS.map(([n]) => n);
console.log(`\n=== 8 负载 × ${tiers.length} 档 (${tiers.map(t => t.tag).join(' / ')}) ===`);
const rows = [];
for (const load of loads) {
  for (const tier of tiers) {
    // A failed tier may return a single RESULT object instead of an array.
    const data = Array.isArray(tier.data) ? tier.data : [tier.data];
    const d = data.find(x => x.load === load) || { error: 'no data' };
    const N = LOADS.find(([n]) => n === load)[1];
    rows.push({
      load, tier: tier.tag, N,
      p50_ms: d.p50_ms ?? '-',
      p95_ms: d.p95_ms ?? '-',
      rss_MiB: d.proc_rss_kib ? +(d.proc_rss_kib / 1024).toFixed(1) : '-',
      wall_s: d.proc_wall_s ?? '-',
      check: d.check ?? d.error?.slice(0,30) ?? '-',
    });
  }
}
console.table(rows);

// ratios (相对 qzjs-interp p50；>1 = 该档更快)
console.log('\n=== 比值 (qzjs-interp p50 / 该档 p50, >1 = 该档快) ===');
for (const load of loads) {
  const find = (tag) => {
    const tier = tiers.find(t => t.tag === tag);
    return tier ? tier.data.find(x => x.load === load) : undefined;
  };
  const ip = interpRes.find(x => x.load === load)?.p50_ms;
  const np = nodeRes.find(x => x.load === load)?.p50_ms;
  const names = ['node-JS', ...(BUN ? ['bun', 'bun-compile'] : []), ...(QJS ? ['quickjs'] : []), 'tsc-wasm-interp', 'tsc-wasm-AOT', 'qzc-wasm-interp', 'qzc-wasm-AOT'];
  const parts = names.map(name => {
    const v = find(name)?.p50_ms;
    return `${name} ${ip&&v?(ip/v).toFixed(2):'—'}×`;
  });
  console.log(`${load}: ${parts.join('  ')}`);
  console.log(`  (相对 node-JS: ${names.filter(n => n !== 'node-JS' && n !== 'quickjs').map(name => {
    const v = find(name)?.p50_ms;
    return `${name} ${np&&v?(np/v).toFixed(2):'—'}×`;
  }).join('  ')})`);
  // 以 quickjs 为基准：quickjs p50 / 该档 p50，>1 = 该档比 quickjs 快（不要反乘）。
  const qp = quickjsRes.find(x => x.load === load)?.p50_ms;
  if (QJS) console.log(`  (相对 quickjs: ${['qzjs-interp', ...names.filter(n => n !== 'quickjs')].map(name => {
    const v = name === 'qzjs-interp' ? ip : find(name)?.p50_ms;
    return `${name} ${qp&&v?(qp/v).toFixed(2):'—'}×`;
  }).join('  ')})`);
}

if (JSON_OUT) {
  const ratios = {};
  for (const load of loads) {
    const ip = interpRes.find(x => x.load === load)?.p50_ms;
    ratios[load] = {};
    for (const tier of tiers) {
      if (tier.tag === 'qzjs-interp') continue;
      const row = tier.data.find(x => x.load === load);
      ratios[load][tier.tag] = ip && row?.p50_ms ? +(ip / row.p50_ms).toFixed(3) : null;
    }
  }
  const summary = {
    aot_cross_runtime: true,
    run: {
      date: new Date().toISOString(),
      node: process.version,
      qzjs: QZJS, qzc: QZC, wamrc: WAMRC, qjs: QJS, bun: BUN,
      commit: spawnSync('git', ['rev-parse', 'HEAD'], { encoding: 'utf8' }).stdout.trim(),
    },
    build: { compile_ms: compileMs, merge_ms: mergeMs, wamrc_ms: aotMs, sizes: buildSizes },
    loads: LOADS.map(([name, N, mode]) => ({ name, N, mode })),
    rows,
    ratios_vs_qzjs_interp: ratios,
  };
  writeFileSync(JSON_OUT, JSON.stringify(summary, null, 2) + '\n');
  console.error('wrote', JSON_OUT);
}
