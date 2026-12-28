// test_host.h -- test stub for the new host contract (for gtest).
// M-P7: the library never calls host functions -- outgoing messages are consumed
// from the mailbox via qz_recv_message, and the shim pulls mailbox messages into a
// local FIFO (a single-threaded test host = naturally a single consumer, lock-free).
#pragma once
#include "qzjs/qzjs.h"
#ifdef QZ_USE_MOCK_LIBUV
#include "base/qz_rt.h"
#endif
#include "mock_libuv.h"
#include <gtest/gtest.h>
#include <string>
#include <deque>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <atomic>

// C string -> JSON string literal (escaping backslashes, quotes, control characters).
static inline std::string JSON_string(const char *s) {
    std::string out = "\"";
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"':  out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                snprintf(buf, sizeof buf, "\\u%04x", c);
                out += buf;
            } else {
                out += (char)c;
            }
        }
    }
    out += "\"";
    return out;
}

struct HostCtx {
    qz_t *rt = nullptr;
    std::deque<std::string> inbox;   /* local FIFO drained from the mailbox (single-threaded host, lock-free) */
    long replies = 0;                /* cumulative number of messages received */
    int eval_id = 0;                 /* incrementing eval request id, used to pair responses */
};

// Drain the mailbox into the local inbox (single consumer); with timeout_ms > 0, wait at most that long for the first one.
static inline void host_fill(HostCtx *h, int timeout_ms = 0) {
    for (;;) {
        char *json = nullptr; size_t len = 0;
        if (qz_recv_message(h->rt, &json, &len, timeout_ms) != 0) return;
        h->inbox.emplace_back(json, len);
        qz_free_message(json);
        h->replies++;
        timeout_ms = 0;   /* first one arrived -> drain the rest without waiting */
    }
}

// Standard test bootstrap script: onmessage command channel (eval/echo).
// Uses indirect eval ((0, eval)(...)) to evaluate in global scope: a direct eval
// confines top-level var declarations to the onmessage function scope, and the
// next message loses them -- state across evals (globals written by setup in async
// tests and read by poll) must live on globalThis.
static const char *kTestBootstrap = R"JS(
globalThis.onmessage = function (e) {
  var d = e.data;
  if (d && d.cmd === 'eval') {
    try { postMessage({ok: true, id: d.id, v: JSON.stringify((0, eval)(d.code))}); }
    catch (err) { postMessage({ok: false, id: d.id, e: String(err)}); }
  } else if (d && d.cmd === 'echo') {
    postMessage(d.data);
  }
};
)JS";

/* White-box test hook: re-expose the internal pal object as __native__ for
 * bridge-level gtests that intentionally patch native primitives. Production
 * runtimes do not expose __native__. */
static inline void host_test_install_internal_pal(HostCtx *h) {
#ifdef QZ_USE_MOCK_LIBUV
    if (!h || !h->rt) return;
    JSContext *ctx = qz_get_active_jsctx(h->rt);
    if (!ctx) return;
    JSValue pal = qz_ctx_get_pal_obj(ctx);
    if (JS_IsUndefined(pal) || JS_IsException(pal)) return;
    JSValue g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__native__", JS_DupValue(ctx, pal));
    JS_FreeValue(ctx, g);
    qz_test_expose_internal(ctx);
#endif
}

static inline HostCtx *host_create(const char *script = kTestBootstrap) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = script;
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    host_test_install_internal_pal(h);
    return h;
}

// Create a runtime with a deterministic random seed (qz_config_t.random_seed; 0 = clock seeding).
// Used for "same seed -> bit-identical output" reproducibility assertions (constraint 3, random source).
static inline HostCtx *host_create_seeded(uint64_t seed, const char *script = kTestBootstrap) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = script;
    cfg.random_seed = seed;
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    host_test_install_internal_pal(h);
    return h;
}

// Create a runtime with a heap hard limit (qz_config_t.memory_limit; 0 = unlimited). Used to verify
// JS_SetMemoryLimit plumbing and enforcement (constraint 3, memory limit).
static inline HostCtx *host_create_limited(size_t limit, const char *script = kTestBootstrap) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = script;
    cfg.memory_limit = limit;
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    host_test_install_internal_pal(h);
    return h;
}

// Create a runtime with an explicit navigator.hardwareConcurrency value.
static inline HostCtx *host_create_hardware(unsigned value, const char *script = kTestBootstrap) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = script;
    cfg.hardware_concurrency = value;
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    host_test_install_internal_pal(h);
    return h;
}

// Create a strict runtime (no fs access) to verify strict-mode snapshots.
static inline HostCtx *host_create_strict_bare(const char *script = kTestBootstrap) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = script;
    cfg.strict_mode = 1;
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    host_test_install_internal_pal(h);
    return h;
}

static inline void host_destroy(HostCtx *h) {
    if (!h) return;
    qz_destroy(h->rt);
    delete h;
}

// Short per-eval timeout: host_poll_until* should keep retrying until the total budget runs out rather
// than being dragged down by one slow eval -- under Debug and heavy load the qzjs thread may take
// seconds to process a 1MB compress/decompress message queue, and a 5s single wait would degrade poll
// to one-shot. The value is 3000ms: a 1MB round trip's compression/decompression happens on the C side
// and the round trip is verified with nativeBytesEqual (memcmp), so a single eval is ~0.2-0.5s in
// Debug; 3000ms completes in one shot without extra retries; under heavy load a timeout is self-healed
// by retrying. A leftover eval response after a timeout is cleaned up by host_wait_msg, and the next
// eval retries from a clean state.
#define HOST_POLL_SINGLE_MS 3000

// Wait until the host receives a message; return true and write the content into out. False if none arrives within timeout_ms.
static inline bool host_wait_msg(HostCtx *h, std::string *out, int timeout_ms = 5000) {
    // Local FIFO empty -> drain the mailbox (poll semantics live inside recv: wait at most timeout_ms for the first).
    if (h->inbox.empty()) host_fill(h, timeout_ms);
    if (!h->inbox.empty()) {
        *out = std::move(h->inbox.front());
        h->inbox.pop_front();
        return true;
    }
    /* Timeout: drop piled-up eval response leftovers so the next eval does not pop an
     * old response and get out of sync (after one eval times out, its response arrives
     * later and stays in the inbox, polluting the "send one / wait one" pairing of every
     * following host_eval). Only eval responses are cleared
     * ({"ok":...} / {"type":"error...}), keeping worker/async callback messages so
     * other tests' async messages are not mistakenly deleted. */
    host_fill(h, 0);
    while (!h->inbox.empty()) {
        const std::string &f = h->inbox.front();
        if (f.compare(0, 6, "{\"ok\":") == 0 || f.compare(0, 16, "{\"type\":\"error") == 0)
            h->inbox.pop_front();
        else break;
    }
    return false;
}

// Have the host evaluate against qzjs (through the command channel); returns the raw JSON {ok, v|e}.
static inline bool host_eval(HostCtx *h, const char *code, std::string *out, int timeout_ms = 5000) {
    int id = ++h->eval_id;
    std::string payload = std::string("{\"cmd\":\"eval\",\"id\":") + std::to_string(id) +
                          ",\"code\":" + JSON_string(code) + "}";
    EXPECT_EQ(0, qz_post_message(h->rt, payload.data(), payload.size()));
    std::string key = "\"id\":" + std::to_string(id);
    for (;;) {
        std::string raw;
        if (!host_wait_msg(h, &raw, timeout_ms)) return false;
        if (raw.compare(0, 6, "{\"ok\":") != 0) {
            /* non-eval response (echo/worker etc.): return as-is, preserving old behavior */
            *out = std::move(raw);
            return true;
        }
        if (raw.find(key) != std::string::npos) {
            *out = std::move(raw);
            return true;
        }
        /* stale eval response (a previously timed-out eval arriving late): id mismatch, drop and retry */
    }
}

/* -- CTL-0 control-plane helpers --
 * Receipts reach the inbox through the mailbox (marked with a top-level "ctl":true),
 * separated from ordinary postMessage output. While waiting, non-ctl receipts (eval
 * responses etc.) are skipped and pairing is done by correl. */

// Send a control command. Returns 0 on success, -1 on failure (OFF mode etc.).
static inline int host_control(HostCtx *h, const std::string &json) {
    return qz_control(h->rt, json.data(), json.size());
}

// Wait for the control receipt matching correl; skips non-ctl messages and receipts with a different correl.
// Returns true and writes the receipt JSON; false if it does not arrive within timeout.
/* CLOCK_MONOTONIC millisecond clock: the poll budget is accounted in real elapsed time. Before,
 * "one eval timeout could burn 3s of real time while accounting only 25ms of budget", so a nominal
 * 5s budget could balloon into ~200 retries x 3s ~ 10 minutes -- the "single-run occasional hang >120s"
 * recorded in brain. */
static inline long long mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static inline bool host_wait_ctl(HostCtx *h, const char *correl,
                                 std::string *out, int timeout_ms = 5000) {
    std::string key = std::string("\"correl\":\"") + correl + "\"";
    long long deadline = mono_ms() + timeout_ms;
    std::deque<std::string> skip;
    for (;;) {
        int remain = (int)(deadline - mono_ms());
        if (remain <= 0) {
            /* timeout: put the skipped messages back into the inbox so later tests are not polluted */
            for (auto it = skip.rbegin(); it != skip.rend(); ++it)
                h->inbox.push_front(*it);
            return false;
        }
        std::string raw;
        if (!host_wait_msg(h, &raw, remain)) {
            for (auto it = skip.rbegin(); it != skip.rend(); ++it)
                h->inbox.push_front(*it);
            return false;
        }
        if (raw.compare(0, 11, "{\"ctl\":true") == 0) {
            if (correl == nullptr || raw.find(key) != std::string::npos) {
                *out = std::move(raw);
                return true;
            }
            skip.push_back(std::move(raw));   /* receipt of another command: stash it */
            continue;
        }
        /* non-ctl message (JS onmessage output): stash it and keep the wait loop going */
        skip.push_back(std::move(raw));
    }
}

// Build the eval command JSON (ctx_id defaults).
static inline std::string ctl_eval_json(const char *correl, const char *script,
                                        int timeout_ms = 0) {
    std::string s = "{\"op\":\"eval\",\"correl\":\"";
    s += correl;
    s += "\",\"script\":";
    s += JSON_string(script);
    if (timeout_ms > 0) {
        s += ",\"timeout_ms\":";
        s += std::to_string(timeout_ms);
    }
    s += "}";
    return s;
}


// Poll until the eval result contains expected_substring. Every host_eval runs one loop round and
// flushes microtasks, so async results (promise/timer/storage) are visible on the next eval.
// On each miss, sleep 25ms and then charge 25ms of budget: this makes timeout_ms correspond to real
// time; otherwise one poll round costs only ~0.1ms of real time and a 100ms timer would exhaust the
// budget before ever firing.
// Returns true and writes the last eval result into out; false if not satisfied within timeout_ms.
static inline void host_poll_sleep(void) {
    struct timespec ts = {0, 25 * 1000000L};
    nanosleep(&ts, NULL);
}


static inline bool host_poll_until(HostCtx *h, const char *expr,
                                   const char *expected_substring,
                                   std::string *out, int timeout_ms = 5000) {
    const long long deadline = mono_ms() + timeout_ms;
    std::string last;
    while (mono_ms() < deadline) {
        long long remain = deadline - mono_ms();
        int single = remain > HOST_POLL_SINGLE_MS ? HOST_POLL_SINGLE_MS : (int)remain;
        if (!host_eval(h, expr, &last, single)) {
            /* One eval timed out/failed: the qzjs thread is busy (long message queue) or eval read
             * an intermediate state. The leftover response has been cleaned by host_wait_msg; sleep
             * briefly and retry. The budget is charged in real time: seconds burned by a timeout are
             * deducted, no longer amplified. */
            host_poll_sleep();
            continue;
        }
        if (last.find(expected_substring) != std::string::npos) {
            *out = last;
            return true;
        }
        host_poll_sleep();
    }
    *out = last;
    return false;
}

// Decode the content of a JSON string literal (including the surrounding quotes,
// e.g. "\"abc\"" or "{\"a\":1}"); false if malformed. Only BMP \uXXXX is handled.
static inline bool json_unescape(const std::string &s, std::string *out) {
    if (s.size() < 2 || s.front() != '"' || s.back() != '"') return false;
    std::string r;
    for (size_t i = 1; i + 1 < s.size(); i++) {
        char c = s[i];
        if (c != '\\') { r += c; continue; }
        if (i + 1 >= s.size()) return false;
        char e = s[++i];
        switch (e) {
        case 'n': r += '\n'; break;
        case 'r': r += '\r'; break;
        case 't': r += '\t'; break;
        case 'b': r += '\b'; break;
        case 'f': r += '\f'; break;
        case '/': r += '/'; break;
        case '"': r += '"'; break;
        case '\\': r += '\\'; break;
        case 'u': {
            if (i + 4 >= s.size()) return false;
            unsigned cp = 0;
            for (int k = 1; k <= 4; k++) {
                char h = s[i + k];
                cp <<= 4;
                cp |= (h >= '0' && h <= '9') ? (unsigned)(h - '0') :
                      (h >= 'a' && h <= 'f') ? (unsigned)(h - 'a' + 10) :
                      (h >= 'A' && h <= 'F') ? (unsigned)(h - 'A' + 10) : 0;
            }
            i += 4;
            if (cp < 0x80) r += (char)cp;
            else if (cp < 0x800) {
                r += (char)(0xC0 | (cp >> 6));
                r += (char)(0x80 | (cp & 0x3F));
            } else {
                r += (char)(0xE0 | (cp >> 12));
                r += (char)(0x80 | ((cp >> 6) & 0x3F));
                r += (char)(0x80 | (cp & 0x3F));
            }
            break;
        }
        default: return false;   /* unknown escape */
        }
    }
    *out = r;
    return true;
}

// Parse host_eval's raw JSON response and decode the v field into out as plain text.
// The v field is a JSON.stringify-encoded string (the bootstrap stringifies once, the
// bridge layer escapes it again when serializing), so strings/objects need two decodes:
//   number/boolean -> bare value ("3", "true");
//   string -> e.g. "\"aGVsbG8=\"" decodes to aGVsbG8=;
//   object -> e.g. "\"{\\\"status\\\":200}\"" decodes to {"status":200}.
// Returns false on ok:false or no v field.
static inline bool host_value(HostCtx *h, const char *code, std::string *out,
                              int timeout_ms = 5000) {
    std::string raw;
    if (!host_eval(h, code, &raw, timeout_ms)) return false;
    size_t p = raw.find("\"v\":");
    if (p == std::string::npos) return false;
    p += 4;   /* skip "v": */
    if (p >= raw.size()) return false;
    if (raw[p] != '"') {
        /* bare value: number/true/false/null, read up to the next , or } */
        size_t e = raw.find_first_of(",}", p);
        *out = raw.substr(p, (e == std::string::npos ? raw.size() : e) - p);
        return true;
    }
    /* quoted: collect the complete JSON string literal (handle escapes, find the matching closing quote) */
    std::string lit;
    lit += raw[p++];
    bool in_esc = false;
    for (; p < raw.size(); p++) {
        char c = raw[p];
        lit += c;
        if (in_esc) { in_esc = false; continue; }
        if (c == '\\') { in_esc = true; continue; }
        if (c == '"') break;   /* closing quote */
    }
    std::string t;
    if (!json_unescape(lit, &t)) return false;
    /* after one decode it is still a quoted JSON string (the underlying value is a string/object), decode again */
    if (!t.empty() && t.front() == '"' && t.back() == '"') {
        std::string t2;
        if (json_unescape(t, &t2)) { *out = t2; return true; }
    }
    *out = t;
    return true;
}

// Poll until the eval result (the decoded v value) contains expected_substring.
// The budget is accounted in real time, same as host_poll_until.
static inline bool host_poll_until_value(HostCtx *h, const char *expr,
                                         const char *expected_substring,
                                         std::string *out, int timeout_ms = 5000) {
    const long long deadline = mono_ms() + timeout_ms;
    std::string last;
    while (mono_ms() < deadline) {
        long long remain = deadline - mono_ms();
        int single = remain > HOST_POLL_SINGLE_MS ? HOST_POLL_SINGLE_MS : (int)remain;
        if (!host_value(h, expr, &last, single)) {
            /* same as host_poll_until: the budget is charged in real time, timeouts are not amplified. */
            host_poll_sleep();
            continue;
        }
        if (last.find(expected_substring) != std::string::npos) {
            *out = last;
            return true;
        }
        host_poll_sleep();
    }
    *out = last;
    return false;
}

// Whole-file read/write: shared by tests reading artifacts and state snapshots and writing tampered
// copies, avoiding repeated fopen/fread/fclose boilerplate in every file (single source of truth). A
// write failure covers "open failed / short write / close did not exit cleanly"; a read failure covers
// "open failed / read error". The concrete errno is presented with the path by the caller's assertion
// message (the helper does not print, to avoid duplicating gtest assertions).
static inline bool host_read_file(const std::string &path, std::string *out_bytes) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    out_bytes->clear();
    char chunk[4096];
    size_t got;
    while ((got = fread(chunk, 1, sizeof(chunk), f)) > 0) out_bytes->append(chunk, got);
    const bool read_failed = ferror(f) != 0;
    fclose(f);
    return !read_failed;
}

static inline bool host_write_file(const std::string &path, const std::string &bytes) {
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const size_t written = fwrite(bytes.data(), 1, bytes.size(), f);
    const bool closed_cleanly = fclose(f) == 0;
    return written == bytes.size() && closed_cleanly;
}
