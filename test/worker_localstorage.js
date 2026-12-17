// Task: localStorage is mounted only in the parent runtime; it is not auto-mounted inside a worker (Web Storage
// conservative default -- a worker has no DOM, and each worker is its own JSRuntime).
// Report the type of localStorage in the worker context.
postMessage({ ls: String(typeof localStorage) });
