// Repeatedly create garbage containing reference cycles (web streams have many internal cycles) to verify the CLI's threshold-GC
// safety net: the heap should stay bounded with the default config, and grow linearly with --gc-threshold=0 (pure deterministic GC).
// Usage: qzjs gc_cycles.js   (fixed 200k rounds, used by the RSS criterion in test_cli_gtest)
var N = 200000;
var inflight = 8;
var done = 0;
function round() {
  if (done >= N) { console.log("done", done); return; }
  done++;
  var rs = new ReadableStream({ start: function (c) { c.close(); } });
  rs.pipeTo(new WritableStream({ close: function () { round(); } }));
}
for (var i = 0; i < inflight; i++) round();
