// test_ctl_route_gtest.cpp -- CTL-1 envelope CONTROL tree routing test
//
// Covers: per-hop relative addressing decisions (local hit / up / down a slot / drop invalid), request and
// reply hop paths in a three-level tree (host 0 -> main RT 1 -> worker K), the envelope codec's byte-exact
// payload passthrough (correl travels with the payload), target field extraction from the command JSON,
// inbound drop in the OFF setting, and the command really being dispatched and executed on a local hit.
// Cross-process end-to-end on a real process tree is covered by test/test_ctl_e2e.sh (control-plane-design
// §6 CTL-1/CTL-2 verification gate).
#include "test_host.h"
#include "ipc/ipc_envelope.h"
#include <cstring>

/* -- 1. routing decisions (pure function, no side effects) -- */

TEST(ctl_route, decide_local_when_target_is_self) {
    /* target == this node's slot id -> local hit (into msgq for dispatch). */
    EXPECT_EQ(QZ_CTL_ROUTE_LOCAL, qz_ctl_route_decide(1, 1));   /* main RT */
    EXPECT_EQ(QZ_CTL_ROUTE_LOCAL, qz_ctl_route_decide(5, 5));   /* worker */
    EXPECT_EQ(QZ_CTL_ROUTE_LOCAL, qz_ctl_route_decide(0, 0));   /* host */
}

TEST(ctl_route, decide_up_for_rootward_targets) {
    /* 0/1 and not local -> go up toward the root (parent/host). */
    EXPECT_EQ(QZ_CTL_ROUTE_UP, qz_ctl_route_decide(1, 0));
    EXPECT_EQ(QZ_CTL_ROUTE_UP, qz_ctl_route_decide(5, 0));
    EXPECT_EQ(QZ_CTL_ROUTE_UP, qz_ctl_route_decide(5, 1));
    EXPECT_EQ(QZ_CTL_ROUTE_UP, qz_ctl_route_decide(7, 1));
}

TEST(ctl_route, decide_down_for_child_slot) {
    /* >1 and not local -> go down to the local child slot (no multi-hop path encoding: single-hop relative address). */
    EXPECT_EQ(QZ_CTL_ROUTE_DOWN, qz_ctl_route_decide(1, 2));
    EXPECT_EQ(QZ_CTL_ROUTE_DOWN, qz_ctl_route_decide(1, 5));
    EXPECT_EQ(QZ_CTL_ROUTE_DOWN, qz_ctl_route_decide(3, 9));
}

TEST(ctl_route, decide_drop_for_invalid_target) {
    /* Negative target: no such address (§4.3 explicitly does not do -1 broadcast). */
    EXPECT_EQ(QZ_CTL_ROUTE_DROP, qz_ctl_route_decide(1, -1));
    EXPECT_EQ(QZ_CTL_ROUTE_DROP, qz_ctl_route_decide(5, -3));
}

/* -- 2. per-hop path through a three-level tree (host -> main RT -> worker) -- */

TEST(ctl_route, three_level_request_reaches_worker_slot) {
    /* The host fills target=5: under single-hop relative semantics that means "child slot 5 of the receiver (the main RT)".
     * The main RT routes down (target stays 5) and the worker (slot id 5) hits itself. */
    const int32_t t = 5;
    EXPECT_EQ(QZ_CTL_ROUTE_DOWN, qz_ctl_route_decide(1, t));
    EXPECT_EQ(QZ_CTL_ROUTE_LOCAL, qz_ctl_route_decide(5, t));
}

TEST(ctl_route, three_level_reply_hops_back_to_host) {
    /* The worker's reply target = the command's source address (host 0) -> the main RT keeps going up ->
     * the host (id 0) hits locally and gets it back via message_cb. */
    EXPECT_EQ(QZ_CTL_ROUTE_UP, qz_ctl_route_decide(5, 0));
    EXPECT_EQ(QZ_CTL_ROUTE_LOCAL, qz_ctl_route_decide(0, 0));
}

TEST(ctl_route, reply_to_parent_when_request_came_from_mainrt) {
    /* Command source=1 (issued from inside the main RT) -> the worker's reply has target=1 and the main RT consumes it locally. */
    EXPECT_EQ(QZ_CTL_ROUTE_UP, qz_ctl_route_decide(5, 1));
    EXPECT_EQ(QZ_CTL_ROUTE_LOCAL, qz_ctl_route_decide(1, 1));
}

/* -- 3. envelope codec: the header is rewritten per hop, the payload bytes stay untouched -- */

TEST(ctl_route, envelope_roundtrip_preserves_headers_and_payload) {
    const char *cmd = "{\"op\":\"metrics\",\"correl\":\"c42\",\"target\":5}";
    uint32_t len = (uint32_t)strlen(cmd);
    uint8_t buf[256];
    size_t n = ipc_envelope_encode(buf, sizeof buf, 0, 5, IPC_ENV_KIND_CONTROL,
                                   0 /* corr */,
                                   (const uint8_t *)cmd, len);
    ASSERT_EQ(IPC_ENVELOPE_ENCODED_SIZE(len), n);
    ipc_envelope_view_t v;
    ASSERT_EQ(0, ipc_envelope_decode(buf, n, &v));
    EXPECT_EQ(0, v.source);
    EXPECT_EQ(5, v.target);
    EXPECT_EQ(IPC_ENV_KIND_CONTROL, v.kind);
    ASSERT_EQ(len, v.payload_len);
    EXPECT_EQ(0, memcmp(v.payload, cmd, len));   /* correl passes through verbatim with the payload */
}

/* -- 4. extracting the addressing field from the command JSON (C layer, no JSContext) -- */

TEST(ctl_route, cmd_target_field_defaults_to_self) {
    const char *with_t = "{\"op\":\"metrics\",\"target\":7}";
    EXPECT_EQ(7, qz_ctl_cmd_target(with_t, strlen(with_t)));
    const char *without = "{\"op\":\"metrics\",\"correl\":\"x\"}";
    EXPECT_EQ(1, qz_ctl_cmd_target(without, strlen(without)));  /* default 1 = main RT */
    const char *bad = "{not json";
    EXPECT_EQ(1, qz_ctl_cmd_target(bad, strlen(bad)));
}

/* -- 5. OFF setting: inbound envelope CONTROL commands are dropped (§4.1) -- */

static HostCtx *host_create_ctl_plane(int plane) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kTestBootstrap;
    cfg.control_plane = plane;
    h->rt = qz_create(&cfg);
    if (!h->rt) {
        delete h;
        return nullptr;
    }
    return h;
}

TEST(ctl_route, off_plane_drops_inbound_envelope) {
    HostCtx *h = host_create_ctl_plane(QZ_CONTROL_OFF);
    ASSERT_NE(nullptr, h);
    const char *cmd = "{\"op\":\"metrics\",\"correl\":\"off-1\"}";
    EXPECT_EQ(-1, qz_control_route(h->rt, 1, 0, 1,
                                     (const uint8_t *)cmd,
                                     (uint32_t)strlen(cmd)));
    host_destroy(h);
}

/* -- 6. local hit: the command really is dispatched and executed -- */

TEST(ctl_route, local_hit_dispatches_command) {
    HostCtx *h = host_create_ctl_plane(QZ_CONTROL_IN_PROC);
    ASSERT_NE(nullptr, h);
    /* target == local (main RT slot 1) -> into msgq (flags=CONTROL) -> the wake dispatch point
     * dispatches it. The postMessage side effect of eval is visible via message_cb, proving the command really
     * executed (not merely enqueued). */
    const char *cmd =
        "{\"op\":\"eval\",\"correl\":\"ctl-1\","
        "\"script\":\"postMessage(\\\"ctl-route-hit\\\")\"}";
    EXPECT_EQ(0, qz_control_route(h->rt, 1, 0, 1,
                                    (const uint8_t *)cmd,
                                    (uint32_t)strlen(cmd)));

    bool seen = false;
    for (int i = 0; i < 100 && !seen; i++) {
        std::string raw;
        if (!host_wait_msg(h, &raw, 100)) continue;
        if (raw.find("ctl-route-hit") != std::string::npos) seen = true;
    }
    EXPECT_TRUE(seen);
    host_destroy(h);
}

/* -- 7. §8.2 path-chain addressing: first-hop extraction (used by the host when building the envelope; N-P3) --
 * When the command JSON carries target_path, the envelope target must be the first path element (a direct child slot of the root) --
 * later hops are rewritten by qz_control_route according to each node's own depth. Without target_path it keeps
 * the old single-hop relative semantics, so flat topologies need no changes. */

TEST(ctl_route, cmd_target_prefers_target_path_head) {
    const char *cmd =
        "{\"op\":\"eval\",\"correl\":\"c1\",\"target\":1,"
        "\"target_path\":[1001,1002],\"script\":\"1\"}";
    EXPECT_EQ(1001, qz_ctl_cmd_target(cmd, strlen(cmd)));
}

TEST(ctl_route, cmd_target_falls_back_to_scalar_target) {
    const char *with_t = "{\"op\":\"eval\",\"target\":7}";
    EXPECT_EQ(7, qz_ctl_cmd_target(with_t, strlen(with_t)));
    const char *no_t = "{\"op\":\"metrics\"}";
    EXPECT_EQ(1, qz_ctl_cmd_target(no_t, strlen(no_t)));   /* default = main RT */
    EXPECT_EQ(1, qz_ctl_cmd_target(nullptr, 0));
}
