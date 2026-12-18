// Target of the middleware matcher: middleware.ts sets x-mw on the response.
export default function Mw() {
    return (
        <main>
            <h1>middleware</h1>
        </main>
    );
}
