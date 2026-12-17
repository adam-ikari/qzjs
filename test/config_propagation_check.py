#!/usr/bin/env python3
"""Cross-process propagation gate for qz_config_t fields.

Under the ISOLATED process model (default) the runtime lives only in the
spawned `qzjs-rt` child process (the host process just has a channel stub).
So any value the host sets through the public `qz_config_t` struct silently
fails if it is not explicitly passed to the child - no error, no degradation
notice.

`debug` was lost exactly this way: the host set `cfg.debug` to enable DAP,
while `rt_main.c` hard-coded the child's `rt->config.debug` to 0. The CLI
never exposed it because it uses the `QZ_DEBUG` environment variable
(inherited through exec); the victims were library hosts, which is qzjs's
main use case. The `QZ_CA_FILE` path had the same defect (the CA trust store
could not cross into the child).

This gate enforces "a new field must be wired": every qz_config_t field must
either appear on the cross-process propagation path or be allow-listed with a
written reason why it need not be passed. A new field that forgets to
propagate turns the gate red, naming the field.

Propagation criterion (wired if either location matches):
  - rt_host.c contains `rt->config.<field>` (host-side argv/env assembly)
  - rt_main.c contains `rt->config.<field> =` (child-side restore from argv/env)

Deliberately loose: the criterion is the field name's presence, not semantic
correctness. Whether the semantics are right is the field's own tests'
business - this gate only guards against "forgot to pass it".

Usage: python3 test/config_propagation_check.py
Exit code 0 = all good; 1 = some field is neither passed nor allow-listed.
"""

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER = os.path.join(ROOT, "include", "qzjs", "qzjs.h")
PRODUCER = os.path.join(ROOT, "src", "host", "rt_host.c")   # host side: assemble argv
CONSUMER = os.path.join(ROOT, "src", "host", "rt_main.c")   # child side: restore from argv


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def config_fields(header_text):
    """qz_config_t field names, in header order.

    Take each "semicolon-terminated declaration" line by line; after
    stripping the semicolon and any array suffix, the last token is the field
    name (preceded by the type and pointer stars). Do not use a regex to split
    type from name - a greedy `[\w\s\*]+` would eat the whole declaration and
    the capture group could only backtrack to the last character.
    """
    m = re.search(r"typedef\s+struct\s+qz_config_?s?\s*\{(.*?)\}\s*qz_config_t\s*;",
                  header_text, flags=re.S)
    if not m:
        raise SystemExit("qz_config_t definition not found (header structure changed?)")
    body = strip_comments(m.group(1))
    fields = []
    for line in body.split("\n"):
        line = line.strip()
        if not line.endswith(";"):
            continue                       # continuation lines / struct closing brace etc.
        decl = line[:-1].strip()           # drop the semicolon
        decl = re.sub(r"\[[^\]]*\]$", "", decl).strip()   # drop array suffix
        name = decl.split()[-1].lstrip("*")                # last token is the field name
        if re.fullmatch(r"[A-Za-z_]\w*", name):
            fields.append(name)
    return fields


# Fields that need no cross-process propagation - each must state "why".
# Write the reason out in full when adding an entry: the allow-list is for
# yourself six months from now, not a formality.
ALLOWLIST = {
    "struct_size":
        "ABI gating field. qz_create() compares sizeof and abi_version "
        "locally on the host side and returns NULL on mismatch (qzjs.c's "
        "'ABI mismatch' diagnostic). The child calloc's its own rt and never "
        "declares qz_config_t, so it has no way to use and no need for this.",
    "abi_version":
        "Same as struct_size: host-side ABI gating, purely local validation, "
        "not cross-process configuration.",
    "initial_script_path":
        "Folded away at qz_create time - qzjs.c reads the file contents back "
        "into rt->config.initial_script (path takes priority), so the path is "
        "meaningless at spawn; what is actually passed is the folded "
        "initial_script (via the --script-stdin pipe).",
    "sandbox_root":
        "Passed via the QZ_STRICT_SANDBOX environment variable (same channel "
        "as strict_mode), but the child stores it in the differently named "
        "rt->strict_root rather than rt->config.sandbox_root, so this gate's "
        "'rt->config.<field>' criterion cannot see it. See the "
        "getenv(\"QZ_STRICT_SANDBOX\") branch in rt_main.c.",
    "env_allowlist":
        "As above, passed via the QZ_STRICT_ENV environment variable; the "
        "child stores it in the differently named rt->strict_env_allow "
        "(NULL-terminated array). The strict channel has its own e2e "
        "coverage; it does not rely on this gate.",
}


def main():
    if not (os.path.isfile(HEADER) and os.path.isfile(PRODUCER)
            and os.path.isfile(CONSUMER)):
        print("cannot find %s / %s / %s" % (HEADER, PRODUCER, CONSUMER),
              file=sys.stderr)
        return 1

    header_text = strip_comments(open(HEADER, encoding="utf-8").read())
    producer = open(PRODUCER, encoding="utf-8").read()
    consumer = open(CONSUMER, encoding="utf-8").read()

    fields = config_fields(header_text)
    if not fields:
        print("FAIL: parsed 0 qz_config_t fields from the header; the criterion itself is broken",
              file=sys.stderr)
        return 1

    missing = []
    for f in fields:
        produced = ("rt->config.%s" % f) in producer
        consumed = ("rt->config.%s =" % f) in consumer
        if produced or consumed or f in ALLOWLIST:
            continue
        missing.append(f)

    print("%d qz_config_t fields, %d wired, %d allow-listed"
          % (len(fields), len(fields) - len(missing) - len(ALLOWLIST),
             len(ALLOWLIST)))

    # An allow-listed field that is actually wired means the reason is stale -
    # remind to remove it so the allow-list does not become an "anything goes"
    # escape hatch.
    stale = [f for f in ALLOWLIST
             if ("rt->config.%s" % f) in producer
             or ("rt->config.%s =" % f) in consumer]
    if stale:
        print("NOTE: these allow-listed fields are actually wired; the reasons may be stale: %s"
              % ", ".join(stale))

    if missing:
        print("FAIL: these qz_config_t fields appear neither on the cross-process "
              "propagation path nor in the allow-list with a reason:",
              file=sys.stderr)
        for f in missing:
            print("    - %s" % f, file=sys.stderr)
        print("\nUnder ISOLATED (the default process model) the child cannot see "
              "these fields - the host setting them is as good as not setting "
              "them, with no error at all.", file=sys.stderr)
        print("To fix: pass it in the argv/env assembly in src/host/rt_host.c "
              "and restore it from argv in src/host/rt_main.c;", file=sys.stderr)
        print("if it truly needs no propagation, add it to this script's "
              "ALLOWLIST with a written reason.", file=sys.stderr)
        return 1

    print("OK: every qz_config_t field has a clear cross-process home")
    return 0


if __name__ == "__main__":
    sys.exit(main())