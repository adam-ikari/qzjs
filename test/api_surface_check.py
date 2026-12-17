#!/usr/bin/env python3
"""Consistency gate: public header declaration surface vs actual link surface.

Functions declared in `include/qzjs/qzjs.h` but implemented only under one
compile model are the hardest class of defect to find: the host **compiles**
(the header declares unconditionally) and only **linking** blows up with
`undefined reference to 'qz_ping'` - it looks like a broken build/config
rather than "this compile model lacks the feature". In the M-P7 review
qz_ping / qz_ping_path were exactly that: implemented in
`src/host/rt_host.c` (ISOLATED + non-test builds only), declared
unconditionally.

This gate runs once per compile configuration: extract the public functions
declared in the header, then check each one really exists in the static
library (skipping those not declared under this configuration - deliberate
conditional compilation, e.g. the ping family).

Configurations:
  isolated   real libuv + ISOLATED (production shape, ping family present)
  thread     real libuv + THREAD (ping family absent)

Usage: python3 test/api_surface_check.py [--build-dir DIR] [--model M]
Exit code 0 = all good, 1 = declared without implementation. The reverse
direction (implemented but not declared) is **informational only** and does
not affect the verdict: non-static module-internal functions should not be in
the public header, and counting them as failures would push people to expose
internals.
"""

import argparse
import glob
import os
import re
import subprocess
import tempfile
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Function declarations in the header: qz_xxx( inside a semicolon-terminated
# statement. Not anchored to line start - a declaration may be wrapped by a
# construct like `extern "C" {` (base/qz_rt.h does this), which anchoring
# would miss.
NAME_RE = re.compile(r"\b(qz_[a-z_0-9]+)\s*\(")
# These are statements (control flow/assignment), not declarations, and
# rarely appear in headers; excluded so function calls are not mistaken for
# declarations. Over-matching only silences WARNs, never hides a missing one,
# so be lenient.
NOT_A_DECL = re.compile(r"^\s*(if|for|while|switch|return|else|do)\b")
# Compiler diagnostics may quote identifiers with ASCII '...' (clang, C
# locale) or '...' (gcc + UTF-8 locale). Both must be recognized, or the gate
# is permanently red when the compiler/locale changes - see main().
QUOTED_NAME_RE = re.compile(r"['\u2018](qz_[a-z_0-9]+)['\u2019]")

# These are not functions (type names / identifiers produced by macro expansion).
NOT_FUNCS = {"qz_t", "qz_ext_t", "qz_config_t", "qz_msg_t"}


def declared_functions(header_path):
    src = open(header_path, encoding="utf-8").read()
    # Strip comment blocks first, otherwise a qz_xxx( inside a comment is taken as a declaration
    src = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
    src = re.sub(r"//[^\n]*", "", src)
    out = []
    # A declaration may span lines: merge consecutive parameter lines
    stmt, depth = "", 0
    for line in src.split("\n"):
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        stmt = (stmt + " " + s).strip() if stmt else s
        depth += line.count("(") - line.count(")")
        if depth == 0 and stmt.endswith(";"):
            if not NOT_A_DECL.match(stmt):
                for m in NAME_RE.finditer(stmt):
                    if m.group(1) not in NOT_FUNCS:
                        out.append(m.group(1))
            stmt = ""
    return sorted(set(out))


def defined_symbols(archive):
    """Return (all defined symbols, the **code** subset). Split because the
    reverse check should only look at code symbols: a **data** symbol like
    `extern const qz_ext_t qz_compress_ext;` has a header declaration with no
    parentheses, invisible to declared_functions() by construction, so it is
    bound to land in "implemented but not declared" - a pure false positive.
    Mixing both kinds earlier meant this set was never empty, and the success
    line "OK declaration surface matches link surface" requires it to be
    empty, so that line could never print and the gate was just a pile of
    WARNs plus rc=0."""
    if not os.path.exists(archive):
        return None
    r = subprocess.run(
        ["nm", "--defined-only", archive], capture_output=True, text=True
    )
    if r.returncode != 0:
        return None
    syms, code = set(), set()
    for line in r.stdout.split("\n"):
        parts = line.split()
        if len(parts) >= 3 and parts[-2] in ("T", "W", "D", "B", "R"):
            syms.add(parts[-1])
            if parts[-2] in ("T", "W"):
                code.add(parts[-1])
    return syms, code


def header_guards_active(extra_defines):
    """Ask the real compiler what the header actually declares under this
    configuration - do not re-implement the #if logic.

    The probe file goes in a tempfile rather than a fixed path: when two
    models run concurrently (developers often open two shells), one deleting
    the probe the other's cc is reading makes the probe "silently pass",
    declared_here goes empty, and the whole gate drifts.
    """
    names = declared_functions(os.path.join(ROOT, "include", "qzjs", "qzjs.h"))
    body = ["#include <qzjs/qzjs.h>"]
    for i, n in enumerate(names):
        body.append("void *p%d = (void *)&%s;" % (i, n))   # taking the address is enough
    fd, probe = tempfile.mkstemp(prefix="api_surface_probe_", suffix=".c")
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write("\n".join(body) + "\n")
        cmd = [
            "cc", "-fsyntax-only",
            # Promote implicit-function-declaration to error: the diagnostic
            # then carries a stable keyword, independent of whether the
            # warning is suppressed by some other -W.
            "-Werror=implicit-function-declaration",
            "-I", os.path.join(ROOT, "include"),
        ] + extra_defines + [probe]
        env = dict(os.environ, LC_ALL="C.UTF-8")
        r = subprocess.run(cmd, capture_output=True, text=True, env=env)
    finally:
        try:
            os.remove(probe)
        except OSError:
            pass
    return names, r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", default=os.path.join(ROOT, "build_rt"))
    ap.add_argument(
        "--model",
        default="isolated",
        choices=["isolated", "thread", "mock"],
        help=("isolated -> only QZ_PROCESS_MODEL_ISOLATED (real libuv + ISOLATED); "
              "thread -> THREAD; mock -> ISOLATED + QZ_USE_MOCK_LIBUV (test build). "
              "mock requires --build-dir to point at a QZ_BUILD_TESTS=ON library."),
    )
    args = ap.parse_args()

    # Why a mock model exists: the ping family guard is
    #   #if defined(QZ_PROCESS_MODEL_ISOLATED) && !defined(QZ_USE_MOCK_LIBUV)
    # and ISOLATED is PUBLIC while mock used to be PRIVATE - consumers then saw
    # only ISOLATED, the mock half of the guard was useless, the header still
    # declared qz_ping while the library lacked it, reproducing "compiles,
    # link blows up" in test builds. Checking only isolated/thread cannot see it.
    defines = {
        "isolated": ["-DQZ_PROCESS_MODEL_ISOLATED=1"],
        "thread": ["-DQZ_PROCESS_MODEL_THREAD=1"],
        "mock": ["-DQZ_PROCESS_MODEL_ISOLATED=1", "-DQZ_USE_MOCK_LIBUV"],
    }[args.model]

    all_names, probe = header_guards_active(defines)
    # Recognize from the compiler diagnostics which functions are not
    # declared under this configuration. The criterion must be independent
    # of locale, compiler, and quote style: gcc in a UTF-8 locale prints
    # '...' (U+2018/9), clang and the C locale print ASCII '...'. Matching
    # only the former meant that after switching runner image, LC_ALL=C, or
    # cc -> clang, declared_here went empty -> guard functions counted as
    # "visible" -> absent from the THREAD library -> permanently red. CI was
    # green only because ubuntu-latest defaults to C.UTF-8 and gcc happened to
    # print curly quotes.
    #
    # So: (1) promote implicit-function-declaration to error so the
    # diagnostic has a stable keyword and is not just a warning; (2) accept
    # both quote styles; (3) pin LC_ALL as a fallback.
    def is_undecl(line):
        low = line.lower()
        # Wording varies with compiler and standard version: gcc says
        # "undeclared here" (implicit declarations are errors since C99),
        # clang says "use of undeclared identifier", older ones say
        # "implicit declaration of function". Match the two roots
        # undeclared / implicit rather than enumerating - every enumeration
        # has missed something ('undeclared here' was missed once).
        return any(k in low for k in
                   ("undeclared", "implicit declaration", "not declared in this scope"))

    errs = [l for l in probe.stderr.split("\n") if "error:" in l]
    other = [l for l in errs if not is_undecl(l)]
    if other:
        # The probe failed for a reason unrelated to "not declared" (header
        # not found, -I changed, syntax error). The classification below is
        # meaningless then, and an empty set would make the gate look like
        # "nothing is wrong" - fail directly.
        print("FAIL probe failed to compile, and the errors are unrelated to 'not declared' (classification would be untrustworthy):")
        for l in other[:6]:
            print("     " + l)
        return 1
    undeclared_here = {m.group(1) for l in errs
                       for m in [QUOTED_NAME_RE.search(l)] if m}

    # An empty probe result is not a problem by itself: under ISOLATED all 14
    # functions are visible, zero diagnostics is the correct outcome. Only
    # when functions are **expected** to be compiled out does zero
    # diagnostics mean the guard conditions went uncovered.
    if args.model in ("thread", "mock") and not undeclared_here:
        print("FAIL under model %s the probe reported no undeclared functions - "
              "guard conditions may be uncovered; this gate currently detects nothing" % args.model)
        return 1

    visible = [n for n in all_names if n not in undeclared_here]

    archive = os.path.join(args.build_dir, "libqzjs.a")
    found = defined_symbols(archive)
    if found is None:
        print("FAIL cannot read %s (build that configuration first)" % archive)
        return 1
    syms, code = found

    # Hard gate: declared in the header but absent from the library -> host
    # "compiles, link blows up". This must fail.
    missing = [n for n in visible if n not in syms]
    # The reverse direction is **informational, not a gate**: a qz_* code
    # symbol in the library declared nowhere in a header. That is mostly
    # normal - non-static module-internal functions (qz_tcp_io_init is
    # declared+defined in src/io/tcp_io.c) should not be in the public header.
    # So print only, do not affect rc, do not affect the success verdict.
    internal = set()
    for hdr in glob.glob(os.path.join(ROOT, "src", "*.h")) + glob.glob(
        os.path.join(ROOT, "include", "qzjs", "*.h")
    ):
        internal |= set(declared_functions(hdr))
    extra = sorted(
        s for s in code
        if s.startswith("qz_") and s not in visible and s not in internal
    )

    print("model %s (%s)" % (args.model, archive))
    print("  declared %d in header, %d visible in this model, %d in library"
          % (len(all_names), len(visible), len([s for s in syms if s.startswith("qz_")])))
    if undeclared_here:
        print("  deliberately undeclared under this condition: %s" % ", ".join(sorted(undeclared_here)))
    rc = 0
    if missing:
        print("  FAIL declared but not implemented in the library (host compiles, link blows up):")
        print("       if the code clearly has it, first suspect the archive --build-dir points at is **stale**"
              " (this gate only reads the archive, never triggers a build): re-run cmake --build on that dir.")
        for n in missing:
            print("    - " + n)
        rc = 1
    if extra:
        print("  info (does not affect verdict): qz_* code symbols implemented in the library but undeclared in headers - "
              "normal for non-static module internals; only a new name is worth a look:")
        for n in extra:
            print("    - " + n)
    if not missing:
        print("  OK declaration surface matches link surface (everything declared is implemented)")
    return rc


if __name__ == "__main__":
    sys.exit(main())
