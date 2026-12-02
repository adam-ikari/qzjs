#!/usr/bin/env node
"use strict";
const fs = require("fs");
const path = require("path");

const root = path.resolve(__dirname, "..");
const aot = path.join(root, "src/qzvm/aot");
const esbuild = require(path.join(root, "src/polyfill/node_modules/esbuild"));
const outfile = path.resolve(process.argv[2] || path.join(root, "build/qzc-driver.js"));
fs.mkdirSync(path.dirname(outfile), { recursive: true });

const aliases = {
    fs: path.join(aot, "qzc_fs_shim.js"),
    path: path.join(aot, "qzc_path_shim.js"),
    os: path.join(aot, "qzc_os_shim.js"),
    buffer: path.join(aot, "qzc_buffer_shim.js"),
};

esbuild.build({
    entryPoints: [path.join(aot, "qzc_driver.js")],
    outfile,
    bundle: true,
    format: "iife",
    minify: true,
    platform: "browser",
    target: "es2020",
    nodePaths: [path.join(aot, "node_modules")],
    inject: [path.join(aot, "qzc_globals.js")],
    banner: { js: "const __filename = globalThis.__qzcFilename || 'qzc-driver.js'; const __dirname = globalThis.__qzcCwd || '/'; const process = globalThis.__qzcProcess || { env: {}, argv: [], versions: {}, platform: 'linux', cwd: () => globalThis.__qzcCwd || '/', stdout: { write: s => console.log(s), columns: 80, isTTY: false }, stderr: { write: s => console.error(s), columns: 80, isTTY: false }, nextTick: fn => setTimeout(fn, 0), hrtime: { bigint: () => BigInt(Date.now()) * 1000000n } };" },
    plugins: [{
        name: "qzjs-node-shims",
        setup(build) {
            build.onResolve({ filter: /^(fs|path|os|buffer)$/ }, args => ({ path: aliases[args.path] }));
        },
    }],
}).then(() => {
    console.log(outfile);
}).catch(error => {
    console.error(error);
    process.exit(1);
});
