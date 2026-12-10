// test_sqlite_gtest.cpp — QZ_WITH_SQLITE 的扩展契约：内存/文件库、绑定类型、
// 查询结果形状、错误可捕获、非法路径。
#include "test_host.h"
#include <string>

class SqliteTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;

    void SetUp() override {
        h = host_create();
        ASSERT_NE(nullptr, h);
    }
    void TearDown() override { host_destroy(h); }

    /* 语句：只看成功与否 */
    void run(const char *code) {
        std::string out;
        EXPECT_TRUE(host_eval(h, code, &out)) << out;
    }
    /* 表达式：取解码后的值 */
    std::string val(const char *code) {
        std::string out;
        EXPECT_TRUE(host_value(h, code, &out)) << out;
        return out;
    }
};

TEST_F(SqliteTest, InMemoryCrudAndTypes)
{
    run("var db = sqlite.open(':memory:');"
        "db.exec('create table t(x integer, s text, b integer, n)');"
        "var r1 = db.run('insert into t values (?, ?, ?, ?)', [7, 'hi', true, null]);"
        "var r2 = db.run('insert into t values (?, ?, ?, ?)', [2.5, 'yo', false, null]);");
    EXPECT_EQ(val("String(r1.changes)"), "1");
    EXPECT_EQ(val("String(r1.lastInsertRowid)"), "1");
    EXPECT_EQ(val("db.get('select s from t where x = 7').s"), "hi");
    EXPECT_EQ(val("String(db.get('select count(*) as n from t').n)"), "2");
    EXPECT_EQ(val("String(db.all('select * from t').length)"), "2");
    EXPECT_EQ(val("String(db.all('select b from t order by x')[0].b)"), "0");
    EXPECT_EQ(val("db.get('select n from t where x = 7').n === null ? 'null' : 'not-null'"), "null");
    run("db.close()");
}

TEST_F(SqliteTest, ErrorsAreCatchable)
{
    run("var db = sqlite.open(':memory:');");
    EXPECT_EQ(val("try { db.exec('select * from nope'); 'no' } catch (e) { e.name }"), "SqliteError");
    EXPECT_EQ(val("try { db.run('insert into nope values (1)'); 'no' } catch (e) { e.name }"), "SqliteError");
    run("db.close()");
}

TEST_F(SqliteTest, FileDatabasePersists)
{
    const char *path = "/tmp/qz_sqlite_gtest.db";
    remove(path);
    run("var f = sqlite.open('/tmp/qz_sqlite_gtest.db');"
        "f.exec('create table k(v)');"
        "f.run('insert into k values (?)', [42]);"
        "f.close();");
    EXPECT_EQ(val("var g = sqlite.open('/tmp/qz_sqlite_gtest.db');"
                  "var v = String(g.get('select v from k').v);"
                  "g.close(); v"), "42");
    remove(path);
}

TEST_F(SqliteTest, OpenInvalidPathFails)
{
    EXPECT_EQ(val("try { sqlite.open('/nonexistent-dir/x.db'); 'no' } catch (e) { e.name }"),
              "SqliteError");
}
