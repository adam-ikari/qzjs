import { json } from "../../../lib/mini-next";
export function GET(req: any) {
    const name = (process.env.APP_NAME || "qzjs") + ":" + (req.query.name || "world");
    return json({ name: name, platform: process.platform, method: req.method });
}
