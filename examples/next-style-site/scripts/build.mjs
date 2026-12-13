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
        else if (name === "page.ts" || name === "page.tsx") routes.push({ url: urlPath || "/", file: p, kind: "page" });
        else if (name === "route.ts") routes.push({ url: urlPath, file: p, kind: "route" });
    }
}
walk(path.join(root, "app"), "");

const rel = (f) => path.relative(outDir, f).replace(/\\/g, "/").replace(/\.tsx?$/, "");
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
let body = `const PORT = 18080;
const serveFn: any = (globalThis as any).serve;
if (typeof serveFn === "function") {
    serveFn({ port: PORT }, (req: any) => {
        req.query = parseQuery(req.search);
`;
routes.forEach((r, i) => {
    if (r.kind === "page") {
        const props = exported(r.file, "load") ? `load${i}(req)` : "{}";
        body += `        if (req.pathname === ${JSON.stringify(r.url)}) return html(Page${i}(${props}));\n`;
    } else {
        body += `        if (req.pathname === ${JSON.stringify(r.url)}) {\n`;
        ["GET", "POST", "PUT", "DELETE"].filter((m) => exported(r.file, m))
            .forEach((m) => { body += `            if (req.method === "${m}") return ${m}${i}(req);\n`; });
        body += `            return { status: 405, headers: {}, _body: "Method Not Allowed" };\n        }\n`;
    }
});
body += `        return notFound();
    });
    console.log("listening on " + PORT);
} else {
    // 无 HTTP 宿主的档位（qzc wasm guest）：直调几条路由做能力验证。
`;
routes.forEach((r, i) => {
    if (r.kind === "page") {
        const props = exported(r.file, "load") ? `load${i}({ query: {}, headers: { "user-agent": "qzc" } })` : "{}";
        body += `    { const res = html(Page${i}(${props})); console.log(${JSON.stringify(r.url)} + " " + res.status + " " + String(res._body).slice(0, 80)); }\n`;
    } else {
        const m = ["GET", "POST"].find((x) => exported(r.file, x));
        if (m) body += `    { const res = ${m}${i}({ method: "${m}", query: { n: "100", name: "qzc" } }); console.log(${JSON.stringify(r.url)} + " " + res.status + " " + String(res._body).slice(0, 120)); }\n`;
    }
});
body += `}\n`;
src += "\nexport function main(): void {\n" + body.split("\n").map((l) => (l ? "    " + l : l)).join("\n") + "}\n";
// 单一入口：qzc loader 调用 main；qzjs 直跑时自启动。
src += "\n// JS 宿主（qzjs 或有 serve 的 Node 适配层）自启动；qzc loader 自己调用 main。\nif ((globalThis as any).qzjs || typeof (globalThis as any).serve === \"function\") main();\n";
writeFileSync(path.join(outDir, "entry.ts"), src);

const esbuild = process.env.ESBUILD || path.join(repo, "src/polyfill/node_modules/.bin/esbuild");
const common = ["--bundle", "--platform=neutral", "--loader:.tsx=tsx",
    "--jsx-factory=h", "--jsx-fragment=Fragment"];
// qzjs 直跑档：IIFE，无模块语法。
execFileSync(esbuild, [path.join(outDir, "entry.ts"), ...common,
    "--format=iife", "--outfile=" + path.join(outDir, "server.js")], { stdio: "inherit" });
// Node 对照档：同样的应用代码 + serve 的 node:http 注入实现。
execFileSync(esbuild, [path.join(outDir, "entry.ts"), ...common,
    "--format=esm", "--platform=node", "--inject:" + path.join(root, "scripts/node-serve-shim.mjs"),
    "--outfile=" + path.join(outDir, "node-server.mjs")], { stdio: "inherit" });
// qzc 档：ESM 单个 TS（JSX 已降级、类型由 qzc 处理），交给 qzc 编译。
execFileSync(esbuild, [path.join(outDir, "entry.ts"), ...common,
    "--format=esm", "--outfile=" + path.join(outDir, "ssr.ts")], { stdio: "inherit" });
if (process.env.QZC) {
    execFileSync(process.env.QZC, [path.join(outDir, "ssr.ts"), "-o", path.join(outDir, "entry")], { stdio: "inherit" });
}
console.log("routes: " + routes.map((r) => r.url).join(" "));
