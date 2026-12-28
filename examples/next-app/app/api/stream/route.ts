// A streaming route handler: the response is a ReadableStream with several
// chunks, so the server writes (and the client reads) them incrementally.
export async function GET() {
    const encoder = new TextEncoder();
    const stream = new ReadableStream({
        start(controller) {
            controller.enqueue(encoder.encode("chunk-1\n"));
            controller.enqueue(encoder.encode("chunk-2\n"));
            controller.enqueue(encoder.encode("chunk-3\n"));
            controller.close();
        },
    });
    return new Response(stream, { headers: { "content-type": "text/plain; charset=utf-8" } });
}
