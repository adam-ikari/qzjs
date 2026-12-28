/* M-P4 fixture: long-lived worker (for kill -9 crash injection). */
postMessage('ready');
setInterval(function () {}, 100);
