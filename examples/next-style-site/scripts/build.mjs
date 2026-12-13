// 扫描 app/ 生成路由清单与入口（Next 的 build 也生成服务端入口），再打包/编译。
//   node scripts/build.mjs            # qzjs 直跑档（esbuild IIFE）
//   QZC=/path/to/qzc node scripts/build.mjs   # 同时产出 qzc 的 JS+wasm
import { readdirSync, readFileSync, statSync, writeFileSync, mkdirSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { execFileSync } from "node:child_process";

const root = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const repo = path.resolve(root, "../..");
const outDir = path.join(root, "build");
mkdirSync(outDir, { recursive: true });

const routes = [];
function walk(dir, urlPath) {
    for (const name of readdirSync(dir).sort()) {
        const p = path.join(dir, name);
        if (statSync(p).isDirectory()) walk(p, urlPath + "/" + name);
        else if (name === "page.ts") routes.push({ url: urlPath || "/", file: p, kind: "page" });
        else if (name === "route.ts") routes.push({ url: urlPath, file: p, kind: "route" });
    }
}
walk(path.join(root, "app"), "");

const rel = (f) => path.relative(outDir, f).replace(/\\/g, "/").replace(/\.ts$/, "");
// 生成入口只用具名/默认导入直调：模块与函数都不作为值传递（wasm 侧函数值目前不支持）。
const exported = (file, name) => new RegExp(`export\\s+(?:async\\s+)?(?:function|const|let|var)\\s+${name}\\b`).test(readFileSync(file, "utf8"));
let src = 'import "../../node-compat/index";\n';
routes.forEach((r, i) => {
    if (r.kind === "page") {
        src += `import Page${i} from ${JSON.stringify(rel(r.file))};\n`;
        if (exported(r.file, "load")) src += `import { load as load${i} } from ${JSON.stringify(rel(r.file))};\n`;
    } else {
        for (const m of ["GET", "POST", "PUT", "DELETE"]) {
            if (exported(r.file, m)) src += `import { ${m} as ${m}${i} } from ${JSON.stringify(rel(r.file))};\n`;
        }
    }
});
src += 'import { parseQuery, html, json, layout, notFound } from "../lib/mini-next";\n';
let chain = "";
routes.forEach((r, i) => {
    if (r.kind === "page") {
        const props = exported(r.file, "load") ? `load${i}(req)` : "{}";
        chain += `    if (req.pathname === ${JSON.stringify(r.url)}) return html(Page${i}(${props}));\n`;
    } else {
        chain += `    if (req.pathname === ${JSON.stringify(r.url)}) {\n`;
        ["GET", "POST", "PUT", "DELETE"].filter((m) => exported(r.file, m))
            .forEach((m) => { chain += `        if (req.method === "${m}") return ${m}${i}(req);\n`; });
        chain += `        return { status: 405, headers: {}, _body: "Method Not Allowed" };\n    }\n`;
    }
});
src += `
const PORT = 18080;

// 请求处理：宿主（serve 回调）与 wasm 事件桥共用同一条路由链。
function route(req: any): any {
    req.query = parseQuery(req.search);
${chain}    return notFound();
}

// wasm 侧事件入口：宿主把事件串写进 strtab，按 id 取；返回响应 JSON。
export function dispatch(ptr: number, len: number): string {
    const req: any = JSON.parse((globalThis as any).__qzEventArg(ptr, len));
    const r = route(req);
    return JSON.stringify({ status: r.status, headers: r.headers, body: r._body });
}

export function main(): void {
    const serveFn: any = (globalThis as any).serve;
    if (typeof serveFn === "function") {
        serveFn({ port: PORT }, (req: any) => route(req));
        console.log("listening on " + PORT);
    }
}

// JS 宿主自启动；qzc loader 调用 main，并按事件调用 dispatch。
if ((globalThis as any).qzjs || typeof (globalThis as any).serve === "function") main();
`;
writeFileSync(path.join(outDir, "entry.ts"), src);

const esbuild = process.env.ESBUILD || path.join(repo, "src/polyfill/node_modules/.bin/esbuild");
execFileSync(esbuild, [path.join(outDir, "entry.ts"), "--bundle", "--format=iife",
    "--platform=neutral", "--outfile=" + path.join(outDir, "server.js")], { stdio: "inherit" });
if (process.env.QZC) {
    execFileSync(process.env.QZC, [path.join(outDir, "entry.ts"), "-o", path.join(outDir, "entry")], { stdio: "inherit" });
}
console.log("routes: " + routes.map((r) => r.url).join(" "));
