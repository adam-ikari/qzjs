// test_blob_formdata_gtest.cpp -- FormData Blob entries become Files
#include "test_host.h"

class BlobFormDataTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;

    void SetUp() override {
        h = host_create();
        ASSERT_NE(nullptr, h);
    }
    void TearDown() override { host_destroy(h); }
};

/* WHATWG FormData.append: a Blob that is not a File is wrapped in a File whose
 * name is the filename argument, or "blob" when the argument is omitted. The
 * old code stored the bare Blob (name null) when no filename was given. */
TEST_F(BlobFormDataTest, BlobEntryGetsFileWithDefaultName) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "(function(){\n"
        "  var f = new FormData();\n"
        "  f.append('a', new Blob(['x'], { type: 'text/x' }));\n"
        "  f.append('b', new Blob(['y']), 'named.txt');\n"
        "  f.append('c', new Blob(['z']), '');\n"
        "  var a = f.get('a'), b = f.get('b'), c = f.get('c');\n"
        "  return JSON.stringify([a instanceof File, a.name, a.type,\n"
        "                         b.name, c.name]);\n"
        "})()", &v));
    EXPECT_NE(std::string::npos, v.find("[true,\"blob\",\"text/x\",\"named.txt\",\"\"]")) << v;
}
