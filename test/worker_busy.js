// Enters an unyielding loop after signalling the parent: terminate() must
// interrupt it so the worker thread can be joined.
setTimeout(function () { postMessage("looping"); for (;;) {} }, 0);
