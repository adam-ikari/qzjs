// 反复制造含引用环的垃圾（web streams 内部大量环），验证 CLI 的阈值 GC
// 安全网：默认配置下堆应有界；--gc-threshold=0（纯确定性 GC）下线性增长。
// 用法：qzjs gc_cycles.js   （固定 20 万轮，供 test_cli_gtest 的 RSS 判据用）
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
