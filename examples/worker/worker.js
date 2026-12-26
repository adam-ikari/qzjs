// qzjs worker script: echoes received messages back to the parent thread unchanged.
onmessage = function (e) {
  postMessage(e.data);
};
