// Unit tests for CONTROL payload classification (src/ipc/ipc_ctl.c)
//
// "the payload has a numeric \"qzjs\" key at the top level" = the reserved namespace of channel-level system CONTROL, and this
// predicate has two consumers: frame dispatch in rt_main.c (the SYSTEM family is consumed in place, the rest is routed) and
// the qz_control entry in control.c (user commands carrying that key are explicitly rejected). Both must share one
// predicate -- without direct coverage of the predicate itself, nobody would notice if it silently vanished or drifted in some build
// (historically it was exactly "double call + over-wide predicate" that made the M-P7 mailbox-empty gate a no-op).
//
// This file pins down: each system family hits, the out_val values, the reserved namespace's edges (key missing /
// non-numeric / invalid JSON / oversized / empty), and the SYSTEM fallback (carries qzjs but belongs to no
// known family -> SYSTEM, never falling back to NONE to be routed as a user command).

#include "ipc/ipc_process.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

// classify a payload given as a C string (internally passed as (bytes, len), not relying on NUL).
int classify(const char *json, int *out_val = nullptr) {
    int local = 0;
    int kind = qz_ipc_ctl_classify(reinterpret_cast<const uint8_t *>(json),
                                   static_cast<uint32_t>(std::strlen(json)),
                                   out_val ? out_val : &local);
    return kind;
}

TEST(IpcCtl, SystemFamilyHitsWithValue) {
    int v = 0;
    EXPECT_EQ(classify("{\"qzjs\":1,\"ready\":1}", &v), QZ_IPC_CTL_READY);
    EXPECT_EQ(v, 1);
    v = 0;
    EXPECT_EQ(classify("{\"qzjs\":1,\"idle\":1}", &v), QZ_IPC_CTL_IDLE);
    EXPECT_EQ(v, 1);
    v = 0;
    EXPECT_EQ(classify("{\"qzjs\":1,\"shutdown\":1}", &v), QZ_IPC_CTL_SHUTDOWN);
    EXPECT_EQ(v, 1);
    // The gate bit itself must be passed through (0 and 1 mean different things: 0 = do not shut down).
    v = -1;
    EXPECT_EQ(classify("{\"qzjs\":1,\"shutdown\":0}", &v), QZ_IPC_CTL_SHUTDOWN);
    EXPECT_EQ(v, 0);
}

TEST(IpcCtl, LivenessFamilyAlwaysValOne) {
    int v = 0;
    EXPECT_EQ(classify("{\"qzjs\":1,\"ping\":7}", &v), QZ_IPC_CTL_PING);
    EXPECT_EQ(v, 1);
    v = 0;
    EXPECT_EQ(classify("{\"qzjs\":1,\"pong\":3}", &v), QZ_IPC_CTL_PONG);
    EXPECT_EQ(v, 1);
    v = 0;
    EXPECT_EQ(classify("{\"qzjs\":1,\"pfail\":9,\"corr\":9}", &v), QZ_IPC_CTL_PFAIL);
    EXPECT_EQ(v, 1);
}

// Cross-layer shape: PING/PONG carry a "tp" transit marker, and classification must not change because of the extra field.
TEST(IpcCtl, CrossLayerTpDoesNotChangeClassification) {
    EXPECT_EQ(classify("{\"qzjs\":1,\"ping\":1,\"tp\":[1001,1002]}"),
              QZ_IPC_CTL_PING);
    EXPECT_EQ(classify("{\"qzjs\":1,\"pong\":1,\"tp\":[1001]}"),
              QZ_IPC_CTL_PONG);
}

// Reserved-namespace fallback: carries a numeric qzjs but belongs to no known family (M-P4 closing etc.).
// Must be SYSTEM -- falling back to NONE would route it into the control plane as a user command, polluting
// the system-message and user-command paths with each other.
TEST(IpcCtl, ReservedNamespaceFallsBackToSystemNotNone) {
    EXPECT_EQ(classify("{\"qzjs\":1,\"closing\":1}"), QZ_IPC_CTL_SYSTEM);
    EXPECT_EQ(classify("{\"qzjs\":1}"), QZ_IPC_CTL_SYSTEM);
    EXPECT_EQ(classify("{\"qzjs\":42,\"brand-new\":true}"), QZ_IPC_CTL_SYSTEM);
}

// ready wins over other system keys in the same frame (order is priority: the handshake comes before everything).
TEST(IpcCtl, ReadyWinsOverOtherSystemKeys) {
    int v = 0;
    EXPECT_EQ(classify("{\"qzjs\":1,\"ready\":1,\"ping\":5}", &v),
              QZ_IPC_CTL_READY);
    EXPECT_EQ(v, 1);
}

// Non-reserved namespace = the user command surface, always NONE.
TEST(IpcCtl, UserCommandsAreNone) {
    EXPECT_EQ(classify("{\"cmd\":\"eval\",\"code\":\"2+2\"}"), QZ_IPC_CTL_NONE);
    EXPECT_EQ(classify("{\"op\":\"metrics\"}"), QZ_IPC_CTL_NONE);
    EXPECT_EQ(classify("{}"), QZ_IPC_CTL_NONE);
    // qzjs present but not numeric -> not the reserved namespace (the type predicate is "numeric").
    EXPECT_EQ(classify("{\"qzjs\":\"1\",\"ready\":1}"), QZ_IPC_CTL_NONE);
    // a nested qzjs is not a top-level key.
    EXPECT_EQ(classify("{\"cmd\":\"x\",\"nested\":{\"qzjs\":1}}"),
              QZ_IPC_CTL_NONE);
}

// Degenerate input: empty, NULL, non-JSON and oversized (> the 256B stack buffer) all classify as NONE instead of crashing.
TEST(IpcCtl, DegenerateInputIsNoneNotCrash) {
    int v = 0;
    EXPECT_EQ(qz_ipc_ctl_classify(nullptr, 0, &v), QZ_IPC_CTL_NONE);
    EXPECT_EQ(classify("", &v), QZ_IPC_CTL_NONE);
    EXPECT_EQ(classify("not json at all", &v), QZ_IPC_CTL_NONE);
    EXPECT_EQ(classify("{\"qzjs\":1,", &v), QZ_IPC_CTL_NONE);

    // Oversized: classify bails out early with NONE (never touching the stack buffer), so rt_main also will not swallow it as a
    // system message -- an oversized payload takes the user command path, not a black hole.
    std::string big = "{\"qzjs\":1,\"pad\":\"";
    big.append(512, 'x');
    big += "\"}";
    EXPECT_GT(big.size(), 256u);
    EXPECT_EQ(classify(big.c_str()), QZ_IPC_CTL_NONE);
}

// The payload is not necessarily NUL-terminated (rt_main passes a zero-copy slice of rbuf) -- read by (bytes, len),
// and only len bytes.
TEST(IpcCtl, ReadsExactlyLenBytesFromNonNulTerminatedBuffer) {
    // {"qzjs":1,"ready":1} is exactly 20 bytes; trailing garbage must not enter parsing.
    const char raw[] = "{\"qzjs\":1,\"ready\":1}TRAILING-GARBAGE";
    int v = 0;
    EXPECT_EQ(qz_ipc_ctl_classify(reinterpret_cast<const uint8_t *>(raw), 20, &v),
              QZ_IPC_CTL_READY);
    EXPECT_EQ(v, 1);
    // Truncated to 18 bytes (missing "1}") -> incomplete JSON -> NONE. Proves it reads by len,
    // not "read until NUL" swallowing the garbage after it.
    v = 0;
    EXPECT_EQ(qz_ipc_ctl_classify(reinterpret_cast<const uint8_t *>(raw), 18, &v),
              QZ_IPC_CTL_NONE);
}

}  // namespace
