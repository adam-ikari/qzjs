import { layout, h, Fragment } from "../lib/mini-next";
import { listDevices } from "../lib/db";

export function load(ctx: any) {
    return { ua: ctx.headers["user-agent"] || "unknown", query: JSON.stringify(ctx.query), devices: listDevices() };
}

export default function Page(props: any) {
    return layout("Home",
        <div>
            <h1>Next-style site on qzjs</h1>
            <p>user-agent: {props.ua}</p>
            <p>query: {props.query}</p>
            <p>devices: {props.devices.length}</p>
            <ul>{props.devices.map((d: any) => <li>#{d.id} {d.name} = {d.value}</li>)}</ul>
            <ul>
                <li><a href="/about">/about</a></li>
                <li><a href="/api/hello?name=site">/api/hello</a></li>
                <li><a href="/api/stats?n=1000">/api/stats</a></li>
                <li><a href="/api/devices">/api/devices</a></li>
            </ul>
        </div>);
}
