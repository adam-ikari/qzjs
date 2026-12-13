// esbuild --inject：给 Node 侧提供与 qzjs 相同的 serve(options, handler) 契约。
import http from "node:http";

globalThis.serve = function serve(opts, handler) {
    const server = http.createServer(async (nreq, nres) => {
        const chunks = [];
        for await (const c of nreq) chunks.push(c);
        const body = chunks.length ? Buffer.concat(chunks) : null;
        const u = nreq.url || "/";
        const i = u.indexOf("?");
        const req = {
            method: nreq.method || "GET",
            url: u,
            pathname: i < 0 ? u : u.slice(0, i),
            search: i < 0 ? "" : u.slice(i),
            headers: nreq.headers,
            body: null,
            text: async () => (body ? body.toString() : ""),
            arrayBuffer: async () => (body ? body.buffer : new ArrayBuffer(0)),
        };
        try {
            const r = await handler(req);
            let status = 200, headers = {}, out = "";
            if (typeof r === "string") out = r;
            else if (r) { status = r.status || 200; headers = r.headers || {}; out = r._body !== undefined ? r._body : ""; }
            nres.writeHead(status, headers);
            nres.end(String(out));
        } catch (e) {
            nres.writeHead(500);
            nres.end(String((e && e.message) || e));
        }
    });
    server.listen(opts.port || 8080);
    return { closed: false, close() { server.close(); } };
};
