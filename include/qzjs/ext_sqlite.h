#ifndef QZ_EXT_SQLITE_H
#define QZ_EXT_SQLITE_H

#include "qzjs/qzjs.h"

/* SQLite extension (QZ_WITH_SQLITE) - exposes a `sqlite` global:
 *
 *   const db = sqlite.open(":memory:");
 *   db.exec("create table t(x integer, s text)");
 *   db.run("insert into t values (?, ?)", [1, "a"]);
 *   const rows = db.all("select * from t");   // [{x:1, s:"a"}]
 *   const row  = db.get("select count(*) as n from t");  // {n:1}
 *   db.close();
 *
 * When not compiled the extension is inert (no `sqlite` global).
 */

extern const qz_ext_t qz_sqlite_ext;

#endif /* QZ_EXT_SQLITE_H */
