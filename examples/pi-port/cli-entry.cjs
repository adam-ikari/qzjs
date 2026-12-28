// pi CLI entry for qzjs (template: run.mjs substitutes __PI_ROOT__/__REPO__).
// The compat layer installs Node's globals first, then the installed pi CLI
// runs unchanged.
globalThis.module = { exports: {} };
globalThis.exports = globalThis.module.exports;
globalThis.__dirname = "__PI_ROOT__/@mariozechner/pi-coding-agent";
globalThis.__filename = globalThis.__dirname + "/dist/cli.js";

require("__REPO__/examples/pi-port/intl-shim.js");
require("__REPO__/examples/pi-port/web-shim.js");
require("__REPO__/examples/node-compat/index.ts");

// esbuild's IIFE output has no import.meta.resolve; pi's extension loader
// uses it to map package ids to files. The compat require can resolve them.
globalThis.__piResolve__ = function (specifier) {
    return "file://" + require.resolve(specifier);
};

// pi reads its arguments from process.argv like any Node CLI.
if (globalThis.process && globalThis.arguments) {
    globalThis.process.argv = ["node", "pi"].concat(globalThis.arguments);
}

require("__PI_ROOT__/@mariozechner/pi-coding-agent/dist/cli.js");
