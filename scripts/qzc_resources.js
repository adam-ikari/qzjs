#!/usr/bin/env node
"use strict";
const fs = require("fs");
const path = require("path");

const [driverPath, guestPath, outputPath, kernelWasmPath, kernelAotPath, driverBcPath] = process.argv.slice(2);
if (!driverPath || !guestPath || !outputPath) {
    console.error("usage: qzc_resources.js DRIVER GUEST OUTPUT.c [KERNEL_WASM KERNEL_AOT DRIVER_BC]");
    process.exit(2);
}
if ((kernelWasmPath ? 1 : 0) !== (kernelAotPath ? 1 : 0)) {
    console.error("qzc_resources.js: kernel wasm and AOT must be given together");
    process.exit(2);
}
if (driverBcPath && (!kernelWasmPath || !kernelAotPath)) {
    console.error("qzc_resources.js: DRIVER_BC requires KERNEL_WASM and KERNEL_AOT");
    process.exit(2);
}

function emit(name, file) {
    const bytes = fs.readFileSync(file);
    const lines = [];
    for (let i = 0; i < bytes.length; i += 24) {
        lines.push("    " + [...bytes.subarray(i, i + 24)].join(",") + ",");
    }
    return `const uint8_t ${name}[] = {\n${lines.join("\n")}\n};\nconst size_t ${name}_len = sizeof(${name});\n`;
}

fs.mkdirSync(path.dirname(path.resolve(outputPath)), { recursive: true });
fs.writeFileSync(outputPath,
    "#include <stddef.h>\n#include <stdint.h>\n" +
    emit("qzc_driver_js", driverPath) +
    emit("qzc_guest_wasm", guestPath) +
    (driverBcPath ? emit("qzc_driver_bc", driverBcPath) : "") +
    (kernelWasmPath
        ? emit("qzc_encoder_kernel_wasm", kernelWasmPath) + emit("qzc_encoder_kernel_aot", kernelAotPath)
        : ""));
