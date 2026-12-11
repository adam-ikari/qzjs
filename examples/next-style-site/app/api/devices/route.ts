import { json } from "../../../lib/mini-next";
import { listDevices, addDevice } from "../../../lib/db";

export function GET(req: any) {
    return json({ devices: listDevices() });
}

export function POST(req: any) {
    const name = String(req.query.name || "device");
    const value = Number(req.query.value || 0);
    return json(addDevice(name, value), 201);
}
