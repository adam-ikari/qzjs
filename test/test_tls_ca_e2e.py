#!/usr/bin/env python3
"""End-to-end test of the qzjs runtime CA trust store (qz_add_ca_pem / qzjs --ca).

Drives the real qzjs CLI (real libuv + real mbedTLS handshake) against a local HTTPS
server whose certificate is issued by a **private CA**. This is the only meaningful
acceptance scenario for qz_add_ca_pem, and the path the mock_libuv gtest can never reach:

  - no --ca: unknown CA -> fetch rejects (and it must reject for a **certificate reason**)
  - unrelated CA: chain mismatch -> fetch rejects
  - correct --ca: real handshake succeeds, fetch gets the response body

The third is the positive path, and exactly where fix #1's core "switch the read
callback after a successful handshake" lives: only a real handshake reaches
tls_stream_read_cb, and the gtest runs on mock_libuv with no real sockets.

Must use a qzjs built with QZ_BUILD_TESTS=OFF: in a test build qz_cli links mock_libuv
and has no real network (the qz_cli comment in CMakeLists says so). CI's e2e job uses
exactly that configuration.

The certificate is generated on the fly with openssl inside the test (long-lived)
rather than using a repo fixture: test/fixtures/test.crt is self-signed but expires
2026-08-18, so running with it would fail on **expiry** rather than on **trust** --
which would not be testing this feature at all. Generating it keeps the test from rotting.

Env: --qzjs-bin PATH (default ./build/qzjs)
"""

import argparse
import http.server
import os
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading

BODY = b"qzjs-tls-ca-ok\n"


class _Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(BODY)))
        self.end_headers()
        self.wfile.write(BODY)

    def log_message(self, *a):  # silence per-request stderr noise
        pass


class _DualStackServer(http.server.HTTPServer):
    """Listen on [::] so both ::1 and 127.0.0.1 reach us.

    Required because "localhost" resolves to ::1 first on most systems and qzjs
    does not fall back to IPv4 — an IPv4-only listener makes every fetch fail
    with a bare "connection failed" before TLS is ever reached, which looks
    like a trust failure but isn't.
    """
    address_family = socket.AF_INET6


def run_openssl(args):
    r = subprocess.run(["openssl"] + args, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError("openssl %s failed: %s" % (args[0], r.stderr))


def make_pki(tmpdir, tag, host):
    """Build a two-tier PKI: a CA (CA:TRUE) plus a leaf signed by it.

    Returns (ca_pem, srv_pem, srv_key). The client is given the CA, not the
    leaf — that is the real trust-anchor scenario. A cert without
    basicConstraints=CA:TRUE is not a valid anchor, so keeping the CA tier
    exercises the genuine path rather than a degenerate one.
    """
    ca_pem = os.path.join(tmpdir, tag + "-ca.pem")
    ca_key = os.path.join(tmpdir, tag + "-ca.key")
    srv_pem = os.path.join(tmpdir, tag + "-srv.pem")
    srv_key = os.path.join(tmpdir, tag + "-srv.key")
    csr = os.path.join(tmpdir, tag + "-srv.csr")
    ext = os.path.join(tmpdir, tag + "-ext.cnf")

    run_openssl(["req", "-x509", "-newkey", "rsa:2048", "-nodes",
                 "-keyout", ca_key, "-out", ca_pem, "-days", "3650",
                 "-subj", "/CN=qzjs-test-%s-CA" % tag,
                 "-addext", "basicConstraints=critical,CA:TRUE",
                 "-addext", "keyUsage=critical,keyCertSign,cRLSign"])

    run_openssl(["req", "-newkey", "rsa:2048", "-nodes",
                 "-keyout", srv_key, "-out", csr, "-subj", "/CN=%s" % host])
    with open(ext, "w") as f:
        f.write("subjectAltName=DNS:%s,IP:127.0.0.1\nbasicConstraints=CA:FALSE\n" % host)
    run_openssl(["x509", "-req", "-in", csr, "-CA", ca_pem, "-CAkey", ca_key,
                 "-CAcreateserial", "-out", srv_pem, "-days", "3650",
                 "-extfile", ext])
    return ca_pem, srv_pem, srv_key


def start_tls_server(srv_pem, srv_key):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(certfile=srv_pem, keyfile=srv_key)
    httpd = _DualStackServer(("::", 0), _Handler)
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
    port = httpd.socket.getsockname()[1]
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    return httpd, port


def run_qzjs(binpath, code, extra_args=()):
    return subprocess.run(
        [binpath] + list(extra_args) + ["-e", code],
        capture_output=True, text=True, timeout=90,
    )

def run_qzjs_script(binpath, script_path, extra_args=()):
    """Run a script FILE (not -e): worker cases need a real .js file because
    new Worker('file://...') takes a path, and the parent script itself must
    be a file (not an -e string) for the worker's file:// URL to resolve.

    Forces QZ_WORKER_BACKEND=thread: the PROCESS backend has a known
    worker drop-out bug (documented at ci.yml in the runtime-perf job),
    so under the CI default backend the worker's fetch result gets
    silently truncated and this case cannot pass. THREAD is the backend
    where worker async work actually completes (fixed by the
    qz_wait_idle worker-accounting change); the PROCESS path is a
    separate, pre-existing issue not in scope here.
    """
    env = dict(os.environ)
    env["QZ_WORKER_BACKEND"] = "thread"
    return subprocess.run(
        [binpath] + list(extra_args) + [script_path],
        capture_output=True, text=True, timeout=90, env=env,
    )


def assert_rejected(r, why):
    """Assert fetch FAILED for a certificate reason - not merely 'failed'.

    A timeout or connection-refused also rejects the promise, so checking only
    "no BODY:" would pass even if TLS never engaged at all (e.g. a
    QZ_BUILD_TESTS=ON build of qzjs, which links mock_libuv and has no real
    networking). Requiring a cert/TLS mention keeps environment failures from
    masquerading as coverage.
    """
    blob = (r.stdout + r.stderr).lower()
    if "BODY:" in r.stdout:
        print("FAIL[%s]: fetch unexpectedly SUCCEEDED\n%s"
              % (why, r.stdout + r.stderr), file=sys.stderr)
        return False
    marks = ("certificate", "cert", "tls", "handshake", "verify", "x509",
             "unknown ca", "self-signed", "self signed", "alert")
    if not any(m in blob for m in marks):
        print("FAIL[%s]: rejected but not for a certificate reason (environment "
              "failure, not the TLS path under test)\n%s"
              % (why, r.stdout + r.stderr), file=sys.stderr)
        return False
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qzjs-bin", default="./build/qzjs")
    args = ap.parse_args()

    if not (os.path.isfile(args.qzjs_bin) and os.access(args.qzjs_bin, os.X_OK)):
        print("qzjs binary not found/executable: %s" % args.qzjs_bin, file=sys.stderr)
        return 1
    if shutil.which("openssl") is None:
        print("openssl not available on PATH", file=sys.stderr)
        return 1

    tmp = tempfile.mkdtemp(prefix="qzjs-tls-ca-")
    try:
        ca_pem, srv_pem, srv_key = make_pki(tmp, "main", "localhost")
        other_ca, _, _ = make_pki(tmp, "other", "not-localhost")

        httpd, port = start_tls_server(srv_pem, srv_key)
        url = "https://localhost:%d/" % port
        fetch_code = (
            "fetch(%r).then(function(r){return r.text()})"
            ".then(function(t){console.log('BODY:'+t);})"
            ".catch(function(e){console.log('ERR:'+e.message);});0"
        ) % url

        # 1) No CA -> reject, and it must be a CERTIFICATE rejection.
        if not assert_rejected(run_qzjs(args.qzjs_bin, fetch_code), "no --ca"):
            return 1
        print("ok   no --ca -> rejected (unknown CA)")

        # 2) Unrelated CA -> still reject. Proves trust keys off the actual
        #    chain, not off "some CA was supplied".
        if not assert_rejected(run_qzjs(args.qzjs_bin, fetch_code, ["--ca", other_ca]),
                               "wrong --ca"):
            return 1
        print("ok   wrong --ca -> rejected (unrelated anchor)")

        # 3) Correct CA -> real handshake + body. THE positive path: exercises
        #    the post-handshake read-callback swap, unreachable from mock gtests.
        r_ca = run_qzjs(args.qzjs_bin, fetch_code, ["--ca", ca_pem])
        if "BODY:" not in r_ca.stdout:
            print("FAIL: fetch with correct --ca did not return body\n%s"
                  % (r_ca.stdout + r_ca.stderr), file=sys.stderr)
            return 1
        got = r_ca.stdout.split("BODY:", 1)[1].split("\n", 1)[0].strip()
        if got != BODY.decode().strip():
            print("FAIL: wrong body %r (want %r)" % (got, BODY), file=sys.stderr)
            return 1
        print("ok   correct --ca -> handshake OK, body matches")

        # 4) Same chain, but the fetch happens INSIDE A WORKER, not at the top
        #    level. This is what PR#9 could not cover: a worker is a separate
        #    qz_t, and before PR#12 it did not inherit the parent's CA trust
        #    store -- so a worker fetching a private-CA host would fail with
        #    X509 verification errors while the top-level fetch succeeded.
        #    This case verifies the inheritance under a real handshake (the
        #    gtest only checks the buffer is copied, not that mbedtls actually
        #    trusts it).
        #
        #    NOTE: this case does NOT pin the worker idle-accounting (PR#14) --
        #    the fetch here resolves fast enough that the parent's single
        #    wait_idle wake suffices. PR#14's wake signal is pinned by the
        #    gtest (parent_stays_busy_while_worker_has_pending_async_work)
        #    and by manual variant-C (setTimeout+fetch hangs without it).
        #    Keeping this case honest about what it covers.
        worker_js = os.path.join(tmp, "worker_tls.js")
        with open(worker_js, "w") as f:
            f.write(
                "fetch(%r).then(function(r){return r.text()})"
                ".then(function(t){postMessage('BODY:'+t);})"
                ".catch(function(e){postMessage('ERR:'+e.message);});0\n"
                % url
            )
        main_js = os.path.join(tmp, "main_worker.js")
        with open(main_js, "w") as f:
            f.write(
                "var w = new Worker('file://%s');"
                "w.onmessage = function(e){console.log(e.data);};0\n"
                % worker_js
            )

        # no --ca in worker: must reject for a certificate reason. Same
        # strictness as case 1 -- a hang or timeout also "produces no BODY"
        # but proves nothing about TLS.
        if not assert_rejected(run_qzjs_script(args.qzjs_bin, main_js), "worker no --ca"):
            return 1
        print("ok   worker no --ca -> rejected (unknown CA)")

        # correct --ca: worker inherits it (THREAD: via worker.c strdup;
        # PROCESS: via QZ_CA_FILE in the spawned qzjs-rt). The handshake
        # completes inside the worker and the body comes back to the parent.
        r_wca = run_qzjs_script(args.qzjs_bin, main_js, ["--ca", ca_pem])
        if "BODY:" not in r_wca.stdout:
            print("FAIL: worker fetch with correct --ca did not return body\n%s"
                  % (r_wca.stdout + r_wca.stderr), file=sys.stderr)
            return 1
        got = r_wca.stdout.split("BODY:", 1)[1].split("\n", 1)[0].strip()
        if got != BODY.decode().strip():
            print("FAIL: worker wrong body %r (want %r)" % (got, BODY), file=sys.stderr)
            return 1
        print("ok   worker + --ca -> handshake OK in worker, body matches")

        httpd.shutdown()
        print("PASS test_tls_ca_e2e")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())