/*
 * qzjs — wasm: executing WebAssembly in qzjs
 *
 * qzjs is positioned as a dual JS + Wasm engine. This example feeds a
 * hand-written minimal WASM module (exporting add(i32, i32) -> i32) to
 * WebAssembly.instantiate, then calls it.
 *
 * Run:
 *   ./build/qzjs examples/wasm/wasm.js
 * or (REPL equivalent):
 *   ./build/qzjs -e 'WebAssembly'           # should print a function
 */
(async () => {
const bytes = new Uint8Array([
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, // \0asm  version 1
  0x01, 0x07, 0x01, 0x60, 0x02, 0x7f, 0x7f, 0x01, 0x7f, // type: (i32,i32)->i32
  0x03, 0x02, 0x01, 0x00,                             // func: 1, type 0
  0x07, 0x07, 0x01, 0x03, 0x61, 0x64, 0x64, 0x00, 0x00, // export "add" func 0
  0x0a, 0x09, 0x01, 0x07, 0x00, 0x20, 0x00, 0x20, 0x01,
  0x6a, 0x0b, // code: local.get 0, local.get 1, i32.add, end
]);

console.log('WebAssembly available:', typeof WebAssembly !== 'undefined');

const { instance } = await WebAssembly.instantiate(bytes);
console.log('wasm add(2, 3) =', instance.exports.add(2, 3));
console.log('wasm add(-1, 1) =', instance.exports.add(-1, 1));

// Dynamic instantiation (pulling a module from a server works the same way: fetch → arrayBuffer → instantiate)
const again = await WebAssembly.instantiate(bytes.buffer);
console.log('reinstantiate add(40, 2) =', again.instance.exports.add(40, 2));
})();
