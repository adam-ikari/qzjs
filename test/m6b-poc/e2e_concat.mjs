// M6b real e2e (node WASI host shim):
//   libqzvm.wasm (real guest VM with qz_host shim) -> qz_create builds realm
//   -> emitter artifact concat.ts compiled at test time, import "qz" links libqzvm exports (shared memory)
//   -> greet(string handle) via libqzvm string_concat/str_dup primitives -> "x!"
// Proves: emitter artifact + real libqzvm multi-module linking of string primitives works end to end.
// The artifact is compiled here (not checked in) so its trampoline slots start at the real host table
// capacity; a prebuilt product goes stale as soon as libqzvm gains table entries.
import { readFileSync, mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { WASI } from 'node:wasi';
function fail(m) { console.error('FAIL: ' + m); process.exit(1); }

const args = process.argv.slice(2);
const get = (k) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : null; };
const wasmPath = get('--libqzvm');
if (!wasmPath) fail('usage: --libqzvm <libqzvm.wasm>');

const wasi = new WASI({ version: 'preview1' });
const vmBytes = readFileSync(wasmPath);
const vmImports = { wasi_snapshot_preview1: wasi.wasiImport, qz_host: {
  fs_read: () => 0, drain: () => 0,
} };
const vmInst = new WebAssembly.Instance(new WebAssembly.Module(vmBytes), vmImports);
const vm = vmInst.exports;
wasi.initialize(vmInst);
const rt = vm.qz_create(0, 0);
if (!rt) fail('qz_create returned 0');
const mem = vm.memory;
const view = new DataView(mem.buffer);

// compile at test time so the trampoline base equals the host table's current length
const { compileTS } = await import('../../src/qzvm/aot/emitter.js');
const dir = mkdtempSync(join(tmpdir(), 'qzconcat-'));
const prodPath = join(dir, 'concat_inmod.wasm');
compileTS(new URL('./concat.ts', import.meta.url).pathname, prodPath,
  { needMathFloor: true, inModuleLink: true, inModuleTableCap: vm.__indirect_function_table.length });

// emitter artifact: import "qz" {memory, add, string_concat, str_dup, ...} all link to libqzvm exports
const qz = { memory: vm.memory, __indirect_function_table: vm.__indirect_function_table };
for (const k of Object.keys(vm)) if (typeof vm[k] === 'function') qz[k] = vm[k];
const prodBytes = readFileSync(prodPath);
const prodInst = new WebAssembly.Instance(new WebAssembly.Module(prodBytes), { qz });
const prod = prodInst.exports;

// write "x" to the bump arena start (STR_BUMP=128); the literal segment is at 16MiB, do not overwrite it
const off = 128;
view.setUint32(off, 1, true);
new Uint8Array(mem.buffer, off + 4, 1)[0] = 0x78;   // 'x'
const handle = (0x7FFAn << 48n) | BigInt(off);
const r = prod.greet(handle);
const roff = Number(BigInt.asUintN(64, r) & 0xFFFFFFFFn);
const rlen = view.getUint32(roff, true);
const s = new TextDecoder().decode(new Uint8Array(mem.buffer, roff + 4, rlen));
console.log(`greet("x") = ${JSON.stringify(s)} (expect "x!")`);
if (s !== 'x!') fail('greet result mismatch');
vm.qz_destroy(rt);
console.log('PASS: emitter product + real libqzvm string concat e2e');
