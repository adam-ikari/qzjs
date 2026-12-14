import { h, Fragment, type Html } from "../lib/mini-next";
import { listDevices } from "../lib/db";

export const title = "Home";

export default function Page(props: any): Html {
    const devices = listDevices();
    return (
        <Fragment>
            <h1>Next-style site on qzjs</h1>
            <p>user-agent: {props.headers["user-agent"] || "unknown"}</p>
            <p>query: {JSON.stringify(props.searchParams)}</p>
            <p>devices: {devices.length}</p>
            <ul>{devices.map((d) => <li>#{d.id} {d.name} = {d.value}</li>)}</ul>
            <ul>
                <li><a href="/about">/about</a></li>
                <li><a href="/api/hello?name=site">/api/hello</a></li>
                <li><a href="/api/stats?n=1000">/api/stats</a></li>
                <li><a href="/api/devices">/api/devices</a></li>
            </ul>
        </Fragment>
    );
}
