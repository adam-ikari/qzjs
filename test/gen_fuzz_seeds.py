#!/usr/bin/env python3
"""Generate fuzz corpus seeds (prefix seeds) from build-produced bytecode.

Background: qzjs embeds the polyfill / worker-boot bytecode into the library
(`src/polyfill_default.c` / `src/worker_boot_default.c`), and that bytecode is
**regenerated with qjsc at build time** (see polyfill/build.js and CMake's
add_custom_command). Bytecode changes with the polyfill source or qjsc, and is
**not bit-reproducible** (two builds of the same source can differ by a few
bytes).

The `seed-polyfill-head{N}k.bc` / `seed-workerboot.bc` entries in the fuzz
corpus mean "the first N bytes of **this repository's own** bytecode" - they
must be prefixes of real bytecode so the fuzz budget mutates around real
bytecode structure rather than a shape that no longer exists.

These four seeds used to be committed while bytecode is a build product - the
two drift, and because bytecode is non-deterministic a committed seed can
never reliably match some CI build's bytecode (`fuzz_corpus_align_check.py`
was therefore permanently red). This script makes the seeds **build
products**: when the bytecode changes, the seeds are regenerated along with
it, and the alignment gate always holds.

Usage (called by CMake; also works by hand):
    python3 test/gen_fuzz_seeds.py <dist_dir> <out_dir>

Dependencies: only reads polyfill.bytecode and worker-boot.bytecode from the
build dir (written by polyfill/build.js via QZ_POLYFILL_GEN_DIR); it never
touches the build toolchain, so jobs without node/esbuild can run it too.
"""

import io
import os
import sys

# (output file name, source bytecode, how many leading bytes); None = whole file.
SEEDS = [
    ("seed-polyfill-head4k.bc", "polyfill.bytecode", 4 * 1024),
    ("seed-polyfill-head8k.bc", "polyfill.bytecode", 8 * 1024),
    ("seed-polyfill-head64k.bc", "polyfill.bytecode", 64 * 1024),
    ("seed-workerboot.bc", "worker-boot.bytecode", None),
]


def main(argv):
    if len(argv) != 3:
        sys.stderr.write("usage: %s <dist_dir> <out_dir>\n" % argv[0])
        return 2
    dist, out = argv[1], argv[2]
    os.makedirs(out, exist_ok=True)
    rc = 0
    for name, src, n in SEEDS:
        src_path = os.path.join(dist, src)
        try:
            data = io.open(src_path, "rb").read()
        except OSError as e:
            sys.stderr.write("MISSING %s: %s\n" % (src_path, e))
            rc = 1
            continue
        if n is not None:
            if len(data) < n:
                sys.stderr.write("SHORT  %s: %d bytes < %d requested\n"
                                 % (src_path, len(data), n))
                rc = 1
                continue
            data = data[:n]
        with open(os.path.join(out, name), "wb") as f:
            f.write(data)
        print("seed %-24s <- %s (%d bytes)" % (name, src, len(data)))
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv))
