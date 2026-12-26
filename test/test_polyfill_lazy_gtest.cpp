// test_polyfill_lazy_gtest.cpp -- polyfill lazy-loading transparency contract (P0 mechanism verification)
//
// Covers the "consumer-invisible contract" of lazily loaded modules (design doc §2.5):
//   1. Property visibility: before first access, `name in globalThis` / typeof / Object.keys /
//      getOwnPropertyNames all include the name (enumerable:true), and the descriptor is a
//      configurable+enumerable accessor -- no "property missing" intermediate state.
//   2. After first access: the property degrades to a data property, with writable/enumerable/
//      configurable matching eager installation bit for bit; further access triggers no side
//      effects (stable identity, constant reference).
//   3. Delete semantics: after delete the property is gone and does not come back.
//   4. Host object sub-properties (qzjs.fs / qzjs.storage): the host object is an eager empty
//      shell, sub-properties become accessors, and `in` / keys semantics match eager.
//   5. Surface equivalence: expected descriptor/typeof table vs actual lazy values -- the diff must be empty.
//
// Each TEST_F uses an independent runtime (host_create/host_destroy) to avoid state leaking across tests.
#include "test_host.h"
#include <cstring>
#include <string>

namespace {

class PolyfillLazyTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;

    void SetUp() override {
        h = host_create();
        ASSERT_NE(nullptr, h);
    }
    void TearDown() override { host_destroy(h); }
};

// Two-step "before/after access" probe of a global name:
//   pre:  in / keys / getOwnPropertyNames / is accessor (get, no value) /
//         enumerable / configurable
//   post: typeof (triggers setup once) / is data property / writable / enumerable /
//         configurable / stable identity (two reads give the same reference)
const char *kProbeGlobal = R"JS((function () {
  function probe(name) {
    var pre = {
      in: (name in globalThis),
      keys: (Object.keys(globalThis).indexOf(name) >= 0),
      own: (Object.getOwnPropertyNames(globalThis).indexOf(name) >= 0),
      acc: (function () {
        var d = Object.getOwnPropertyDescriptor(globalThis, name);
        return !!(d && typeof d.get === 'function' && !('value' in d));
      })(),
      enumable: (function () {
        var d = Object.getOwnPropertyDescriptor(globalThis, name);
        return !!(d && d.enumerable);
      })(),
      conf: (function () {
        var d = Object.getOwnPropertyDescriptor(globalThis, name);
        return !!(d && d.configurable);
      })()
    };
    var t = typeof globalThis[name];
    var d1 = Object.getOwnPropertyDescriptor(globalThis, name);
    var post = {
      typeof: t,
      data: !!(d1 && ('value' in d1) && !d1.get),
      writable: !!(d1 && d1.writable),
      enumable: !!(d1 && d1.enumerable),
      conf: !!(d1 && d1.configurable),
      identity: (globalThis[name] === globalThis[name])
    };
    return { pre: pre, post: post };
  }
  return JSON.stringify(probe('__N'));
})())JS";

// Host object sub-property probe (qzjs.fs / qzjs.storage):
//   the host object is an eager data property; a sub-property is an accessor pre and a data property post.
const char *kProbeProp = R"JS((function () {
  function probe(hostName, propName) {
    var host = globalThis[hostName];
    var pre = {
      hostData: (function () {
        var d = Object.getOwnPropertyDescriptor(globalThis, hostName);
        return !!(d && ('value' in d) && !d.get && d.writable && d.enumerable && d.configurable);
      })(),
      in: (propName in host),
      keys: (Object.keys(host).indexOf(propName) >= 0),
      own: (Object.getOwnPropertyNames(host).indexOf(propName) >= 0),
      acc: (function () {
        var d = Object.getOwnPropertyDescriptor(host, propName);
        return !!(d && typeof d.get === 'function' && !('value' in d));
      })(),
      enumable: (function () {
        var d = Object.getOwnPropertyDescriptor(host, propName);
        return !!(d && d.enumerable);
      })(),
      conf: (function () {
        var d = Object.getOwnPropertyDescriptor(host, propName);
        return !!(d && d.configurable);
      })()
    };
    var v = host[propName];
    var d1 = Object.getOwnPropertyDescriptor(host, propName);
    var post = {
      typeof: typeof v,
      data: !!(d1 && ('value' in d1) && !d1.get),
      writable: !!(d1 && d1.writable),
      enumable: !!(d1 && d1.enumerable),
      conf: !!(d1 && d1.configurable),
      identity: (host[propName] === host[propName])
    };
    return { pre: pre, post: post };
  }
  return JSON.stringify(probe('qzjs', '__P'));
})())JS";

// Surface-equivalence expectation table: the eager baseline descriptor/typeof of each lazy API.
// Compared item by item after the lazy build (the diff must be empty). writable/enumerable/
// configurable match each setup's plain assignment (all true; P1 specials like localStorage are covered separately).
const char *kSurfaceTable = R"JS((function () {
  var expect = {
    BroadcastChannel: { writable: true, enumerable: true, configurable: true, typeof: 'function' },
    URLPattern:       { writable: true, enumerable: true, configurable: true, typeof: 'function' },
    Cache:            { writable: true, enumerable: true, configurable: true, typeof: 'function' },
    CacheStorage:     { writable: true, enumerable: true, configurable: true, typeof: 'function' },
    caches:           { writable: true, enumerable: true, configurable: true, typeof: 'object' }
  };
  var diffs = [];
  var names = Object.keys(expect);
  for (var i = 0; i < names.length; i++) {
    var n = names[i];
    void globalThis[n];            /* first access triggers setup */
    var d = Object.getOwnPropertyDescriptor(globalThis, n);
    if (!d || ('value' in d) === false || d.get) { diffs.push(n + ':not-data'); continue; }
    if (d.writable !== expect[n].writable) diffs.push(n + ':writable');
    if (d.enumerable !== expect[n].enumerable) diffs.push(n + ':enumerable');
    if (d.configurable !== expect[n].configurable) diffs.push(n + ':configurable');
    if (typeof globalThis[n] !== expect[n].typeof) diffs.push(n + ':typeof=' + typeof globalThis[n]);
  }
  return JSON.stringify({ diffs: diffs });
})())JS";

// Delete semantics: gone after delete and does not come back.
const char *kDeleteSemantics = R"JS((function () {
  function del(name) {
    void globalThis[name];          /* materialize */
    delete globalThis[name];
    var gone = !(name in globalThis);
    var v1 = globalThis[name];
    var v2 = globalThis[name];
    var noResurrect = (v1 === undefined) && (v2 === undefined);
    return { gone: gone, noResurrect: noResurrect };
  }
  return JSON.stringify({ URLPattern: del('URLPattern'), caches: del('caches') });
})())JS";

// Sub-property delete semantics: gone after delete qzjs.fs and does not come back.
const char *kDeletePropSemantics = R"JS((function () {
  void globalThis.qzjs.fs;
  delete globalThis.qzjs.fs;
  var gone = !('fs' in globalThis.qzjs);
  var v1 = globalThis.qzjs.fs;
  var v2 = globalThis.qzjs.fs;
  return JSON.stringify({ gone: gone, noResurrect: (v1 === undefined) && (v2 === undefined) });
})())JS";

std::string runProbe(HostCtx *h, const char *name) {
    std::string code = std::string(kProbeGlobal);
    std::string::size_type pos;
    while ((pos = code.find("__N")) != std::string::npos) code.replace(pos, 3, name);
    std::string out;
    EXPECT_TRUE(host_value(h, code.c_str(), &out));
    return out;
}

std::string runProbeProp(HostCtx *h, const char *prop) {
    std::string code = std::string(kProbeProp);
    std::string::size_type pos;
    while ((pos = code.find("__P")) != std::string::npos) code.replace(pos, 3, prop);
    std::string out;
    EXPECT_TRUE(host_value(h, code.c_str(), &out));
    return out;
}

bool has(const std::string &s, const char *sub) {
    return s.find(sub) != std::string::npos;
}

// Assert that a probe JSON satisfies: pre = visibility/accessor (in/keys/own/enumerable/configurable)
// and post = data property (writable/enumerable/configurable/identity). The expected typeof is supplied by the caller.
void expectContract(const std::string &v, const char *typeofName,
                    bool isGlobal = true) {
    EXPECT_TRUE(has(v, "\"in\":true"));
    EXPECT_TRUE(has(v, "\"keys\":true"));
    EXPECT_TRUE(has(v, "\"own\":true"));
    EXPECT_TRUE(has(v, "\"acc\":true"));
    EXPECT_TRUE(has(v, "\"enumable\":true"));
    EXPECT_TRUE(has(v, "\"conf\":true"));
    EXPECT_TRUE(has(v, "\"typeof\":"));
    EXPECT_NE(std::string::npos, v.find(typeofName));
    EXPECT_TRUE(has(v, "\"data\":true"));
    EXPECT_TRUE(has(v, "\"writable\":true"));
    EXPECT_TRUE(has(v, "\"identity\":true"));
    (void)isGlobal;
}

} // namespace

// 1. Global name: URLPattern -- visible via in/keys/own + accessor before first access;
//    after first access a data property, descriptor matching bit for bit, stable identity.
TEST_F(PolyfillLazyTest, GlobalNameContractURLPattern) {
    std::string v = runProbe(h, "URLPattern");
    expectContract(v, "\"typeof\":\"function\"");
}

// 2. Global name: BroadcastChannel
TEST_F(PolyfillLazyTest, GlobalNameContractBroadcastChannel) {
    std::string v = runProbe(h, "BroadcastChannel");
    expectContract(v, "\"typeof\":\"function\"");
}

// 3. Global name: CacheStorage
TEST_F(PolyfillLazyTest, GlobalNameContractCacheStorage) {
    std::string v = runProbe(h, "CacheStorage");
    expectContract(v, "\"typeof\":\"function\"");
}

// 4. Global name: caches (an instance object, typeof=object)
TEST_F(PolyfillLazyTest, GlobalNameContractCaches) {
    std::string v = runProbe(h, "caches");
    expectContract(v, "\"typeof\":\"object\"");
}

// 5. Host object sub-property: qzjs.fs (host qzjs eager shell; sub-property accessor->data)
TEST_F(PolyfillLazyTest, HostPropContractFs) {
    std::string v = runProbeProp(h, "fs");
    EXPECT_TRUE(has(v, "\"hostData\":true"));
    EXPECT_TRUE(has(v, "\"in\":true"));
    EXPECT_TRUE(has(v, "\"keys\":true"));
    EXPECT_TRUE(has(v, "\"own\":true"));
    EXPECT_TRUE(has(v, "\"acc\":true"));
    EXPECT_TRUE(has(v, "\"enumable\":true"));
    EXPECT_TRUE(has(v, "\"conf\":true"));
    EXPECT_NE(std::string::npos, v.find("\"typeof\":\"object\""));
    EXPECT_TRUE(has(v, "\"data\":true"));
    EXPECT_TRUE(has(v, "\"writable\":true"));
    EXPECT_TRUE(has(v, "\"identity\":true"));
}

// 6. Host object sub-property: qzjs.storage
TEST_F(PolyfillLazyTest, HostPropContractStorage) {
    std::string v = runProbeProp(h, "storage");
    EXPECT_TRUE(has(v, "\"hostData\":true"));
    EXPECT_TRUE(has(v, "\"in\":true"));
    EXPECT_TRUE(has(v, "\"keys\":true"));
    EXPECT_TRUE(has(v, "\"own\":true"));
    EXPECT_TRUE(has(v, "\"acc\":true"));
    EXPECT_TRUE(has(v, "\"enumable\":true"));
    EXPECT_TRUE(has(v, "\"conf\":true"));
    EXPECT_NE(std::string::npos, v.find("\"typeof\":\"object\""));
    EXPECT_TRUE(has(v, "\"data\":true"));
    EXPECT_TRUE(has(v, "\"writable\":true"));
    EXPECT_TRUE(has(v, "\"identity\":true"));
}

// 7. Surface equivalence: expected descriptor/typeof table vs actual lazy values -- the diff must be empty.
TEST_F(PolyfillLazyTest, SurfaceEquivalence) {
    std::string out;
    ASSERT_TRUE(host_value(h, kSurfaceTable, &out));
    EXPECT_NE(std::string::npos, out.find("\"diffs\":[]"));
}

// 8. Lazy isolation: accessing only URLPattern must not materialize other independent units
//     (BroadcastChannel / caches / qzjs.fs / qzjs.storage) early -- they must still be
//     accessors. Proves the lazy mechanism really is lazy and one unit's setup does not pollute another.
TEST_F(PolyfillLazyTest, LazyIsolation) {
    std::string out;
    ASSERT_TRUE(host_value(h,
        "void globalThis.URLPattern;                        /* only triggers the UP unit */\n"
        "function isAcc(o,p){var d=Object.getOwnPropertyDescriptor(o,p);return !!(d&&typeof d.get==='function'&&!('value' in d));}\n"
        "JSON.stringify({"
        "upData:(function(){var d=Object.getOwnPropertyDescriptor(globalThis,'URLPattern');return !!(d&&('value' in d)&&!d.get);})(),"
        "bcAcc:isAcc(globalThis,'BroadcastChannel'),"
        "cachesAcc:isAcc(globalThis,'caches'),"
        "fsAcc:isAcc(globalThis.qzjs,'fs'),"
        "stAcc:isAcc(globalThis.qzjs,'storage')"
        "})", &out));
    EXPECT_NE(std::string::npos, out.find("\"upData\":true"));
    EXPECT_NE(std::string::npos, out.find("\"bcAcc\":true"));
    EXPECT_NE(std::string::npos, out.find("\"cachesAcc\":true"));
    EXPECT_NE(std::string::npos, out.find("\"fsAcc\":true"));
    EXPECT_NE(std::string::npos, out.find("\"stAcc\":true"));
}

// 9. Delete semantics: delete after materialize -> gone and does not come back (global name).
TEST_F(PolyfillLazyTest, DeleteSemantics) {
    std::string out;
    ASSERT_TRUE(host_value(h, kDeleteSemantics, &out));
    EXPECT_NE(std::string::npos, out.find("\"gone\":true"));
    EXPECT_NE(std::string::npos, out.find("\"noResurrect\":true"));
}

// 10. Delete semantics: delete the sub-property qzjs.fs -> gone and does not come back.
TEST_F(PolyfillLazyTest, DeletePropSemantics) {
    std::string out;
    ASSERT_TRUE(host_value(h, kDeletePropSemantics, &out));
    EXPECT_NE(std::string::npos, out.find("\"gone\":true"));
    EXPECT_NE(std::string::npos, out.find("\"noResurrect\":true"));
}

// 11. Repeated access does not trigger repeated setup: two reads give the same reference (stable
//     identity already asserted by the probe), and after first access the descriptor stays a data property without degrading.
TEST_F(PolyfillLazyTest, RepeatedAccessStable) {
    std::string out;
    ASSERT_TRUE(host_value(h,
        "var a = globalThis.URLPattern;\n"
        "var b = globalThis.URLPattern;\n"
        "var d = Object.getOwnPropertyDescriptor(globalThis, 'URLPattern');\n"
        "JSON.stringify({same: (a === b), data: !!(d && ('value' in d) && !d.get)})", &out));
    EXPECT_NE(std::string::npos, out.find("\"same\":true"));
    EXPECT_NE(std::string::npos, out.find("\"data\":true"));
}

// Cascade assertion 1 (§2.5 bullet 3): first access to navigator.serviceWorker ->
// Worker(W)/MessageChannel(M) materialize as a cascade, each degrading to a data property with
// stable identity -- a cascade triggered by a sub-property getter leaks no intermediate state.
const char *kCascadeSW = R"JS((function () {
  var preSW = Object.getOwnPropertyDescriptor(globalThis.navigator, 'serviceWorker');
  var preAcc = !!(preSW && typeof preSW.get === 'function' && !('value' in preSW));
  var sw1 = globalThis.navigator.serviceWorker;
  var dW = Object.getOwnPropertyDescriptor(globalThis, 'Worker');
  var dM = Object.getOwnPropertyDescriptor(globalThis, 'MessageChannel');
  var dSW = Object.getOwnPropertyDescriptor(globalThis.navigator, 'serviceWorker');
  var sw2 = globalThis.navigator.serviceWorker;
  return JSON.stringify({
    preAcc: preAcc,
    wData: !!(dW && 'value' in dW && !dW.get),
    mData: !!(dM && 'value' in dM && !dM.get),
    swData: !!(dSW && 'value' in dSW && !dSW.get),
    swType: typeof sw1,
    stable: (sw1 === sw2),
    wType: typeof globalThis.Worker,
    mType: typeof globalThis.MessageChannel
  });
})())JS";

// Cascade assertion 2: first access to WebSocket -> CS (CryptoKey/SubtleCrypto/crypto.subtle)
// materializes -- the handshake SHA-1 depends on crypto.subtle, so the cascade must complete before
// the WS surface is ready. setupWebSocket is gated on runtime capability (pal.tcpConnect): with no
// network in the mock-libuv test environment, setup no-ops and returns early, and the WS surface is
// absent just as in eager semantics (the property is gone after first access). So this test only
// asserts the cascade side effect "accessing WS must first materialize CS", not WS itself; the subtle
// type is not asserted either: a SubtleCrypto instance with CRYPTO_EXT ON, undefined with it OFF.
const char *kCascadeWS = R"JS((function () {
  var preSub = Object.getOwnPropertyDescriptor(globalThis.crypto, 'subtle');
  var preAcc = !!(preSub && typeof preSub.get === 'function' && !('value' in preSub));
  var ws1 = globalThis.WebSocket;
  var dWS = Object.getOwnPropertyDescriptor(globalThis, 'WebSocket');
  var dCK = Object.getOwnPropertyDescriptor(globalThis, 'CryptoKey');
  var dST = Object.getOwnPropertyDescriptor(globalThis, 'SubtleCrypto');
  var dSub = Object.getOwnPropertyDescriptor(globalThis.crypto, 'subtle');
  return JSON.stringify({
    preAcc: preAcc,
    wsData: !!(dWS && 'value' in dWS && !dWS.get),
    ckData: !!(dCK && 'value' in dCK && !dCK.get),
    stData: !!(dST && 'value' in dST && !dST.get),
    subData: !!(dSub && 'value' in dSub && !dSub.get),
    wsType: typeof globalThis.WebSocket,
    subtleIn: ('subtle' in globalThis.crypto),
    stable: (globalThis.WebSocket === ws1)
  });
})())JS";

// GRPC-OFF gated surface (QZ_WITH_GRPC=OFF build; this test runs with the OFF variant in ctest):
// under a stub import (empty functions) the lazy registered G unit produces no surface -- the
// grpc/protobuf global names are absent, qzjs.http2 is absent (the qzjs shell has no http2 key);
// the qzjs host and the fs sub-property accessors are unaffected.
const char *kGrpcOffAbsent = R"JS((function () {
  var q = globalThis.qzjs;
  return JSON.stringify({
    grpcAbsent: !('grpc' in globalThis) && !('protobuf' in globalThis),
    http2Absent: !q || (!('http2' in q) && Object.keys(q).indexOf('http2') < 0),
    qzHost: (typeof q === 'object' && q !== null),
    fsIn: !!q && 'fs' in q
  });
})())JS";

// 12. Cascade: navigator.serviceWorker -> Worker/MessageChannel (after the W->M cascade
//     triggered by the sub-property getter, all three surfaces are data properties with stable identity).
TEST_F(PolyfillLazyTest, CascadeServiceWorker) {
    std::string out;
    ASSERT_TRUE(host_value(h, kCascadeSW, &out));
    EXPECT_TRUE(has(out, "\"preAcc\":true")) << out;
    EXPECT_TRUE(has(out, "\"wData\":true")) << out;
    EXPECT_TRUE(has(out, "\"mData\":true")) << out;
    EXPECT_TRUE(has(out, "\"swData\":true")) << out;
    EXPECT_TRUE(has(out, "\"stable\":true")) << out;
    EXPECT_TRUE(has(out, "\"wType\":\"function\"")) << out;
    EXPECT_TRUE(has(out, "\"mType\":\"function\"")) << out;
}

// 13. Cascade: accessing WebSocket -> the CS unit's ensure runs first -- crypto.subtle
//     degrades from accessor to data property with stable identity, and 'subtle' in crypto always holds.
//     The assertions are independent of CRYPTO_EXT: with it ON, subtle is a SubtleCrypto instance and the
//     CryptoKey/SubtleCrypto classes exist; with it OFF, subtle is undefined and the classes are absent
//     (matching eager semantics) -- subData/subtleIn/stable/preAcc hold in both. Under mock-libuv (no
//     pal.tcpConnect) WS itself is absent and not asserted (a real-network build covers it in e2e).
TEST_F(PolyfillLazyTest, CascadeWebSocketCryptoSubtle) {
    std::string out;
    ASSERT_TRUE(host_value(h, kCascadeWS, &out));
    EXPECT_TRUE(has(out, "\"preAcc\":true")) << out;
    EXPECT_TRUE(has(out, "\"subData\":true")) << out;
    EXPECT_TRUE(has(out, "\"subtleIn\":true")) << out;
    EXPECT_TRUE(has(out, "\"stable\":true")) << out;
}

// 14. GRPC-OFF gating: the lazy G unit registers nothing (grpc/protobuf/qzjs.http2 all absent).
// Only holds in a QZ_WITH_GRPC=OFF build (ON by default, hence the compile-time gate).
#if !QZ_WITH_GRPC
TEST_F(PolyfillLazyTest, GrpcOffSurfaceAbsent) {
    std::string out;
    ASSERT_TRUE(host_value(h, kGrpcOffAbsent, &out));
    EXPECT_TRUE(has(out, "\"grpcAbsent\":true")) << out;
    EXPECT_TRUE(has(out, "\"http2Absent\":true")) << out;
    EXPECT_TRUE(has(out, "\"qzHost\":true")) << out;
    EXPECT_TRUE(has(out, "\"fsIn\":true")) << out;
}
#endif

// Setter semantics (§2.5 / lazy.js): assigning to the accessor while lazy -> ensure materializes
// first, then stores (monkey-patching matches eager); the result is a data property with stable
// identity and the override takes effect.
const char *kSetterProbe = R"JS((function () {
  globalThis.URLPattern = function FakePattern() {};
  var d = Object.getOwnPropertyDescriptor(globalThis, 'URLPattern');
  return JSON.stringify({
    data: !!(d && 'value' in d && !d.get),
    writable: !!(d && d.writable),
    fn: (typeof globalThis.URLPattern === 'function'),
    name: globalThis.URLPattern.name,
    stable: (globalThis.URLPattern === globalThis.URLPattern)
  });
})())JS";
// localStorage special surface: after materialize it is a writable:false data property -- a strict
// assignment throws TypeError (matching eager, see defineProperty in local-storage.js).
const char *kLocalStorageProbe = R"JS((function () {
  'use strict';
  var ls = globalThis.localStorage;
  var d = Object.getOwnPropertyDescriptor(globalThis, 'localStorage');
  var err = null;
  try { globalThis.localStorage = {}; } catch (e) { err = e.name; }
  return JSON.stringify({
    data: !!(d && 'value' in d && !d.get),
    writable: !!(d && d.writable),
    err: err,
    lsType: typeof ls
  });
})())JS";

// 15. The setter ensures first, then stores (monkey-patching has the same semantics as eager).
TEST_F(PolyfillLazyTest, SetterMaterializeThenAssign) {
    std::string out;
    ASSERT_TRUE(host_value(h, kSetterProbe, &out));
    EXPECT_TRUE(has(out, "\"data\":true")) << out;
    EXPECT_TRUE(has(out, "\"writable\":true")) << out;
    EXPECT_TRUE(has(out, "\"fn\":true")) << out;
    EXPECT_TRUE(has(out, "\"name\":\"FakePattern\"")) << out;
    EXPECT_TRUE(has(out, "\"stable\":true")) << out;
}

// 16. localStorage non-writable: a strict assignment throws TypeError after materialize.
TEST_F(PolyfillLazyTest, LocalStorageNonWritable) {
    std::string out;
    ASSERT_TRUE(host_value(h, kLocalStorageProbe, &out));
    EXPECT_TRUE(has(out, "\"data\":true")) << out;
    EXPECT_TRUE(has(out, "\"writable\":false")) << out;
    EXPECT_TRUE(has(out, "\"err\":\"TypeError\"")) << out;
    EXPECT_TRUE(has(out, "\"lsType\":\"object\"")) << out;
}
