#!/usr/bin/env python3
"""Docs C snippet compile gate - actually compile every ```c block in the docs.

Motivation: rot in documented C examples is silent - a public API gets
renamed, `timeout_ms` semantics get inverted, the docs ship as before and
users copy the mistakes. In the M-P7 review `qz_get_jsctx` (the function did
not exist at all), the `qz_post_message` length literal 26 (should be 29),
and the event-loop example whose step 3 never fed back (logically wrong yet
compilable) all survived this way.

**What this gate covers and does not cover** (measured, not guessed):
  covers: function renames, parameter count/type changes, return-value
        semantics, incompatible types, missing return, nonexistent struct
        fields, implicit function declarations.
  does **not cover "missing include"**. The preamble unconditionally
        includes qzjs/uv/stdio/stdlib/string/unistd/stdint/errno/poll - a
        snippet without `#include <stdio.h>` still compiles. Catching that
        for real would need a second mode with an include-free preamble and
        a different criterion (and would turn many snippets red for merely
        omitting includes). An earlier comment claimed this was covered: the
        gate claiming more than it measures, the hardest kind of mismatch to
        notice, hence spelled out.

Three compile modes, tried in order; the block counts as "compilable" if any
passes:
  A  compile as-is        - a complete translation unit (with main)
  B  wrap in a function   - statement snippets
  D  like B but drop `static` from function definitions - nested functions
     (GNU extension), the fallback when plain C cannot cope

Measured exclusive contribution (how many of 99 blocks only that mode passes):
A 2, D 6, B 0. B currently passes nothing exclusively, but it is one line and
shares its implementation with D, so it stays as the statement-snippet
fallback. **There used to be a mode C (hoist top-level definitions + wrap the
rest in a function, 40 lines of bespoke heuristics)**; it passed 0 blocks
exclusively and its description claimed to be "the only solution for mixed
snippets" - which D actually was. An unreachable heuristic plus an untrue
description is pure liability; it is gone.

B/D both predeclare `qz_config_t cfg` (host-owned config struct; snippets are
written as if already inside main).

The preamble only provides headers and "contract stubs" (host-owned loop/handle
variables etc.). qzjs APIs always resolve from the real headers - never
stubbed, or the gate would block the very thing it guards.

Usage:
  python3 test/docs_c_snippet_check.py            # print per-block results and stats
  python3 test/docs_c_snippet_check.py --ratchet  # fail if below .docs-snippet-baseline (CI)

Exit code: 0 all pass (also passes with --ratchet if above the baseline), 1 if
a block fails to compile or the baseline is breached.
"""

import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Archive dirs and historical design drafts are out of the maintained surface
# (terminology ruling: docs/archive/ is out of scope). List only what can
# actually match: md_files() only walks docs/ + README.md, so deps/ and
# polyfill/ are never candidates and listing them would only suggest the gate
# scanned them.
SKIP_DIRS = ("docs/.vitepress/",)
# qwrt-architecture-design.md is a historical design draft (superseded by
# docs/architecture/); its snippets do not compile as originally written and it
# is out of the maintained surface; the zh mirror is the same source, also skipped.
SKIP_FILES = ("docs/qwrt-architecture-design.md", "docs/zh/qwrt-architecture-design.md")

# Contract stubs: things the host owns, used directly by snippets. Only stub
# "host-side variables", never any qzjs/uv API - that is exactly what this gate checks.
PREAMBLE = r"""
#include <qzjs/qzjs.h>
#include <uv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <errno.h>
#include <poll.h>

/* Host-owned (snippets are written as if already inside main) */
static uv_loop_t *doc_uv_loop;
static qz_t *doc_rt;
#define uv_loop doc_uv_loop
#define rt      doc_rt

/* Common host-side custom callback in snippets - adjust the signature as needed, stub until it compiles */
static void doc_handle(char *json, size_t len) { (void)json; (void)len; }
#define handle doc_handle
"""

BLOCK_RE = re.compile(r"^```c[ \t]*$")


def md_files():
    """Markdown in the maintained surface: README.md + all of docs/ (minus archives and build products)."""
    out = []
    for relf in sorted(
        os.path.join(dp, fn).replace(os.sep, "/")
        for dp, _d, fs in os.walk(os.path.join(ROOT, "docs"))
        for fn in fs
        if fn.endswith(".md")
    ):
        rel = os.path.relpath(relf, ROOT).replace(os.sep, "/")
        if any(rel.startswith(s) for s in SKIP_DIRS):
            continue
        if rel in SKIP_FILES:
            continue
        out.append(rel)
    if os.path.exists(os.path.join(ROOT, "README.md")):
        out.append("README.md")
    return sorted(set(out))


def extract(path):
    """Return [(start line number, code text)] for ```c blocks only."""
    blocks = []
    inb = False
    start = 0
    buf = []
    with open(os.path.join(ROOT, path), encoding="utf-8") as f:
        for i, line in enumerate(f, 1):
            if not inb and BLOCK_RE.match(line.rstrip("\n")):
                inb, start, buf = True, i + 1, []
                continue
            if inb and line.rstrip("\n") in ("```", "```c"):
                blocks.append((start, "".join(buf)))
                inb = False
                continue
            if inb:
                buf.append(line)
    if inb:
        # An unclosed fence used to **silently drop** the whole block: it was
        # appended only when a closing fence showed up, so EOF inside the block
        # made it vanish. The ratchet catches it via the ok count dropping (that
        # is its purpose), but if --ratchet is ever removed from CI the coverage
        # loss becomes invisible. Better to report it.
        sys.stderr.write(
            "FAIL %s:%d has an unclosed ```c fence (never closed from line %d to end of file)\n"
            % (path, start, start))
        return None
    return blocks


def cfg_decl(code):
    """Snippets are written as if already inside main and often use cfg directly.
    The host owns that config struct, so add a local declaration; but never when
    the snippet declares it itself (a duplicate same-name declaration is a hard error)."""
    if re.search(r"\bqz_config_t\s+cfg\b", code):
        return ""
    return "    qz_config_t cfg;\n"


def compile_modes(code, tmpdir, tag):
    inc = [
        "-I" + os.path.join(ROOT, "include"),
        "-I" + os.path.join(ROOT, "src"),
        "-I" + os.path.join(ROOT, "deps", "quickjs-ng"),
        "-I" + os.path.join(ROOT, "deps", "cjson"),
        "-I" + os.path.join(ROOT, "deps", "libuv", "include"),
        "-I" + os.path.join(ROOT, "deps", "libuv", "src"),
    ]
    def as_body(src, drop_static):
        t = src
        if drop_static:
            # Nested functions cannot be static - a file-scope static definition
            # moved into a function body must drop the keyword or gcc errors.
            t = re.sub(r"^static\s+(void|int|char|size_t|long)\s+", r"\1 ", t, flags=re.M)
        return "int __doc_body(void) {\n" + cfg_decl(src) + t + "\n}\n"

    modes = {
        "A": code,
        "B": as_body(code, False),
        "D": as_body(code, True),
    }
    # Indentation/unused parameters in snippets should not count as errors: keep only diagnostics that really catch rot.
    warn = [
        "-Werror=implicit-function-declaration",
        "-Werror=incompatible-pointer-types",
        "-Werror=int-conversion",
        "-Werror=return-type",
        "-Werror=uninitialized",
        "-Werror=format",
    ]
    for name, src in modes.items():
        p = os.path.join(tmpdir, "%s_%s.c" % (tag, name))
        with open(p, "w", encoding="utf-8") as f:
            f.write(PREAMBLE + "\n" + src)
        r = subprocess.run(
            ["cc", "-fsyntax-only", "-std=c99", "-D_POSIX_C_SOURCE=200809L"]
            + inc
            + warn
            + [p],
            capture_output=True,
            text=True,
        )
        if r.returncode == 0:
            return name, ""
        err = "\n".join(
            l for l in r.stderr.split("\n") if " error:" in l or l.startswith(p)
        )
        if not err:
            err = r.stderr.strip().split("\n")[:6]
            err = "\n".join(err)
    return None, err


def main():
    ratchet = "--ratchet" in sys.argv
    total = ok = 0
    fails = []
    with tempfile.TemporaryDirectory() as td:
        for i, rel in enumerate(md_files()):
            blocks = extract(rel)
            if blocks is None:          # extract already reported the unclosed fence
                return 1
            for j, (line, code) in enumerate(blocks):
                if not code.strip():
                    continue
                total += 1
                mode, err = compile_modes(code, td, "s%d_%d" % (i, j))
                if mode:
                    ok += 1
                else:
                    fails.append((rel, line, err))

    for rel, line, err in fails:
        print("FAIL %s:%d" % (rel, line))
        for l in err.split("\n")[:8]:
            print("     " + l.replace(os.path.join(ROOT, "") + "/", ""))
    print("\n%d/%d snippets compile, %d failed" % (ok, total, len(fails)))

    if fails:
        return 1
    # The ratchet guards exactly one thing: **someone deleting uncompilable
    # snippets to make the gate green**. Fewer blocks does not mean "rot" - the
    # opposite, fewer blocks means coverage was deleted. It cannot detect
    # hedging like "add 3 bad blocks while deleting 3 good ones", so it is a
    # cheap signal, not a guarantee; the real guarantee is `if fails: return 1`
    # above (any block failing is red, independent of counts).
    if ratchet:
        bp = os.path.join(ROOT, "test", ".docs-snippet-baseline")
        if os.path.exists(bp):
            base = int(open(bp).read().strip())
            if ok < base:
                print("FAIL compilable snippets dropped from baseline %d to %d - snippets were deleted. "
                      "Deleting snippets to make the gate green is quietly giving up coverage; "
                      "if you must delete, lower the baseline too and say why."
                      % (base, ok))
                return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
