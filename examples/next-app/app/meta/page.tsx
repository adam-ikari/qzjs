import type { Metadata } from "next";

// generateMetadata runs in the render pipeline and its result is merged into
// the document head, a path separate from the page body.
export function generateMetadata(): Metadata {
    return { title: "meta probe", description: "generated metadata" };
}

export default function Meta() {
    return (
        <main>
            <h1>meta</h1>
        </main>
    );
}
