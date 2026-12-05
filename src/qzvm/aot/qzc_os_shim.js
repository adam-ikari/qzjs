"use strict";
module.exports = {
    platform: () => "linux",
    release: () => "",
    type: () => "Linux",
    arch: () => "x64",
    EOL: "\n",
    cpus: () => [],
    totalmem: () => 0,
    freemem: () => 0,
    tmpdir: () => "/tmp",
    homedir: () => globalThis.__qzcCwd || "/",
};
