#!/usr/bin/env python3
"""third_party_notices_check.py -- verifies THIRD_PARTY_NOTICES.md covers every vendored dependency.

If a dependency is added (git submodule, vendored directory under deps/, or an npm
dependency the polyfill bundles into bytecode) without being registered in the
THIRD_PARTY_NOTICES.md table, this check fails. Distribution duties under
permissive licenses (MIT and friends) require the copyright notice to travel with
the binary; NOTICES drift = compliance risk. This constraint has been proven by
real drift (cJSON and three polyfill npm deps were once missing).

The decision uses the **exact** component name in the table's first column (not a
substring of the whole file -- a dependency name appearing in a URL or license file
name does not count as registered, otherwise deleting the component name would be
undetectable). Matching ignores case and space/underscore so that display names
like "Mbed TLS" line up with directory names like deps/mbedtls.

Covers three classes:
  1. every submodule in .gitmodules (deps/<name>)
  2. every vendored directory under deps/ (including non-submodule cJSON, compiled into the library)
  3. npm dependencies of polyfill/package.json (compiled into bytecode, shipped with the binary)

Usage: python3 test/third_party_notices_check.py
Exit code: 0 = complete coverage; 1 = unregistered dependency (printed as ::error:: per item).
"""
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
NOTICES = ROOT / "THIRD_PARTY_NOTICES.md"

# esbuild is the polyfill's build-time bundler, not compiled into bytecode/binary;
# the NOTICES section declares this exemption explicitly, so it is not required in
# the component table.
BUILD_ONLY_NPM = {"esbuild"}


def normalize(s):
    return re.sub(r"[\s_\-]+", "", s.lower())


def parse_notice_components(text):
    """Extract the component names from the first column of the NOTICES table (normalized, for exact matching)."""
    names = set()
    for line in text.splitlines():
        line = line.strip()
        if not line.startswith("|"):
            continue
        cells = [c.strip() for c in line.strip("|").split("|")]
        if len(cells) < 2:
            continue
        name = cells[0].strip("`* ")
        if not name or set(name) <= set("- ") or name.lower() == "component":
            continue
        names.add(normalize(name))
    return names


def main():
    if not NOTICES.exists():
        print(f"::error::missing {NOTICES}")
        return 1

    text = NOTICES.read_text()
    components = parse_notice_components(text)
    ok = True

    def require(ident, why):
        nonlocal ok
        if normalize(ident) not in components:
            ok = False
            print(f"::error::THIRD_PARTY_NOTICES.md missing [{why}]: {ident}")

    # 1) .gitmodules submodules
    gm = ROOT / ".gitmodules"
    if gm.exists():
        for line in gm.read_text().splitlines():
            m = re.match(r"\s*path\s*=\s*deps/(\S+)", line)
            if m:
                require(m.group(1), "git submodule")

    # 2) every vendored directory under deps/
    deps_dir = ROOT / "deps"
    if deps_dir.is_dir():
        for d in sorted(deps_dir.iterdir()):
            if d.is_dir():
                require(d.name, "vendored dep under deps/")

    # 3) polyfill npm dependencies (compiled into bytecode)
    pkg = ROOT / "polyfill" / "package.json"
    if pkg.exists():
        data = json.loads(pkg.read_text())
        for section in ("dependencies", "devDependencies"):
            for name in data.get(section, {}):
                if name in BUILD_ONLY_NPM:
                    # the exemption must also be stated in the docs, or the build-time/runtime boundary is lost
                    if name not in text:
                        ok = False
                        print(f"::error::NOTICES does not say {name} is a build-time tool (not shipped in the binary)")
                    continue
                require(name, "polyfill npm dep (bundled into bytecode)")

    if not ok:
        return 1
    print(f"third-party notices: {len(components)} components cover all vendored deps")
    return 0


if __name__ == "__main__":
    sys.exit(main())