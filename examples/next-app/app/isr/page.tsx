// Incremental cache: prerendered at build, served from the ISR cache with
// x-nextjs-cache: HIT, and revalidated at most once an hour (so the smoke's
// window is deterministic). Exercises the cache read/write path through the
// compat fs.
export const revalidate = 3600;

let renders = 0;

export default function Isr() {
    renders++;
    return (
        <main>
            <h1>isr</h1>
            <p>{"render: " + renders}</p>
        </main>
    );
}
