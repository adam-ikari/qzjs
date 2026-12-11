// 数据层：有 sqlite 扩展就用原生 SQLite，没有（qzc wasm guest）就退内存表。
const g: any = globalThis;
const sqlite: any = g.sqlite;

export type Device = { id: number; name: string; value: number };

const mem: Device[] = [];
let nextId = 1;

export function dbAvailable(): boolean { return !!sqlite; }

export function listDevices(): Device[] {
    if (!sqlite) return mem.slice();
    const db = sqlite.open("/tmp/next-style-site.db");
    try {
        db.exec("create table if not exists devices(id integer primary key, name text, value integer)");
        const rows = db.all("select id, name, value from devices order by id");
        const out: Device[] = [];
        for (const r of rows) out.push({ id: r.id, name: r.name, value: r.value });
        return out;
    } finally { db.close(); }
}

export function addDevice(name: string, value: number): Device {
    if (!sqlite) { const d = { id: nextId++, name: name, value: value }; mem.push(d); return d; }
    const db = sqlite.open("/tmp/next-style-site.db");
    try {
        db.exec("create table if not exists devices(id integer primary key, name text, value integer)");
        const r = db.run("insert into devices(name, value) values (?, ?)", [name, value]);
        return { id: r.lastInsertRowid, name: name, value: value };
    } finally { db.close(); }
}
