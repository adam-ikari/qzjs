// Incremental cache: prerendered at build, served from the ISR cache with
// x-nextjs-cache: HIT. A year keeps the smoke's HIT assertion deterministic
// (one hour expires while a checkout sits around). Exercises the cache read
// path through the compat fs.
export const revalidate = 31536000;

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
