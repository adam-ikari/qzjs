export function GET(req: Request) {
  const url = new URL(req.url);
  return Response.json({ platform: process.platform, name: url.searchParams.get("name") || "world", method: req.method });
}
