// M6b prop_get e2e: drive libqzvm exports directly, verifying strId -> string table -> JS property read.
//   __set_strtab(base) writes the [count][ [off,len] x count ] table + byte blob
//   object_new() -> object handle; object_set(obj, strId, val); prop_get(obj, strId) reads back
// Proves: the emitter's i32 field-name id resolves to the real property name on the guest side via the shared-memory string table.
import { readFileSync } from 'node:fs';
import { WASI } from 'node:wasi';
function fail(m) { console.error('FAIL: ' + m); process.exit(1); }

const args = process.argv.slice(2);
const get = (k) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : null; };
const wasmPath = get('--libqzvm');
if (!wasmPath) fail('usage: --libqzvm <libqzvm.wasm>');

const wasi = new WASI({ version: 'preview1' });
const inst = new WebAssembly.Instance(
  new WebAssembly.Module(readFileSync(wasmPath)),
  { wasi_snapshot_preview1: wasi.wasiImport, qz_host: { fs_read: () => 0, drain: () => 0 } });
wasi.initialize(inst);
const vm = inst.exports;
const rt = vm.qz_create(0, 0);
if (!rt) fail('qz_create returned 0');
const mem = vm.memory;
const view = new DataView(mem.buffer);
const u8 = new Uint8Array(mem.buffer);

// -- write string table into malloc'd region --
// table: [count:i32][off:i32][len:i32] x count, off points at that name's [utf8] bytes (after the table)
const names = ['title', 'n'];
const tableBytes = 4 + names.length * 8;
const blobBytes = names.reduce((a, n) => a + Buffer.byteLength(n), 0);
const base = vm.alloc(tableBytes + blobBytes + 16);
if (!base) fail('alloc failed');
let blobCursor = base + tableBytes;
view.setUint32(base, names.length, true);
names.forEach((n, i) => {
  const b = Buffer.from(n, 'utf8');
  view.setUint32(base + 4 + i * 8, blobCursor, true);
  view.setUint32(base + 8 + i * 8, b.length, true);
  u8.set(b, blobCursor);
  blobCursor += b.length;
});
vm.__set_strtab(base);

// -- object read/write --
const obj = vm.object_new();
if (!obj) fail('object_new returned 0');

// value: string handle -- [len:i32]["hello"]
const soff = vm.alloc(16);
view.setUint32(soff, 5, true);
u8.set(Buffer.from('hello', 'utf8'), soff + 4);
const strHandle = (0x7FFAn << 48n) | BigInt(soff);

const TITLE = 0, N = 1;
vm.object_set(obj, TITLE, strHandle);

// hit: read back a string handle
const got = vm.prop_get(obj, TITLE);
const gtag = BigInt.asUintN(64, got) >> 48n;
const goff = Number(BigInt.asUintN(64, got) & 0xFFFFFFFFn);
const glen = view.getUint32(goff, true);
const gs = new TextDecoder().decode(u8.subarray(goff + 4, goff + 4 + glen));
console.log(`prop_get(obj,"title") tag=0x${gtag.toString(16)} = ${JSON.stringify(gs)} (expect "hello")`);
if (gtag !== 0x7FFAn) fail('prop_get result is not a string handle');
if (gs !== 'hello') fail('prop_get result mismatch (string table not in effect?)');

// unset property -> undefined fixed slot 0x7FF9|0 (emitter _emitUndefined convention)
const missBits = BigInt.asUintN(64, vm.prop_get(obj, N));
console.log(`prop_get(obj,"n") (unset) = 0x${missBits.toString(16)} (expect 0x7ff9000000000000)`);
if (missBits !== 0x7FF9000000000000n) fail('unset property should return the undefined fixed slot');


vm.qz_destroy(rt);
console.log('PASS: prop_get + strId string table e2e');
