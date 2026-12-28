// Used by parent_stays_busy_while_worker_has_pending_async_work:
// start a short timer and postMessage so the parent observes the worker's busy bit before the timer fires.
postMessage('probe-started');
setTimeout(function () { postMessage('probe-timer-fired'); }, 40);
