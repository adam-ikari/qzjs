// 最小 Next 风格框架：SSR 页面 + API route 的响应助手。
// 生成的入口直接调用各路由模块的具名导出，因此不需要把函数当成值传递。
export function layout(title: string, content: string): string {
    return "<!doctype html><html><head><meta charset=\"utf-8\"><title>" + title +
        "</title></head><body>" + content + "</body></html>";
}

export function html(body: string, status?: number): any {
    return { status: status || 200, headers: { "Content-Type": "text/html; charset=utf-8" }, _body: body };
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
