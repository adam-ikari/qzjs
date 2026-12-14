// 最小 Next 风格框架：JSX 工厂（h/Fragment）+ SSR 页面 + API route 响应助手。
// 不用 React：h() 直接产出 HTML 字符串，文本子节点在这里转义。
export type Html = { html: string };

const VOID_TAGS: any = { area: 1, base: 1, br: 1, col: 1, embed: 1, hr: 1, img: 1, input: 1, link: 1, meta: 1, source: 1, track: 1, wbr: 1 };
const ESCAPES: any = { "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" };

export function escapeHtml(text: string): string {
    return String(text).replace(/[&<>"]/g, function (c: string) { return ESCAPES[c]; });
}

// 子节点：数组展开；Html 结果原样嵌入；其余按文本转义。
function renderChild(child: any): string {
    if (child === null || child === undefined || child === false || child === true) return "";
    if (Array.isArray(child)) {
        let out = "";
        for (const c of child) out += renderChild(c);
        return out;
    }
    if (typeof child === "object" && child.html !== undefined) return child.html;
    return escapeHtml(String(child));
}

function renderAttrs(props: any): string {
    let out = "";
    if (!props) return out;
    for (const key in props) {
        if (key === "children") continue;
        const v = props[key];
        if (v === undefined || v === null || v === false) continue;
        const name = key === "className" ? "class" : key;
        if (v === true) { out += " " + name; continue; }
        out += " " + name + "=\"" + escapeHtml(String(v)) + "\"";
    }
    return out;
}

export function Fragment(props: any): Html {
    return { html: renderChild(props.children) };
}

export function h(tag: any, props: any, ...children: any[]): Html {
    if (typeof tag === "function") {
        const p: any = props || {};
        p.children = children.length === 1 ? children[0] : children;
        return tag(p);
    }
    let out = "<" + tag + renderAttrs(props) + ">";
    if (!VOID_TAGS[tag]) {
        for (const c of children) out += renderChild(c);
        out += "</" + tag + ">";
    }
    return { html: out };
}

export function html(body: string, status?: number): any {
    return { status: status || 200, headers: { "Content-Type": "text/html; charset=utf-8" }, _body: body };
}

export function json(value: any, status?: number): any {
    return { status: status || 200, headers: { "Content-Type": "application/json" }, _body: JSON.stringify(value) };
}

export function notFound(): any {
    return html("<!doctype html><html><head><meta charset=\"utf-8\"><title>404</title></head><body><h1>404 Not Found</h1></body></html>", 404);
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
