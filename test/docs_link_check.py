#!/usr/bin/env python3
"""Internal link and anchor gate for the docs site.

When an in-site link points at a renamed/deleted section, the VitePress build
does **not** fail - it generates the page as usual, only that `#anchor` never
scrolls anywhere. Readers land at the top of the page, go looking for "what
that section said", and, not finding it, assume the docs never covered it.
This kind of rot is completely silent.

This gate turns each page's headings into an anchor set using VitePress's slug
rules, then walks every in-site link (`](/path#anchor)` and `](/path)`) and
checks each one:
- does the target page exist?
- if it has an anchor, does the anchor exist?

Slug rules (same as VitePress/markdown-it-anchor):
  strip backticks and inline-link syntax -> strip `[^\w\u4e00-\u9fff\- ]` ->
  lowercase -> spaces to `-`.
Note `&` is stripped but the **spaces around it are kept**, so
`## Workers & the Process Model` slugs to `workers--the-process-model`
(double hyphen) - the easiest kind to get wrong.

Usage: python3 test/docs_link_check.py    # prints each broken link, exit code 1 = broken links
"""

import glob
import io
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKIP = ("/.vitepress/", "/archive/", "/node_modules/")   # node_modules is third-party, read-only reference
LINK_RE = re.compile(r"\]\((/[^)\s]*?)(#[^)\s]*)?\)")
HEAD_RE = re.compile(r"^(#{1,4})\s+(.*)$", re.M)


def slug(title: str) -> str:
    t = re.sub(r"`", "", title).strip()
    t = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", t)
    return re.sub(r"[^\w\u4e00-\u9fff\- ]", "", t).lower().replace(" ", "-")


def page_body(f: str) -> str:
    """VitePress route: docs/guide/cli.md -> /guide/cli (index.md -> directory)"""
    rel = os.path.relpath(f, ROOT).replace(os.sep, "/")
    if rel.startswith("docs/"):
        stem = rel[len("docs/"):].rsplit(".md", 1)[0]
    else:
        stem = rel.rsplit(".md", 1)[0]
    return "/" + (stem[:-6] if stem.endswith("/index") else stem)


def collect():
    anchors, files = {}, []
    for f in sorted(glob.glob(os.path.join(ROOT, "docs", "**", "*.md"), recursive=True)):
        rel = os.path.relpath(f, ROOT).replace(os.sep, "/")
        if any(s in rel for s in SKIP):
            continue
        src = io.open(f, encoding="utf-8").read()
        body = page_body(f)
        anchors.setdefault(body, set()).update(slug(m.group(2)) for m in HEAD_RE.finditer(src))
        anchors.setdefault(body + "/index", set())
        files.append((f, src))
    for f in ("README.md",):
        p = os.path.join(ROOT, f)
        if os.path.exists(p):
            files.append((p, io.open(p, encoding="utf-8").read()))
    return anchors, files


def main():
    anchors, files = collect()
    broken, checked = [], 0
    for f, src in files:
        rel = os.path.relpath(f, ROOT)
        for m in LINK_RE.finditer(src):
            path, frag = m.group(1), m.group(2)
            checked += 1
            tgt = path if path in anchors else path.rstrip("/") + "/index"
            if tgt not in anchors:
                broken.append((rel, path, "target page does not exist"))
            elif frag and frag[1:] not in anchors[tgt]:
                broken.append((rel, path + frag, "anchor does not exist"))
    for rel, link, why in broken:
        print("BROKEN %s -> %s (%s)" % (rel, link, why))
    print("%d in-site links, %d broken" % (checked, len(broken)))
    return 1 if broken else 0


if __name__ == "__main__":
    sys.exit(main())
