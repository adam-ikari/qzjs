import { json } from "../../../lib/mini-next";
export function GET(req: any) {
    const n = Number(req.query.n || 1000);
    const items: any[] = [];
    for (let i = 0; i < n; i++) items.push({ name: "item-" + i, value: i % 7 === 0 ? -i : i });
    let total = 0, flagged = 0;
    for (let i = 0; i < items.length; i++) {
        const it = items[i];
        if (typeof it.value === "number" && it.value > 0) total = total + it.value;
        else total = total + String(it.value).length;
        if (typeof it.name !== "string" || it.name.length < 3) flagged = flagged + 1;
    }
    return json({ total: total, flagged: flagged, n: items.length });
}
