// 最小 Next 风格框架：TSX → HTML 字符串（无 React），SSR 页面 + API route 助手。
export class Html {
    html: string;
    constructor(html: string) { this.html = html; }
    toString(): string { return this.html; }
}

export const Fragment = "Fragment";

const ESC: any = { "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" };
export function esc(text: string): string {
    return text.replace(/[&<>"']/g, (c: string) => ESC[c]);
}

function flatten(children: any[]): any[] {
    const out: any[] = [];
    for (const c of children) {
        if (Array.isArray(c)) { for (const x of flatten(c)) out.push(x); }
        else if (c !== null && c !== undefined && c !== false && c !== true) out.push(c);
    }
    return out;
}

// JSX 工厂（esbuild --jsx-factory=h --jsx-fragment=Fragment 生成 h(...) 调用）：
// 组件返回 Html；文本子节点转义，Html 子节点原样拼接。
export function h(tag: any, props: any, ...children: any[]): Html {
    const kids = flatten(children)
        .map((c: any) => (c instanceof Html ? c.html : esc(String(c))))
        .join("");
    if (typeof tag === "function") return tag({ ...(props || {}), children: kids });
    if (tag === Fragment) return new Html(kids);
    let attrs = "";
    if (props) {
        for (const key in props) {
            const v = props[key];
            if (key === "children" || v === null || v === undefined || v === false) continue;
            attrs += " " + key + "=\"" + esc(String(v)) + "\"";
        }
    }
    return new Html("<" + tag + attrs + ">" + kids + "</" + tag + ">");
}

export function layout(title: string, content: any): string {
    return "<!doctype html><html><head><meta charset=\"utf-8\"><title>" + title +
        "</title></head><body>" + String(content) + "</body></html>";
}

export function html(body: any, status?: number): any {
    return { status: status || 200, headers: { "Content-Type": "text/html; charset=utf-8" }, _body: String(body) };
}

export function json(value: any, status?: number): any {
    return { status: status || 200, headers: { "Content-Type": "application/json" }, _body: JSON.stringify(value) };
}

export function notFound(): any {
    return html(layout("404", "<h1>404 Not Found</h1>"), 404);
}

export function parseQuery(search: string): any {
    const out: any = {};
    if (!search || search[0] !== "?") return out;
    for (const kv of search.slice(1).split("&")) {
        const i = kv.indexOf("=");
        if (i > 0) out[decodeURIComponent(kv.slice(0, i))] = decodeURIComponent(kv.slice(i + 1));
    }
    return out;
}
