// Large incompressible binary response: exercises the write/backpressure path
// of the compat ServerResponse and the raw TCP write in serve().
export async function GET() {
    const n = 1 << 20;
    const bytes = new Uint8Array(n);
    let x = 123456789;
    for (let i = 0; i < n; i++) {
        x = (Math.imul(x, 1103515245) + 12345) >>> 0;
        bytes[i] = x >>> 24;
    }
    return new Response(bytes, { headers: { "content-type": "application/octet-stream" } });
}
