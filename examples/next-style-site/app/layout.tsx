import { h, Fragment, type Html } from "../lib/mini-next";

// Next 的根布局：包住所有页面。doctype 由框架补（Next 亦然）。
export default function RootLayout(props: any): Html {
    return (
        <html lang="en">
            <head>
                <meta charset="utf-8" />
                <title>{props.title || "Next-style site"}</title>
            </head>
            <body>{props.children}</body>
        </html>
    );
}
