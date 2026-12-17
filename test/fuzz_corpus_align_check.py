#!/usr/bin/env python3
"""Alignment gate: fuzz corpus vs embedded bytecode.

## Why this gate is needed

The `seed-polyfill-head{4k,8k,64k}.bc` / `seed-workerboot.bc` files in
`test/fuzz-corpus/` mean "the first N bytes of **the bytecode this build
produced**" - the polyfill bytecode lives in the .rodata of
`<build>/generated/polyfill/polyfill_default.c`, the worker boot bytecode in
`worker_boot_default.c` in the same directory (intermediates no longer land in
src/ after the monorepo).

These seeds are now **build products** (`test/gen_fuzz_seeds.py`, CMake's
`fuzz_seeds_gen` target, regenerated with the bytecode), no longer committed
files. Reason: the embedded bytecode is produced by qjsc at build time and is
**not bit-reproducible** - same polyfill source, same patches and config, and
two builds can differ by a few bytes. These four seeds used to be committed
while the bytecode was a non-reproducible build product, so a committed
prefix seed could never match some CI build's bytecode and this gate was
permanently red (the seed longer than the real bytecode, or differing at
byte 1).

## What this gate guards now

Generation (`gen_fuzz_seeds.py`) already guarantees the seeds come from this
build's `dist/*.bytecode`; this gate additionally verifies they really are
prefixes of the **bytecode embedded in the library** - i.e. prefixes of
`<build>/generated/polyfill/*_default.c` in rodata mode. If the two ever
diverge (generation read the wrong source, bytecode swapped without
regenerating seeds), the gate turns red.

What really matters has not changed: the seeds must represent the real
structure of the embedded bytecode, otherwise fuzz's 60-second budget mutates
around a **bytecode shape that no longer exists** - exactly what a seeded
libFuzzer run must not do (the CI comment itself says "spends its time
mutating around known-interesting shapes rather than rediscovering the
container format from scratch").

For each seed: **all of its bytes** must equal the same-length prefix of the
corresponding bytecode in `*_default.c`. Far stronger than 4 magic bytes, and
it depends on no magic number.

Seeds that are not prefixes (`seed-crash-*.bin` / `seed-oom-*.bin` / the
hash-named files) are out of scope - they are fuzz-discovered inputs with no
correspondence to real bytecode, handled by CI's replay gate.

Usage: python3 test/fuzz_corpus_align_check.py    # exit code 1 = a seed has drifted
"""

import io
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# The embedded bytecode's C arrays no longer land in src/: after the
# monorepo, build.js writes them via QZ_POLYFILL_GEN_DIR to
# <build>/generated/polyfill/ (.gitignore explicitly keeps intermediates
# uncommitted). The build dir comes from argv[1] (default build/), matching
# each CI job's -B directory.
BUILD_DIR = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 \
    else os.path.join(ROOT, "build")
_GEN_DIR = os.path.join(BUILD_DIR, "generated", "polyfill")

# seed name -> C source of this build's "real bytecode"
SEEDS = {
    "seed-polyfill-head4k.bc": os.path.join(_GEN_DIR, "polyfill_default.c"),
    "seed-polyfill-head8k.bc": os.path.join(_GEN_DIR, "polyfill_default.c"),
    "seed-polyfill-head64k.bc": os.path.join(_GEN_DIR, "polyfill_default.c"),
    "seed-workerboot.bc": os.path.join(_GEN_DIR, "worker_boot_default.c"),
}

_BYTE_RE = re.compile(r"0x([0-9a-fA-F]{2})")


def embedded_bytes(path):
    """Extract the bytes from a C array literal (.rodata form `{0x..,0x..,...}`)."""
    if not os.path.exists(path):
        return None
    src = io.open(path, encoding="utf-8").read()
    m = re.search(r"\{\s*0x[0-9a-fA-F]{2}\s*,", src)
    if not m:
        return None
    start = src.index("{", m.start())
    end = src.index("}", start)
    return bytes(int(h, 16) for h in _BYTE_RE.findall(src[start + 1:end]))


def main():
    drift = []
    for seed, real in sorted(SEEDS.items()):
        # Generated files live in the build dir; test/fuzz-corpus/ only holds committed crash samples.
        sp = os.path.join(BUILD_DIR, "fuzz-corpus", seed)
        if not os.path.exists(sp):
            drift.append((seed, real, "corpus file does not exist"))
            continue
        ref = embedded_bytes(real)
        if not ref:
            drift.append((seed, real, "no bytecode array found in %s" % real))
            continue
        data = io.open(sp, "rb").read()
        if len(data) > len(ref):
            drift.append((seed, real,
                          "corpus %d bytes > real bytecode %d bytes (source file truncated?)"
                          % (len(data), len(ref))))
            continue
        if ref[:len(data)] != data:
            # Report the first differing offset: far more useful than "mismatch"
            off = next((i for i in range(len(data)) if data[i] != ref[i]),
                       min(len(data), len(ref)))
            drift.append((seed, real,
                          "not a prefix of %s bytecode: differs at byte %d (corpus %02x vs real %02x)"
                          % (real, off, data[off], ref[off])))
        else:
            print("  ok  %-24s = first %d bytes of %s" % (seed, len(data), real))
    for seed, real, why in drift:
        print("DRIFT %-24s %s" % (seed, why))
    print("fuzz corpus alignment: %d seeds, %d drifted" % (len(SEEDS), len(drift)))
    return 1 if drift else 0


if __name__ == "__main__":
    sys.exit(main())
