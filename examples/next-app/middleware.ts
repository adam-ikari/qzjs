import { NextResponse } from "next/server";

// Runs in the edge-like runtime before the route, as its own bundle. This is
// the one major Next runtime path the smoke did not cover: only web APIs are
// available there, and the response header proves the middleware really ran.
// Rewrite is not covered: it proxies through the internal HTTP client, which
// on qzjs cannot fall back from localhost's first address (::1) to IPv4.
export function middleware(request: Request) {
    const url = new URL(request.url);
    if (url.pathname === "/mw-redirect") return NextResponse.redirect(new URL("/about", url));
    const res = NextResponse.next();
    res.headers.set("x-mw", "yes:" + url.pathname);
    res.cookies.set("mw", "1");
    return res;
}

export const config = { matcher: ["/mw", "/mw-redirect"] };
