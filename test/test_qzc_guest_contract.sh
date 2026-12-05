#!/usr/bin/env bash
set -euo pipefail
root=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
build=${1:-"$root/build-inmod"}

cmake --build "$build" --target qz_qzc
guest=""
for candidate in \
    "$build/qzc-guest-build/src/qzvm/libqzvm-qzjs.wasm" \
    "$build/src/qzvm/libqzvm-qzjs.wasm"; do
    if test -f "$candidate"; then guest=$candidate; break; fi
done
test -n "$guest"

node - "$guest" <<'NODE'
const assert = require('assert');
const fs = require('fs');
const path = process.argv[2];
const module = new WebAssembly.Module(fs.readFileSync(path));
const imports = WebAssembly.Module.imports(module);
for (const item of imports) {
    assert.strictEqual(item.module, 'qz_host', `${item.name} must not import WASI`);
}
const exports = new Set(WebAssembly.Module.exports(module).map(x => x.name));
for (const name of ['qz_create', 'qz_eval', 'qz_eval_bytecode', 'qz_tick', 'qz_destroy', 'interp_fn_value', '__set_strtab', '__set_fields', '__set_lamsynth', '__set_clsmeta']) {
    assert(exports.has(name), `missing export ${name}`);
}
for (const name of ['fs_read', 'drain', 'clock_time_get', 'fd_close', 'fd_write', 'fd_seek', 'fd_fdstat_get', 'fs_read_sync', 'post_message']) {
    assert(imports.some(x => x.module === 'qz_host' && x.name === name), `missing qz_host.${name}`);
}
console.log('PASS: qzc guest imports only qz_host and exports lifecycle/interp ABI');
NODE
