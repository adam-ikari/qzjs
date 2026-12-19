// The debuggee runtime for the e2e tests. Resolution order: QZJS_RUNTIME,
// build_dbg/qzjs (the dedicated debugger build), build/qzjs (the default build
// also has QZ_BUILD_DEBUGGER=ON). A missing runtime fails here with the list of
// candidates instead of timing out inside the first DAP request.
import { existsSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

const candidates = [
  process.env.QZJS_RUNTIME,
  fileURLToPath(new URL('../../../../build_dbg/qzjs', import.meta.url)),
  fileURLToPath(new URL('../../../../build/qzjs', import.meta.url)),
].filter(Boolean);

export const runtimeExecutable = candidates.find((path) => existsSync(path));

if (!runtimeExecutable) {
  throw new Error(`no qzjs runtime found; tried: ${candidates.join(', ')} (set QZJS_RUNTIME)`);
}
