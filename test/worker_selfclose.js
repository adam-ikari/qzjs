// worker_selfclose.js -- report one message, then call close() to terminate its own thread.
// Covers the worker self-close path (pal.workerClose -> qz_worker_terminate): after the parent side's
// w.onmessage receives 'before-close', the worker thread exits; the parent runtime is unaffected.
postMessage('before-close');
close();
