// Dynamic route: params arrive as a promise (Next 15+) and the page is
// rendered per request, not prerendered.
export default async function Greet({ params }: { params: Promise<{ name: string }> }) {
    const { name } = await params;
    // One text node: React SSR otherwise splits it as "Hello <!-- -->qz".
    const greeting = `Hello ${name}`;
    return (
        <main>
            <h1>{greeting}</h1>
            <a href="/">home</a>
        </main>
    );
}
