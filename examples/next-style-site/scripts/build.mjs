// 扫描 app/ 生成路由清单与入口（Next 的 build 也生成服务端入口），再打包/编译。
//   node scripts/build.mjs            # qzjs 直跑档（esbuild IIFE）
//   QZC=/path/to/qzc node scripts/build.mjs   # 同时产出 qzc 的 JS+wasm
// 页面是 TSX 组件：esbuild 只负责降 JSX（h/Fragment），产物是单个 TS 文件交给 qzc。
import { readdirSync, readFileSync, statSync, writeFileSync, mkdirSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { execFileSync } from "node:child_process";

const root = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const repo = path.resolve(root, "../..");
const outDir = path.join(root, "build");
mkdirSync(outDir, { recursive: true });

const routes = [];
let hasLayout = false;
function walk(dir, urlPath) {
    for (const name of readdirSync(dir).sort()) {
        const p = path.join(dir, name);
        if (statSync(p).isDirectory()) walk(p, urlPath + "/" + name);
        else if (name === "page.tsx") routes.push({ url: urlPath || "/", file: p, kind: "page" });
        else if (name === "route.ts") routes.push({ url: urlPath, file: p, kind: "route" });
        else if (name === "layout.tsx" && urlPath === "") hasLayout = true;
    }
}
walk(path.join(root, "app"), "");
if (!hasLayout) throw new Error("app/layout.tsx is required (root layout)");

const rel = (f) => path.relative(outDir, f).replace(/\\/g, "/").replace(/\.tsx?$/, "");
// 生成入口只用具名/默认导入直调：模块与函数都不作为值传递（wasm 侧函数值目前不支持）。
const exported = (file, name) => new RegExp(`export\\s+(?:async\\s+)?(?:function|const|let|var)\\s+${name}\\b`).test(readFileSync(file, "utf8"));
let src = 'import "../../node-compat/index";\nimport Layout from "../app/layout";\n';
routes.forEach((r, i) => {
    if (r.kind === "page") {
        src += `import Page${i} from ${JSON.stringify(rel(r.file))};\n`;
        if (exported(r.file, "title")) src += `import { title as title${i} } from ${JSON.stringify(rel(r.file))};\n`;
    } else {
        for (const m of ["GET", "POST", "PUT", "DELETE"]) {
            if (exported(r.file, m)) src += `import { ${m} as ${m}${i} } from ${JSON.stringify(rel(r.file))};\n`;
        }
    }
});
src += 'import { parseQuery, html, json, notFound } from "../lib/mini-next";\n';
let chain = "";
routes.forEach((r, i) => {
    if (r.kind === "page") {
        const title = exported(r.file, "title") ? `title${i}` : JSON.stringify(r.url);
        chain += `    if (req.pathname === ${JSON.stringify(r.url)}) return html("<!doctype html>" + renderPage(Page${i}, ${title}, req).html);\n`;
    } else {
        chain += `    if (req.pathname === ${JSON.stringify(r.url)}) {\n`;
        ["GET", "POST", "PUT", "DELETE"].filter((m) => exported(r.file, m))
            .forEach((m) => { chain += `        if (req.method === "${m}") return ${m}${i}(req);\n`; });
        chain += `        return { status: 405, headers: {}, _body: "Method Not Allowed" };\n    }\n`;
    }
});
src += `
const PORT = 18080;

// 页面 = 组件 + 根布局（Next 的 app 路由形状）。
function renderPage(page: any, title: string, req: any): any {
    return Layout({ title: title, children: page({ searchParams: req.query, headers: req.headers, pathname: req.pathname }) });
}

// 请求处理：宿主（serve 回调）与 wasm 事件桥共用同一条路由链。
function route(req: any): any {
    req.query = parseQuery(req.search);
${chain}    return notFound();
}

// wasm 侧事件入口：宿主把事件串写进 guest 线性内存，按 (ptr,len) 取；返回响应 JSON。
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
writeFileSync(path.join(outDir, "entry.tsx"), src);

const esbuild = process.env.ESBUILD || path.join(repo, "src/polyfill/node_modules/.bin/esbuild");
const jsx = ["--jsx-factory=h", "--jsx-fragment=Fragment"];
execFileSync(esbuild, [path.join(outDir, "entry.tsx"), "--bundle", "--format=iife", "--platform=neutral",
    ...jsx, "--outfile=" + path.join(outDir, "server.js")], { stdio: "inherit" });
if (process.env.QZC) {
    // 单文件 TS 交给 qzc（JSX 已由 esbuild 降掉）。
    execFileSync(esbuild, [path.join(outDir, "entry.tsx"), "--bundle", "--format=esm", "--platform=neutral",
        ...jsx, "--outfile=" + path.join(outDir, "ssr.ts")], { stdio: "inherit" });
    execFileSync(process.env.QZC, [path.join(outDir, "ssr.ts"), "-o", path.join(outDir, "entry")], { stdio: "inherit" });
}
console.log("routes: " + routes.map((r) => r.url).join(" "));
