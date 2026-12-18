// Route handler with a request body: reads the JSON through the compat
// layer's IncomingMessage stream and echoes it back.
export async function POST(request: Request) {
    const body = await request.json();
    return Response.json({ echo: body });
}
