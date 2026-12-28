// test_tls_ca_gtest.cpp -- runtime CA trust store (qz_add_ca_pem)
//
// Background: the TLS client used to load CAs from four fixed system paths only, so a
// host could not add trust roots for its own CA / private PKI. qz_add_ca_pem() lets the
// host append PEM; when a TLS op connects, it is **appended** after the system CAs
// (adding trust, not replacing system trust -- a private CA and public CAs are valid at
// the same time).
//
// This test deliberately calls the **production function** uv_io_tls_load_host_ca()
// instead of reimplementing mbedtls_x509_crt_parse in the test: the only off-by-one risk
// here is the length convention (ca_pem_len excludes the trailing NUL, so the argument
// must be +1), and a reimplementation cannot test the real convention -- it only tests
// the convention the test itself wrote correctly.
//
// Not covered (honest disclosure): a real mbedtls handshake (self-signed server + fetch)
// has no offline coverage. That needs real libuv + a TLS server, while these gtests run
// on mock_libuv with no real sockets.

#include "test_host.h"
#include "mock_libuv.h"
#include <mbedtls/x509_crt.h>
#include <string>
#include <vector>
#include <cstdio>

namespace {

/* Read the self-signed fixture certificate (CN=localhost, subject==issuer, usable as a CA).
 * Uses a path relative to the source tree rather than relying on cwd: ctest's WORKING_DIRECTORY
 * is not necessarily the repo root. */
static std::string load_fixture_cert()
{
    /* TEST_DIR is passed by CMakeLists as the test/ directory itself, so the first choice is
     * <repo>/test/fixtures/test.crt; the other two entries cover running with cwd at the repo root or above.
     *
     * This fixture expired on 2026-08-18, but that is **irrelevant in this test**: here we only do
     * mbedtls_x509_crt_parse -- parsing does not check validity dates; dates are only checked by full certificate chain verification
     * (the handshake). So an expired PEM still works as "a chunk of parseable certificate material".
     * test_tls_ca_e2e.py, which needs a real handshake, does not reuse it and instead generates a two-level PKI on the fly
     * (running with an expired certificate fails on "expired" rather than "trust", so you would not be testing the target feature).
     * If you notice the fixture is expired, do not just replace this file -- unless you also add an assertion that checks the date. */
    const char *paths[] = {
        TEST_DIR "/fixtures/test.crt",
        "../test/fixtures/test.crt",
        "test/fixtures/test.crt",
        nullptr
    };
    for (const char **p = paths; *p != nullptr; p++) {
        FILE *f = fopen(*p, "rb");
        if (!f) continue;
        std::string out;
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
        fclose(f);
        if (!out.empty()) return out;
    }
    return std::string();
}

/* Count the certificates **actually parsed** on an x509 chain.
 * Do not count list nodes directly: mbedtls's empty chain also has a "head node"
 * (version==0), so counting nodes would count an empty chain as 1. version==0 is exactly
 * the field mbedtls uses to mark "this slot holds no certificate" (parse writes into a
 * version==0 slot and sets version only once a cert is installed). */
static int count_certs(const mbedtls_x509_crt *chain)
{
    int n = 0;
    for (const mbedtls_x509_crt *c = chain; c != NULL; c = c->next) {
        if (c->version != 0) n++;
    }
    return n;
}

}  // namespace

class TlsCaTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;
    void SetUp() override { h = host_create(); ASSERT_NE(nullptr, h); }
    void TearDown() override { if (h) { host_destroy(h); h = nullptr; } }

    qz_t *rt() { return h->rt; }
};

TEST_F(TlsCaTest, RejectsInvalidArguments)
{
    /* Invalid arguments must return -1, not crash and not silently return 0 (the host would think the CA was installed). */
    EXPECT_EQ(-1, qz_add_ca_pem(nullptr, "x"));
    EXPECT_EQ(-1, qz_add_ca_pem(rt(), nullptr));
    EXPECT_EQ(-1, qz_add_ca_pem(rt(), ""));
}

TEST_F(TlsCaTest, EmptyStoreAddsNothing)
{
    /* With no CA added: the chain stays as it is (empty) and no error is reported.
     * This is the other half of the "never silently degrade when system CAs are missing" invariant -- here we only verify
     * no pollution; the real handshake path is covered by tls_init_op. */
    mbedtls_x509_crt chain;
    mbedtls_x509_crt_init(&chain);
    EXPECT_EQ(0, uv_io_tls_load_host_ca(rt(), &chain));
    EXPECT_EQ(0, count_certs(&chain));
    mbedtls_x509_crt_free(&chain);
}

TEST_F(TlsCaTest, AppendsHostCaIntoChain)
{
    const std::string pem = load_fixture_cert();
    ASSERT_FALSE(pem.empty()) << "cannot read test/fixtures/test.crt, the test cannot verify the real path";

    ASSERT_EQ(0, qz_add_ca_pem(rt(), pem.c_str()));
    EXPECT_GT(rt()->ca_pem_len, 0u);
    /* There must be a NUL at the end: mbedtls_x509_crt_parse parses a NUL-terminated buffer.
     * Missing this NUL is the easiest thing for later changes to break in this function. */
    ASSERT_NE(nullptr, rt()->ca_pem);
    EXPECT_EQ('\0', rt()->ca_pem[rt()->ca_pem_len]);

    mbedtls_x509_crt chain;
    mbedtls_x509_crt_init(&chain);
    ASSERT_EQ(0, uv_io_tls_load_host_ca(rt(), &chain))
        << "the production function failed to parse -- most likely the length convention (ca_pem_len + 1) was broken";
    EXPECT_EQ(1, count_certs(&chain));
    mbedtls_x509_crt_free(&chain);
}

TEST_F(TlsCaTest, SecondCaAppendsRatherThanReplaces)
{
    const std::string pem = load_fixture_cert();
    ASSERT_FALSE(pem.empty());

    ASSERT_EQ(0, qz_add_ca_pem(rt(), pem.c_str()));
    ASSERT_EQ(0, qz_add_ca_pem(rt(), pem.c_str()));

    mbedtls_x509_crt chain;
    mbedtls_x509_crt_init(&chain);
    ASSERT_EQ(0, uv_io_tls_load_host_ca(rt(), &chain));
    /* Both are on the chain. If the implementation were changed to "replace", this would be 1 -- and the real consequence is that the second
     * CA silently stops working while the host thinks it is configured. */
    EXPECT_EQ(2, count_certs(&chain));
    mbedtls_x509_crt_free(&chain);
}

TEST_F(TlsCaTest, StoreSurvivesRepeatedCallsWithoutCorruptingTail)
{
    const std::string pem = load_fixture_cert();
    ASSERT_FALSE(pem.empty());

    /* Repeated appends trigger the realloc growth path; the last one must still parse.
     * Miscounting the growth truncates earlier content, which shows up as "some CA mysteriously stops working". */
    for (int i = 0; i < 8; i++) ASSERT_EQ(0, qz_add_ca_pem(rt(), pem.c_str()));

    mbedtls_x509_crt chain;
    mbedtls_x509_crt_init(&chain);
    ASSERT_EQ(0, uv_io_tls_load_host_ca(rt(), &chain));
    EXPECT_EQ(8, count_certs(&chain));
    mbedtls_x509_crt_free(&chain);
}