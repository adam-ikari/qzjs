"use client";

import { useState } from "react";

// A client-component page: the server still renders it (SSR) and the client
// reference manifest has to resolve it. No hydration runs in the smoke.
export default function Counter() {
    const [n] = useState(3);
    // One expression: React would otherwise split `count: {n}` with a comment
    // marker, and the smoke checks the rendered text "count: 3".
    return <p>{"count: " + n}</p>;
}
