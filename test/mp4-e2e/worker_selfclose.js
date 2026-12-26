/* M-P4 fixture: worker closes voluntarily (should be silent, no onerror). */
postMessage('ready');
close();
