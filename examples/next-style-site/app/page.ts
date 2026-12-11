import { layout } from "../lib/mini-next";
import { listDevices, dbAvailable } from "../lib/db";

export function load(ctx: any) {
    const devices = listDevices();
    let rows = "";
    for (const d of devices) rows = rows + "<li>#" + d.id + " " + d.name + " = " + d.value + "</li>";
    return {
        ua: ctx.headers["user-agent"] || "unknown",
        query: JSON.stringify(ctx.query),
        db: dbAvailable() ? "sqlite" : "memory",
        count: devices.length,
        rows: rows || "<li>(empty)</li>",
    };
}

export default function Page(props: any): string {
    return layout("Home", "<h1>Next-style site on qzjs</h1>" +
        "<p>user-agent: " + props.ua + "</p><p>query: " + props.query + "</p>" +
        "<p>db: " + props.db + " devices: " + props.count + "</p><ul>" + props.rows + "</ul>" +
        "<ul><li><a href=\"/about\">/about</a></li>" +
        "<li><a href=\"/api/hello?name=site\">/api/hello</a></li>" +
        "<li><a href=\"/api/stats?n=1000\">/api/stats</a></li>" +
        "<li><a href=\"/api/devices\">/api/devices</a></li></ul>");
}
