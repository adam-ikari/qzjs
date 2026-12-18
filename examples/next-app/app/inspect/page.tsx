import { cookies, headers } from "next/headers";

// Request-scoped APIs: both read from Next's per-request store, which rides
// on the host's async context propagation.
export default async function Inspect() {
    const jar = await cookies();
    const hdrs = await headers();
    return (
        <main>
            <h1>inspect</h1>
            <p>{"cookie: " + (jar.get("smoke")?.value ?? "")}</p>
            <p>{"ua: " + (hdrs.get("x-smoke") ?? "")}</p>
        </main>
    );
}
