// Shared temp-dir lifecycle for the node-compat drivers.
//
// A run killed with SIGKILL cannot run its finally block, and SIGTERM/SIGINT
// only clean up when handled, so qz-compat-* directories pile up in /tmp.
// New directories carry the owning pid; a later run removes those whose
// process is gone (legacy pid-less names are removed once they are an hour
// old). Signals run the cleanup immediately.
import { mkdtempSync, readdirSync, rmSync, statSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";

let current = null;

function cleanStale(prefix) {
    const root = tmpdir();
    let names = [];
    try { names = readdirSync(root); } catch (e) { return; }
    for (const name of names) {
        if (!name.startsWith(prefix)) continue;
        const rest = name.slice(prefix.length);
        const m = /^(\d+)-/.exec(rest);
        const dir = join(root, name);
        if (m) {
            const pid = Number(m[1]);
            let alive = false;
            try { process.kill(pid, 0); alive = true; } catch (e) { alive = e.code === "EPERM"; }
            if (alive) continue;
        } else {
            let age = 0;
            try { age = Date.now() - statSync(dir).mtimeMs; } catch (e) { continue; }
            if (age < 3600000) continue;   // could be a concurrent legacy run
        }
        try { rmSync(dir, { recursive: true, force: true }); } catch (e) {}
    }
}

export function tempDir(prefix) {
    cleanStale(prefix);
    current = mkdtempSync(join(tmpdir(), prefix + process.pid + "-"));
    return current;
}

export function cleanTempDir() {
    if (!current) return;
    try { rmSync(current, { recursive: true, force: true }); } catch (e) {}
    current = null;
}

export function installCleanup() {
    process.on("SIGTERM", () => { cleanTempDir(); process.exit(143); });
    process.on("SIGINT", () => { cleanTempDir(); process.exit(130); });
}
