import { Suspense } from "react";

// Render per request so the suspended part is really streamed, not prerendered.
export const dynamic = "force-dynamic";

// Streaming SSR: the shell goes out first, the suspended part is flushed
// when its promise settles. Exercises the render pipeline's chunked output.
async function Slow() {
    await new Promise((resolve) => setTimeout(resolve, 50));
    return <p>slow done</p>;
}

export default function StreamPage() {
    return (
        <main>
            <h1>stream</h1>
            <Suspense fallback={<p>loading</p>}>
                <Slow />
            </Suspense>
        </main>
    );
}
