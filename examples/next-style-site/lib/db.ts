// 数据层：直接用原生 sqlite 扩展。构建必须带 QZ_WITH_SQLITE；没有就响亮失败，
// 不做内存表兜底（那会把“数据库不可用”伪装成成功）。
const sqlite: any = (globalThis as any).sqlite;

export type Device = { id: number; name: string; value: number };

function open(): any {
    if (!sqlite) throw new Error("sqlite extension is required (build with QZ_WITH_SQLITE=ON)");
    const db = sqlite.open("/tmp/next-style-site.db");
    db.exec("create table if not exists devices(id integer primary key, name text, value integer)");
    return db;
}

export function listDevices(): Device[] {
    const db = open();
    try {
        const rows = db.all("select id, name, value from devices order by id");
        const out: Device[] = [];
        for (const r of rows) out.push({ id: r.id, name: r.name, value: r.value });
        return out;
    } finally { db.close(); }
}

export function addDevice(name: string, value: number): Device {
    const db = open();
    try {
        const r = db.run("insert into devices(name, value) values (?, ?)", [name, value]);
        return { id: r.lastInsertRowid, name: name, value: value };
    } finally { db.close(); }
}
