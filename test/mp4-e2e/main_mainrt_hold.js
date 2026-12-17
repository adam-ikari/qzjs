/* M-P4 fixture: long-lived main RT (for kill -9 of the main RT: the host should observe a message_cb error). */
var keep = setInterval(function () {}, 100);
var w = new Worker('file://__ROOT__/test/mp4-e2e/worker_keepalive.js');
w.onmessage = function () { console.log('WORKER-READY'); };
