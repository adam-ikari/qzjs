// M6b primitive-semantics e2e: shifts/pow/compare/type checks (guest_entry.c).
// Numbers travel as NaN-boxed bits (i64 bits == f64 bits), booleans are 0x7FFC|bit, strings are 0x7FFA|off.
import { readFileSync } from 'node:fs';
import { WASI } from 'node:wasi';

let failed = 0;
const fail = (m) => { console.error('FAIL: ' + m); failed++; };
const eqv = (label, got, want) => {
  const ok = Object.is(got, want);
  const show = (x) => (typeof x === 'bigint' ? `${x}n` : JSON.stringify(x));
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${label} = ${show(got)}${ok ? '' : ' want ' + show(want)}`);
  if (!ok) failed++;
};

const args = process.argv.slice(2);
const i = args.indexOf('--libqzvm');
if (i < 0) { console.error('usage: --libqzvm <libqzvm.wasm>'); process.exit(2); }

const wasi = new WASI({ version: 'preview1' });
const inst = new WebAssembly.Instance(
  new WebAssembly.Module(readFileSync(args[i + 1])),
  { wasi_snapshot_preview1: wasi.wasiImport, qz_host: { fs_read: () => 0, drain: () => 0 } });
wasi.initialize(inst);
const vm = inst.exports;
vm.qz_create(0, 0);

const view = () => new DataView(vm.memory.buffer);
// f64 -> i64 bits (NaN-box number encoding)
const box = (x) => { const dv = new DataView(new ArrayBuffer(8)); dv.setFloat64(0, x); return dv.getBigInt64(0); };
// i64 bits -> f64
const unbox = (b) => { const dv = new DataView(new ArrayBuffer(8)); dv.setBigInt64(0, BigInt.asIntN(64, b)); return dv.getFloat64(0); };
// boolean handle 0x7FFC|bit -> 0/1
const asBool = (b) => { const u = BigInt.asUintN(64, b); return (u >> 48n) === 0x7FFCn ? Number(u & 1n) : `tag=0x${(u >> 48n).toString(16)}`; };
// write a [len][utf8] string, return a 0x7FFA|off handle
const str = (s) => {
  const b = Buffer.from(s, 'utf8');
  const off = vm.alloc(b.length + 4);
  const dv = view();
  dv.setUint32(off, b.length, true);
  new Uint8Array(vm.memory.buffer, off + 4, b.length).set(b);
  return (0x7FFAn << 48n) | BigInt(off);
};

// -- shifts: JS semantics are 32-bit, shift amount masked by 31 --
eqv('shl(1,3)', unbox(vm.shl(box(1), box(3))), 8);
eqv('shl(-1,1)', unbox(vm.shl(box(-1), box(1))), -2);
eqv('shl(1,33) shift amount masked', unbox(vm.shl(box(1), box(33))), 2);
eqv('shr(-8,1) arithmetic right shift', unbox(vm.shr(box(-8), box(1))), -4);
eqv('ushr(-1,1) logical right shift', unbox(vm.ushr(box(-1), box(1))), 2147483647);

// -- pow / remainder --
eqv('pow(2,10)', unbox(vm.pow(box(2), box(10))), 1024);
eqv('pow(2,-1)', unbox(vm.pow(box(2), box(-1))), 0.5);
eqv('math_pow raw f64', vm.math_pow(2, 0.5).toFixed(6), Math.sqrt(2).toFixed(6));
eqv('math_rem(-7,3) fmod semantics', vm.math_rem(-7, 3), -1);

// -- ToNumber / type checks --
eqv('to_num("42")', unbox(vm.to_num(str('42'))), 42);
eqv('to_num("3.5")', unbox(vm.to_num(str('3.5'))), 3.5);
eqv('is_nullish(undefined)', vm.is_nullish(0x7ff9000000000000n), 1);
eqv('is_nullish(null)', vm.is_nullish(0x7ff9000000000001n), 1);
eqv('is_nullish(0)', vm.is_nullish(box(0)), 0);
eqv('is_undef(undefined)', vm.is_undef(0x7ff9000000000000n), 1);
eqv('is_undef(null)', vm.is_undef(0x7ff9000000000001n), 0);
eqv('typeof_host(number) not function', vm.typeof_host(box(5)), 0);
eqv('typeof_host(undefined)', vm.typeof_host(0x7ff9000000000000n), 0);

// -- comparison (== / !=) --
eqv('eq(1,1)', asBool(vm.eq(box(1), box(1))), 1);
eqv('eq(1,-1)', asBool(vm.eq(box(1), box(-1))), 0);
eqv('ne(1,2)', asBool(vm.ne(box(1), box(2))), 1);
eqv('eq("a","a") strings', asBool(vm.eq(str('a'), str('a'))), 1);
eqv('eq(NaN,NaN) NaN!=NaN', asBool(vm.eq(box(NaN), box(NaN))), 0);

// -- in operator --
const obj = vm.object_new();
eqv('in_op missing key', asBool(vm.in_op(str('x'), obj)), 0);
vm.object_set(obj, 0, box(1));          // (id is the offset; this only creates a property, the key name does not matter)
// non-object RHS: V8 throws TypeError. The primitive returns the throw marker (0x7FF9 tag)
// and parks the error for the artifact's _emitErrCheck -> qz.take_err (catchable).
const inBad = vm.in_op(str('x'), box(1));
eqv('in_op non-object receiver returns throw marker', BigInt.asUintN(64, inBad) >> 48n, 0x7ff9n);
eqv('in_op non-object receiver leaves a pending error', BigInt.asUintN(64, vm.take_err()) === 0n, false);


// -- string table (later strId-keyed primitives depend on it) --
{
  const names = ['a', 'z', 'a\u0000b\u0000c', 'toUpperCase'];
  const base = vm.alloc(256);
  const dv0 = view();
  dv0.setUint32(base, names.length, true);
  let c = base + 128;
  names.forEach((n, k) => {
    const b = Buffer.from(n, 'utf8');
    dv0.setUint32(base + 4 + k * 8, c, true);
    dv0.setUint32(base + 8 + k * 8, b.length, true);
    new Uint8Array(vm.memory.buffer, c, b.length).set(b);
    c += b.length;
  });
  vm.__set_strtab(base);
}
// decode a 0x7FFA|off string
const strOf = (h) => {
  const u = BigInt.asUintN(64, h);
  if ((u >> 48n) !== 0x7FFAn) return `tag=0x${(u >> 48n).toString(16)}`;
  const off = Number(u & 0xFFFFFFFFn);
  const dv = view();
  return new TextDecoder().decode(new Uint8Array(vm.memory.buffer, off + 4, dv.getUint32(off, true)));
};
// undefined check
const isUndef = (h) => BigInt.asUintN(64, h) === 0x7ff9000000000000n;

// -- property write/delete (strId keys) --
const o = vm.object_new();
vm.prop_set(o, 0, box(7));                    // o.a = 7
eqv('object_get after prop_set', unbox(vm.object_get(o, 0)), 7);
vm.prop_delete(o, 0);
eqv('after prop_delete', isUndef(vm.object_get(o, 0)), true);

// -- dynamic index (string-handle keys) --
vm.set_index(o, str('k'), box(9));
eqv('set_index/get_index', unbox(vm.get_index(o, str('k'))), 9);
eqv('get_index missing key', isUndef(vm.get_index(o, str('zz'))), true);
eqv('delete_index present', asBool(vm.delete_index(o, str('k'))), 1);

// -- length --
eqv('length_of("hello")', unbox(vm.length_of(str('hello'))), 5);

// -- obj_new / obj_merge --
{
  const d = vm.object_new(), s = vm.object_new();
  vm.prop_set(s, 0, box(5));
  vm.obj_merge(d, s);
  eqv('obj_merge copies own properties', unbox(vm.object_get(d, 0)), 5);
}

// -- arr_set_index / arr_set_len (object as receiver, checks index and length semantics) --
{
  const a = vm.object_new();
  vm.arr_set_index(a, box(0), box(10));
  vm.arr_set_index(a, box(5), box(50));
  eqv('arr_set_index write 0', unbox(vm.get_index(a, box(0))), 10);
  eqv('arr_set_index out-of-range write 5', unbox(vm.get_index(a, box(5))), 50);
  vm.arr_set_len(a, box(2));
  eqv('arr_set_len length after truncation', unbox(vm.length_of(a)), 2);
}

// -- key-order registration family --
{
  const k = vm.object_new();
  vm.field_order(k, str('x'));
  vm.order_note(k, 1);                        // strId 1 = "z"
  const keys = vm.get_index(k, str('__qz_keys'));
  eqv('field_order+order_note key count', unbox(vm.length_of(keys)), 2);
  eqv('  item 0', strOf(vm.get_index(keys, box(0))), 'x');
  eqv('  item 1 (order_note reads string table)', strOf(vm.get_index(keys, box(1))), 'z');
  vm.field_order_del(k, str('x'));
  eqv('key count after field_order_del', unbox(vm.length_of(vm.get_index(k, str('__qz_keys')))), 1);

  const lit = vm.object_new();
  vm.field_order_lit(lit, 2);                 // strId 2 = "a\0b\0c" -> 3 items
  const lk = vm.get_index(lit, str('__qz_keys'));
  eqv('field_order_lit split key count', unbox(vm.length_of(lk)), 3);
  eqv('  joined', [0, 1, 2].map((i) => strOf(vm.get_index(lk, box(i)))).join(','), 'a,b,c');

  const d2 = vm.object_new(), s2 = vm.object_new();
  vm.field_order(d2, str('d1'));
  vm.field_order(s2, str('s1'));
  vm.field_order(s2, str('s2'));
  vm.spread_order(d2, s2);
  const dk = vm.get_index(d2, str('__qz_keys'));
  eqv('spread_order appends key order', [0, 1, 2].map((i) => strOf(vm.get_index(dk, box(i)))).join(','), 'd1,s1,s2');
}

// key-order registration does not pollute normal property enumeration (the hidden array is non-enumerable)
{
  const src = Buffer.from('var t={}; t.keep=1; 0');
  const p = vm.alloc(src.length);
  new Uint8Array(vm.memory.buffer, p, src.length).set(src);
  eqv('libqzvm qz_eval normal', vm.qz_eval(vm.qz_create(0, 0), p, src.length), 0);
}

// -- closure environment chain --
{
  const root = Number(vm.env_new(-1));            // root layer (parent=-1)
  vm.env_def(root, 0, box(42));
  eqv('env_get same layer', unbox(vm.env_get(root, 0)), 42);
  const child = Number(vm.env_new(root));
  eqv('env_get walks up parent', unbox(vm.env_get(child, 0)), 42);
  vm.env_def(child, 1, box(7));
  eqv('env_get child-layer own name', unbox(vm.env_get(child, 1)), 7);
  vm.env_set(child, 0, box(99));                  // writes to the defining layer
  eqv('env_set hits defining layer', unbox(vm.env_get(root, 0)), 99);
  eqv('env_get missing name -> undefined', isUndef(vm.env_get(child, 5)), true);
}

// -- empty array / iteration protocol --
{
  const a = vm.empty_array();
  eqv('empty_array length', unbox(vm.length_of(a)), 0);
  vm.arr_set_index(a, box(0), box(10));
  vm.arr_set_index(a, box(1), box(20));
  const it = vm.iter_new(a);
  eqv('iter_pull first', Number(vm.iter_pull(it)), 0);
  eqv('iter_val first', unbox(vm.iter_val(it)), 10);
  eqv('iter_pull second', Number(vm.iter_pull(it)), 0);
  eqv('iter_val second', unbox(vm.iter_val(it)), 20);
  eqv('iter_pull third done', Number(vm.iter_pull(it)), 1);
  vm.iter_close(it);
  eqv('iter_array length', unbox(vm.length_of(vm.iter_array(a))), 2);
  const into = vm.empty_array();
  vm.spread_into(into, a);
  eqv('spread_into length', unbox(vm.length_of(into)), 2);
}

// -- string / regex / BigInt / Symbol --
{
  eqv('str_chars code point count', unbox(vm.length_of(vm.str_chars(str('a\u00e9\u{1f600}')))), 3);
  eqv('str_method toUpperCase (string table strId 3)', strOf(vm.str_method(str('abc'), 3, 0x7ff9000000000000n, 0x7ff9000000000000n)), 'ABC');
  eqv('regex produced a value (strId 1 = "z")', isUndef(vm.regex(1)), false);
  eqv('is_symbol_host(number)', vm.is_symbol_host(box(5)), 0);
  eqv('bigint_lit is a BigInt handle', (BigInt.asUintN(64, vm.bigint_lit(0)) >> 48n), 0x7ff8n);
}

// -- object_rest / obj_assign / tagged_strings / err_stack --
{
  const o = vm.object_new();
  vm.prop_set(o, 0, box(1));                      // "a"
  vm.prop_set(o, 1, box(2));                      // "z"
  const rest = vm.object_rest(o, 0, -1, -1, -1, -1, -1, -1, -1);   // exclude strId 0 = "a" (8-slot ABI, -1 = empty)
  eqv('object_rest excludes a', isUndef(vm.object_get(rest, 0)), true);
  eqv('object_rest keeps z', unbox(vm.object_get(rest, 1)), 2);

  const d = vm.object_new(), s1 = vm.object_new();
  vm.prop_set(s1, 0, box(77));
  vm.obj_assign(0, d, s1, 0x7ff9000000000000n, 0x7ff9000000000000n);
  eqv('obj_assign copies own properties', unbox(vm.object_get(d, 0)), 77);

  const cooked = vm.empty_array(); vm.arr_set_index(cooked, box(0), str('hi'));
  const raw = vm.empty_array(); vm.arr_set_index(raw, box(0), str('hi'));
  const ts = vm.tagged_strings(cooked, raw);
  eqv('tagged_strings length', unbox(vm.length_of(ts)), 1);
  eqv('tagged_strings has raw', isUndef(vm.get_index(ts, str('raw'))), false);

  eqv('err_stack plain object -> undefined', isUndef(vm.err_stack(vm.object_new())), true);
}

if (failed) { console.error(`FAIL: ${failed} items`); process.exit(1); }
console.log('PASS: primitives + props/arrays/key-order/env/iter semantics e2e');
