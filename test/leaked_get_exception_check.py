#!/usr/bin/env python3
"""Gate against dropping the JS_GetException return value.

`JS_GetException(ctx)` has **transfer** semantics: it hands ownership of
current_exception to the caller and clears the slot. Dropping the return value
= losing ownership of one reference. The dropped InternalError object's
refcount could never reach 0; via the error backtrace it kept the whole
interpreter frame graph alive, so gc_obj_list was never empty - under Debug
this hits the `list_empty(&rt->gc_obj_list)` assertion and aborts, under
NDEBUG the assertion is compiled out and memory leaks silently (measured
~158KB per interrupt+destroy, accumulating as the THREAD model repeatedly
starts and stops).

Runtime tests cannot catch this leak (it shows only at teardown), so it must
be blocked statically. The gate accepts only two legal forms:
  (1) assign to a variable: `JSValue exc = JS_GetException(ctx);`   (a matching free must follow, guaranteed by a human)
  (2) wrap directly in free: `JS_FreeValue(ctx, JS_GetException(ctx));`
Any other use of `JS_GetException(...)` as a statement (return value not
received) is flagged red.

Exit code 0 = all good, 1 = something dropped.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRCS = [
    os.path.join(ROOT, "src", f)
    for f in os.listdir(os.path.join(ROOT, "src"))
    if f.endswith((".c", ".h"))
]

# Legal: assignment (= before) or wrapped in JS_FreeValue. Comment lines (starting with // or /*) are skipped entirely.
LEGAL = re.compile(
    r"(=\s*JS_GetException\b"            # (1) assignment
    r"|JS_FreeValue\s*\([^)]*\bJS_GetException\b"  # (2) direct free
    r")"
)
GETEXC = re.compile(r"\bJS_GetException\b")
COMMENT = re.compile(r"^\s*(//|/\*|\*)")


def strip_inline_comment(line: str) -> str:
    """Strip the inline //... tail (multi-line /* */ is rare; no JS_GetException line in this repo spans lines)."""
    idx = line.find("//")
    return line[:idx] if idx >= 0 else line


def main() -> int:
    bad = []
    for path in sorted(SRCS):
        with open(path, encoding="utf-8") as f:
            for i, raw in enumerate(f, 1):
                if COMMENT.match(raw):
                    continue
                line = strip_inline_comment(raw)
                if not GETEXC.search(line):
                    continue
                if LEGAL.search(line):
                    continue
                bad.append(f"{os.path.relpath(path, ROOT)}:{i}: {raw.rstrip()}")

    if bad:
        sys.stderr.write(
            "JS_GetException return value dropped (transfer semantics, loses one reference ownership):\n"
        )
        for b in bad:
            sys.stderr.write(f"  {b}\n")
        sys.stderr.write(
            "Fix: JS_FreeValue(ctx, JS_GetException(ctx));\n"
            "or assign then free in pairs: JSValue exc = JS_GetException(ctx); ... JS_FreeValue(ctx, exc);\n"
        )
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
