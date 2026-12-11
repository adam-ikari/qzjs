import { layout } from "../lib/mini-next";
export function load(ctx: any) {
    return { ua: ctx.headers["user-agent"] || "unknown", q: JSON.stringify(ctx.query) };
}
export default function Page(props: any): string {
    return layout("Home", "<h1>Next-style site on qzjs</h1>" +
        "<p>ua: " + props.ua + "</p><p>query: " + props.q + "</p>" +
        "<ul><li><a href=\"/about\">/about</a></li>" +
        "<li><a href=\"/api/hello?name=site\">/api/hello</a></li>" +
        "<li><a href=\"/api/stats?n=1000\">/api/stats</a></li></ul>");
}
