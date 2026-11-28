#!/usr/bin/env node
"use strict";
const fs = require("fs");
const path = require("path");

const [driverPath, guestPath, outputPath] = process.argv.slice(2);
if (!driverPath || !guestPath || !outputPath) {
    console.error("usage: qzc_resources.js DRIVER GUEST OUTPUT.c");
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
    emit("qzc_guest_wasm", guestPath));
