// Strict-mode worker fixture: attempt one fs read inside the worker runtime and
// report whether the strict gate let it through ('ok') or rejected it ('rej').
// The parent supplies the path. Used by test_strict_mode_gtest to prove the
// sandbox configuration survives the Worker boundary.
onmessage = function (e) {
  try {
    qzjs.fs.readFile(e.data).then(
      function () { postMessage('ok'); },
      function (err) { postMessage('rej:' + (err && err.name)); });
  } catch (err) {
    postMessage('throw:' + (err && err.name) + ':' + (err && err.message));
  }
};
