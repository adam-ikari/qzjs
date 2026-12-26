// searchParams is a promise in Next 15+: awaiting it exercises the request-scoped
// params plumbing on the host's async context.
export const dynamic = "force-dynamic";

export default async function Search({ searchParams }: any) {
    const sp = await searchParams;
    return (
        <main>
            <h1>search</h1>
            <p>{"q: " + (sp.q ?? "")}</p>
        </main>
    );
}
