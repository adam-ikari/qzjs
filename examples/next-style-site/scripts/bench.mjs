// 并发压测：node scripts/bench.mjs <url> [总请求数] [并发]
const url = process.argv[2];
const total = Number(process.argv[3] || 500);
const conc = Number(process.argv[4] || 8);
let started = 0, done = 0;
const t0 = performance.now();
async function worker() {
    while (started < total) {
        started++;
        const r = await fetch(url);
        await r.text();
        done++;
    }
}
await Promise.all(Array.from({ length: conc }, worker));
const secs = (performance.now() - t0) / 1000;
console.log(`${url}  ${done} req in ${secs.toFixed(2)}s  ${(done / secs).toFixed(1)} req/s`);
