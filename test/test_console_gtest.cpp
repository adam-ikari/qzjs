// test_console_gtest.cpp -- console argument formatting (mock_libuv)
// console.log/info/debug write to stdout, warn/error to stderr; the formatter
// must not turn Errors into "{}" or functions/symbols into empty fields.
#include "test_host.h"

class ConsoleTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;

    void SetUp() override {
        h = host_create();
        ASSERT_NE(nullptr, h);
    }
    void TearDown() override { host_destroy(h); }
};

TEST_F(ConsoleTest, FormatsErrorsFunctionsAndSymbols) {
    std::string out;
    testing::internal::CaptureStdout();
    ASSERT_TRUE(host_eval(h,
        "console.log(new Error('boom'));\n"
        "console.log(Symbol('sym'));\n"
        "console.log(function namedFn(){});\n"
        "console.log({ a: 1 });\n"
        "1", &out));
    std::string printed = testing::internal::GetCapturedStdout();

    EXPECT_NE(std::string::npos, printed.find("boom")) << printed;
    EXPECT_NE(std::string::npos, printed.find("Symbol(sym)")) << printed;
    EXPECT_NE(std::string::npos, printed.find("namedFn")) << printed;
    EXPECT_NE(std::string::npos, printed.find("{\"a\":1}")) << printed;
}

TEST_F(ConsoleTest, WarnAndErrorGoToStderr) {
    std::string out;
    testing::internal::CaptureStdout();
    testing::internal::CaptureStderr();
    ASSERT_TRUE(host_eval(h,
        "console.log('to-out'); console.warn('to-err'); console.error('err-err'); 1", &out));
    std::string sout = testing::internal::GetCapturedStdout();
    std::string serr = testing::internal::GetCapturedStderr();

    EXPECT_NE(std::string::npos, sout.find("to-out")) << sout;
    EXPECT_EQ(std::string::npos, sout.find("to-err")) << sout;
    EXPECT_NE(std::string::npos, serr.find("to-err")) << serr;
    EXPECT_NE(std::string::npos, serr.find("err-err")) << serr;
}
