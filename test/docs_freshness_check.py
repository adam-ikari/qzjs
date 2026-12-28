#!/usr/bin/env python3
"""Docs freshness gate: path references, CMake options, zh mirror, perf numbers, brain wiki links.

Complements test/docs_link_check.py (in-site links/anchors) and
test/docs_c_snippet_check.py (C snippet compilation), guarding against "old
facts still written in the docs":

- docs-paths    repo-relative paths referenced by the docs must exist (excluding deps/ and legacy material dirs).
- cmake-options user options in CMakeLists cross-checked both ways against docs/guide/build-options.md.
- zh-parity    file sets and nav link ids of docs/ and docs/zh/ must match.
- perf-numbers perf ratios must carry a CI run id or point at a brain baseline page.
- brain-links  [[page-id]] links in brain must exist.

Existing violations go into the allow-list test/docs_freshness_allowlist.json;
the allow-list only permits removals, never additions (an addition means new
documentation rot).

Usage: python3 test/docs_freshness_check.py
"""

import glob
import io
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ALLOWLIST = os.path.join(ROOT, "test", "docs_freshness_allowlist.json")

# Legacy material dirs: not part of the new docs system (deleted after migration), not checked.
LEGACY_DIRS = ("/archive/", "/superpowers/", "/node_modules/", "/.vitepress/")


def rel(path):
    return os.path.relpath(path, ROOT).replace(os.sep, "/")


def read(path):
    return io.open(path, encoding="utf-8", errors="ignore").read()


def md_files(*dirs):
    out = []
    for d in dirs:
        out += glob.glob(os.path.join(ROOT, d, "**", "*.md"), recursive=True)
    return sorted(set(out))


def skipped(path):
    r = "/" + rel(path)
    return any(s in r for s in LEGACY_DIRS)


def frontmatter(text):
    if not text.startswith("---\n"):
        return {}
    end = text.find("\n---", 4)
    if end < 0:
        return {}
    out = {}
    for line in text[4:end].splitlines():
        if ":" in line and not line.startswith(" "):
            k, v = line.split(":", 1)
            out[k.strip()] = v.strip().strip('"')
    return out


# ---------------------------------------------------------------- docs-paths
PATH_RE = re.compile(
    r"(?<![\w./-])((?:src|test|bench|include|examples|scripts|cmake|vscode)/"
    r"[A-Za-z0-9_./-]+\.(?:cjs|mjs|cpp|cc|cmake|json|patch|yaml|yml|tpl|ts|js|c|h|json|md|sh))"
    r"(?![\w])"
)


def scan_files_for_paths():
    files = [f for f in md_files("docs") if not skipped(f) and "/zh/" not in "/" + rel(f)]
    files.append(os.path.join(ROOT, "README.md"))
    for pattern in ("src/**/README.md", "bench/**/README.md", "examples/**/README.md", "vscode/**/README.md"):
        # LEGACY_DIRS applies to component READMEs too: READMEs of third-party
        # packages under examples/next-app/node_modules are not this repo's
        # docs, and their relative paths must not resolve against the repo root.
        files += [f for f in glob.glob(os.path.join(ROOT, pattern), recursive=True) if not skipped(f)]
    return sorted(set(os.path.normpath(f) for f in files if os.path.exists(f)))


def check_docs_paths():
    bad = []
    # Paths in command-line examples (qzc src/main.ts ...) are usage demos, not repo files.
    command_line = re.compile(r"^\s*(?:\$\s*)?(?:qzc|qzjs|node|npm|npx|cmake|cc|gcc|clang|make|git|curl|bash|sh|python3?)\b")
    code_comment = re.compile(r"^\s*(?://|#|/\*|\*|<!--)")
    for f in scan_files_for_paths():
        doc_dir = os.path.dirname(f)
        for line in read(f).splitlines():
            if command_line.match(line) or code_comment.match(line):
                continue
            for m in PATH_RE.finditer(line):
                token = m.group(1)
                # Component READMEs use paths relative to themselves (scripts/build.mjs): resolving against repo root or the doc's own dir is enough.
                if not os.path.exists(os.path.join(ROOT, token)) and not os.path.exists(os.path.join(doc_dir, token)):
                    bad.append(f"{rel(f)}::{token}")
    return bad


# -------------------------------------------------------------- cmake-options
CMAKE_OPT_RE = [
    re.compile(r"\boption\(\s*(QZ_[A-Z0-9_]+)"),
    re.compile(r"\bcmake_dependent_option\(\s*(QZ_[A-Z0-9_]+)"),
    re.compile(r"\bset\(\s*(QZ_[A-Z0-9_]+)\s+[^\n]*CACHE\s+(?:STRING|BOOL|PATH|FILEPATH)"),
]
# Build-internal variables: not required to be in user docs.
CMAKE_INTERNAL = {
    "QZ_PROFILE_LAST", "QZ_IN_MODULE", "QZ_EXTRA_SOURCES",
    "QZ_EXTRA_HEADERS", "QZ_EXTRA_CFLAGS", "QZ_LIBUV_C99_PATCH", "QZ_QUICKJS_C99_PATCH",
    "QZ_POLYFILL_GEN_DIR", "QZ_POLYFILL_FILE",
}


def check_cmake_options():
    text = read(os.path.join(ROOT, "CMakeLists.txt"))
    for extra in ("src/qzvm/CMakeLists.txt",):
        p = os.path.join(ROOT, extra)
        if os.path.exists(p):
            text += "\n" + read(p)
    code = set()
    for rx in CMAKE_OPT_RE:
        code |= set(rx.findall(text))
    code -= CMAKE_INTERNAL
    docs_text = read(os.path.join(ROOT, "docs", "guide", "build-options.md"))
    docs = set(re.findall(r"(QZ_[A-Z0-9_]+)", docs_text))
    docs = {d for d in docs if not d.endswith("_")}   # wildcard prefixes like `QZ_BUILD_*` are not option names
    # C macros, placeholder examples, environment variables: not CMake options.
    docs -= {"QZ_UNUSED", "QZ_WITH_X", "QZ_POLYFILL_FILE"}
    bad = [f"missing:{o}" for o in sorted(code - docs)]
    bad += [f"stale:{o}" for o in sorted(docs - code)]
    return bad


# ------------------------------------------------------------------- zh-parity
def check_zh_parity():
    en = {rel(f)[len("docs/"):] for f in md_files("docs") if "/zh/" not in "/" + rel(f) and not skipped(f)}
    zh = {rel(f)[len("docs/zh/"):] for f in md_files("docs/zh") if not skipped(f)}
    bad = []
    for p in sorted(en - zh):
        fm = frontmatter(read(os.path.join(ROOT, "docs", p)))
        if fm.get("translation") != "pending":
            bad.append(f"en-only:{p}")
    bad += [f"zh-only:{p}" for p in sorted(zh - en)]
    cfg = read(os.path.join(ROOT, "docs", ".vitepress", "config.mjs"))
    links = re.findall(r"link:\s*'([^']+)'", cfg)
    links = [l for l in links if not l.startswith("http")]
    en_nav = {l for l in links if not l.startswith("/zh")}
    zh_nav = {l[3:] if l.startswith("/zh/") else "/" for l in links if l.startswith("/zh")}
    bad += [f"nav-en-only:{p}" for p in sorted(en_nav - zh_nav)]
    bad += [f"nav-zh-only:{p}" for p in sorted(zh_nav - en_nav)]
    return bad


# ---------------------------------------------------------------- perf-numbers
PERF_SCAN = ("docs/guide", "docs/js-api", "docs/c-api", "docs/architecture")
RATIO_RE = re.compile(r"(?<![\w.])(\d+(?:\.\d+)?)\s*(?:x|×)(?![\w.])")
PERF_OK_RE = re.compile(r"run\s+\d{5,}|run id|baseline|aot-perf-memory-baseline", re.I)
# Require a source only on "performance claim" lines: a ratio in a GC threshold or buffer-size context is not a perf conclusion.
PERF_CLAIM_RE = re.compile(r"faster|slower|speedup|加速|快|慢|倍|vs\.?\s*interp|比解释器", re.I)


def check_perf_numbers():
    files = [f for d in PERF_SCAN for f in md_files(d) if "/zh/" not in "/" + rel(f)]
    files.append(os.path.join(ROOT, "README.md"))
    bad = []
    for f in sorted(files):
        if not os.path.exists(f):
            continue
        for line in read(f).splitlines():
            # Always check table rows (ratios often appear only in cells); other lines must carry a perf claim.
            is_table_row = line.lstrip().startswith("|")
            if PERF_OK_RE.search(line) or (not is_table_row and not PERF_CLAIM_RE.search(line)):
                continue
            for m in RATIO_RE.finditer(line):
                ratio = m.group(0).strip()
                if re.match(r"0x[0-9a-fA-F]", ratio):
                    continue
                bad.append(f"{rel(f)}::{ratio}")
    return sorted(set(bad))


# ------------------------------------------------------------------ brain-links
# ECMAScript standard globals (including proposals quickjs-ng implements). A new
# engine version's extra globals trip the check, forcing an explicit
# "standard / qzjs API" classification instead of silently passing.
ES_GLOBALS = set("""
AggregateError Array ArrayBuffer AsyncDisposableStack Atomics BigInt BigInt64Array
BigUint64Array Boolean DataView Date DisposableStack Error EvalError FinalizationRegistry
Float16Array Float32Array Float64Array Function Infinity Int16Array Int32Array Int8Array
Iterator JSON Map Math NaN Number Object Promise Proxy RangeError ReferenceError Reflect
RegExp Set SharedArrayBuffer String SuppressedError Symbol SyntaxError TypeError URIError
Uint16Array Uint32Array Uint8Array Uint8ClampedArray WeakMap WeakRef WeakSet WebAssembly
arguments decodeURI decodeURIComponent encodeURI encodeURIComponent escape eval globalThis
isFinite isNaN parseFloat parseInt undefined unescape
""".split())

WIKI_RE = re.compile(r"\[\[([^\]|#]+)")


def check_brain_links():
    # Same criterion as brain lint-links: check compiled_truth only; the timeline is an append-only provenance record.
    bad = []
    for f in md_files("brain"):
        text = read(f)
        if "<!-- compiled_truth -->" not in text:
            continue
        truth = text.split("<!-- compiled_truth -->", 1)[1].split("\n## Timeline", 1)[0]
        for m in WIKI_RE.finditer(truth):
            target = m.group(1).strip()
            if not os.path.exists(os.path.join(ROOT, "brain", "pages", target + ".md")):
                bad.append(f"{rel(f)}::{target}")
    return bad


# ---------------------------------------------------------------- api-coverage
def _strip_c_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def _declared_symbols(patterns):
    syms = set()
    for pattern in patterns:
        for f in glob.glob(os.path.join(ROOT, pattern), recursive=True):
            syms |= set(re.findall(r"\b(qz_[a-z0-9_]+)\s*\(", _strip_c_comments(read(f))))
    return syms


def _runtime_globals(qzjs):
    script = "console.log(JSON.stringify(Object.getOwnPropertyNames(globalThis)))"
    r = subprocess.run([qzjs, "-e", script], capture_output=True, text=True, timeout=120)
    line = [l for l in r.stdout.splitlines() if l.startswith("[")]
    return set(json.loads(line[-1])) if line else None


def _documented_globals():
    names = set()
    text = read(os.path.join(ROOT, "docs", "js-api", "index.md"))
    for line in text.splitlines():
        if not line.startswith("|") or "](/js-api/" not in line:
            continue
        cells = line.split("|")
        if len(cells) < 3:
            continue
        for token in re.findall(r"`([^`]+)`", cells[2]):
            names.add(re.split(r"[.(\[]", token)[0])
    return names


def check_api_coverage():
    # Debugger headers are documented in docs/dev/debugging.md, not the C API reference.
    public = _declared_symbols(["include/qzjs/qzjs.h", "include/qzjs/ext_*.h",
                                "include/qzjs/qz_ext_registry.h"])
    internal = _declared_symbols(["src/**/*.h"])
    docs_text = "".join(read(f) for f in md_files("docs") if "/zh/" not in "/" + rel(f))
    bad = [f"undocumented:{s}" for s in sorted(public) if s not in docs_text]
    mentioned = set()
    for f in md_files("docs/c-api") + md_files("docs/guide"):
        if "/zh/" in "/" + rel(f):
            continue
        mentioned |= set(re.findall(r"\b(qz_[a-z0-9_]+)\s*\(", read(f)))
    bad += [f"undeclared:{s}" for s in sorted(mentioned - public - internal)]

    qzjs = os.environ.get("QZJS") or os.path.join(ROOT, "build", "qzjs")
    if not os.path.exists(qzjs):
        print("api-coverage: JS globals skipped (no qzjs binary; set QZJS)")
        return bad
    runtime = _runtime_globals(qzjs)
    if runtime is None:
        bad.append("js-runtime-query-failed")
        return bad
    bad += [f"js-missing:{n}" for n in sorted(_documented_globals() - runtime)]

    # reverse direction: subtract the ECMAScript standard globals (including
    # shipped proposals); whatever remains is provided by qzjs and must be documented.
    host = {g for g in runtime - ES_GLOBALS if not g.startswith("__") and not g.startswith("internal.")}
    js_docs = "".join(read(f) for f in md_files("docs/js-api") + md_files("docs/guide")
                      if "/zh/" not in "/" + rel(f))
    bad += [f"js-undocumented:{g}" for g in sorted(host)
            if not re.search(r"\b" + re.escape(g) + r"\b", js_docs)]
    return bad


CHECKS = {
    "docs-paths": check_docs_paths,
    "cmake-options": check_cmake_options,
    "zh-parity": check_zh_parity,
    "perf-numbers": check_perf_numbers,
    "brain-links": check_brain_links,
    "api-coverage": check_api_coverage,
}


def main():
    allow = json.load(io.open(ALLOWLIST, encoding="utf-8")) if os.path.exists(ALLOWLIST) else {}
    notes = allow.pop("_notes", {})
    failed = False
    for name, fn in CHECKS.items():
        violations = fn()
        allowed = set(allow.get(name, []))
        hard = [v for v in violations if v not in allowed]
        stale_allow = sorted(allowed - set(violations))
        status = "OK" if not hard else f"{len(hard)} violation(s)"
        print(f"{name}: {status} ({len(violations)} found, {len(violations) - len(hard)} allowed)")
        for v in hard:
            print(f"  BAD   {v}")
        for v in sorted(set(violations) & allowed):
            note = notes.get(f"{name}:{v}")
            print(f"  allow {v}" + (f"  # {note}" if note else ""))
        for v in stale_allow:
            print(f"  STALE-ALLOW {v}  # no longer occurs; remove it from the allowlist")
            failed = True
        if hard:
            failed = True
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
