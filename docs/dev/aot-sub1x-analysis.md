# AOT root-cause analysis of workloads below 1× (2026-11-23)

## Scope and measurement basis

In CI baseline run `45139911795` (commit `23d621f5`), four workloads were below 1×:

| Workload | AOT p50 | interp p50 | speedup |
|---|---:|---:|---:|
| `jsonWork(30000)` | 652.184 ms | 38.138 ms | 0.058× |
| `validationWork(200000)` | 3626.740 ms | 44.637 ms | 0.012× |
| `objWork(30000)` | 37.249 ms | 4.113 ms | 0.110× |
| `zodbench.bench(100)` | 114.232 ms | 0.508 ms | 0.004× |

Diagnostic method: wrap every `qz.*` import **before** the generated glue instantiates the WASM, zero the
counters, then record the function name, call count and cumulative time of each; separately trace the method
name and receiver tag of `method_call`. Counts are exact; the wrappers add overhead themselves, so the
absolute milliseconds in the diagnosis only serve relative attribution within one process -- production
figures come from the CI baseline.

## Overall root cause

None of the four is an algorithmic regression; it is the **host-crossing tax on tagged values**: WASM static
instructions can only handle raw `f64` and POJO slots in linear memory directly. Whenever a value comes from
a host builtin or a host object/class instance, or an operation needs JS dynamic semantics, the emitter must
emit a `qz.*` import. Every import goes through the WAMR→JS shim, with BigInt tag decoding, `toJS`/`ret`
conversion and handle-table maintenance. Historical anchor (`brain aot-performance-model`): the glue path
`qz.add` costs about 3.55 µs per call, of which the native trampoline is about 133.8 ns -- the bottleneck is
the JS shim work.

## `jsonWork`: 12 crossings/iteration

`JSON.parse(src)` is a host builtin and returns a `HOST_HI(0x7FFD)` host object rather than a POJO in wasm
linear memory. Later reads of host object fields/array indices cannot be inlined and must cross again.

| API | Calls/30000 iter | Diagnostic cumulative ms | Trigger |
|---|---:|---:|---|
| `qz.builtin` | 30000 (1/iter) | 493 ms | `JSON.parse` |
| `qz.prop_get` | 180000 (6/iter) | 515 ms | `o.id/o.name/o.vals` and result object fields |
| `qz.get_index` | 120000 (4/iter) | 404 ms | `o.vals[0..3]` |
| `qz.restore_handles` | 30000 (1/iter) | 55 ms | host handle watermark restore inside the loop |

Conclusion: 12 `qz.*` per round, about 360006 calls. Numeric computation is inlined, but every "read of a
parse result" happens on the host side. Optimization direction: land `JSON.parse` results as POJOs on the
wasm side, or provide a host batch-parse interface for fixed-schema input; do not cache the object assuming
the JSON text is constant (that changes object identity/mutation semantics).

## `validationWork`: 8.5 crossings/iteration

Dynamic `typeof` comparisons, branch truthiness, string `indexOf` and `%`/strict equality in the source all
land on the tagged path. Even though object-literal field reads are inlined, type guards and branch
conditions still cross item by item.

| API | Calls/200000 iter | Diagnostic cumulative ms | Trigger |
|---|---:|---:|---|
| `qz.sne` | 800000 (4/iter) | 4683 ms | four `typeof ... !== "..."` strict comparisons |
| `qz.method_call` | 200000 (1/iter) | 1651 ms | `v.email.indexOf("@")` (receiver is a string handle) |
| `qz.rem` | 100000 (0.5/iter) | 385 ms | tagged fallback for modulo |
| `qz.truthy` | 400000 (2/iter) | 340 ms | `if` conditions |
| `qz.seq` | 200000 (1/iter) | 283 ms | strict equality fallback (type guards / branch conditions) |

Conclusion: about 8.5 `qz.*` per round, 1700005 in total. `sne` and `method_call` account for about 77% of
the diagnostic time. Optimization direction: static type narrowing for known tags/shapes, inlining
`typeof x !== "literal"` and native string methods when provably safe; the host-semantics fallback for
unknown types must remain.

## `objWork`: 2 crossings/iteration, but not property reads

Historical records show POJO literal allocation and field reads are already inlined; this count confirms
there is no `prop_get`/`get_index`. The remaining two come from insertion-order bookkeeping and the loop
handle watermark:

| API | Calls/30000 iter | Diagnostic cumulative ms | Trigger |
|---|---:|---:|---|
| `qz.field_order_lit` | 30000 (1/iter) | 70.7 ms | object literal registers its field-name table in the host `orderMap` |
| `qz.restore_handles` | 30000 (1/iter) | 19.8 ms | loop-level handle watermark restore |

Conclusion: 2/iter, 60006 in total. The old anchor `objWork=2.88 ms` corresponds to the early
`qz.add`×60006; today's 37 ms has shifted to `field_order_lit` + `restore_handles`. Optimization direction:
cache insertion order per field-table constant and maintain the order metadata directly in wasm memory; and
let loops that "only produce POJOs, no host handles" skip `save_handles`/`restore_handles`.

## `zodbench.bench`: the real work all stays on the host

The artifact has 559 functions, 558 tagged and 1 interp; but `schema` is a host-backed class instance.
Tracing `method_call` shows all 100 calls are:

- method: `safeParse`
- method id: 251
- receiver tag: `0x7FFD` (HOST_HI)

Counts and diagnostic time:

| API | Calls/100 iter | Diagnostic cumulative ms | Trigger |
|---|---:|---:|---|
| `qz.method_call` | 100 (1/iter) | 196.3 ms | `schema.safeParse(...)` goes straight to host JS via `fn.apply(obj, as)` |
| `qz.field_order_lit` | 100 (1/iter) | 0.50 ms | argument object literal |
| `qz.prop_get` | 100 (1/iter) | 0.33 ms | `r.success` |
| `qz.truthy` | 100 (1/iter) | 0.13 ms | `if (r.success)` |

`method_call` accounts for over 99% of the diagnostic time; in production terms AOT is 114.2 ms / 100
calls ≈ 1.14 ms/call, interp 0.508 ms / 100 calls ≈ 5 µs/call. That is, zod's parsing logic runs in the
QuickJS host interpreter on both paths; the AOT path additionally pays wasm wrapping, argument conversion,
result conversion and three property/branch crossings. The all-interp comparison artifact is 559/559 interp,
8 B wasm, with no such round trip, so it is over 200× faster.

This is the cost of the earlier host-backed `$constructor` fix: class values must be host-backed for zod
semantics to be correct, and that cannot be undone for performance. Optimization direction: hand several
`safeParse` calls to the host in one batch to reduce per-call wrapping; or really flip the synchronous hot
function into wasm without touching shared state/async. The latter is limited by the schemas/checks shared
state and suspension semantics recorded in `aot-zod-hotspot-measurement`.

## Same-basis A/B after the implemented optimizations (2026-11-24, local)

Same `qzjs` binary, same `bench/aot-product/run.js --rebuild`, p50 of 5 runs; the AOT runtime source is
identical between baseline `c6797e04` and this round's starting point `a259d07b`. The CI baseline file was not
rewritten.

| Workload | Baseline wasm p50 | Optimized wasm p50 | Ratio | Note |
|---|---:|---:|---:|---|
| `computeWork` | 34.238 ms | 32.535 ms | 1.05× | within noise, numeric path unchanged |
| `jsonWork` | 1690.643 ms | 1632.605 ms | 1.04× | the `field_order_lit` cache experiment was reverted; the difference is noise |
| `validationWork` | 8633.842 ms | 3042.792 ms | **2.84×** | 1.7M crossings reduced to about 300k (strict comparison/null/typeof/short-circuit inlining) |

Payload dropped from 23514 B to 22986 B (-2.2%); checks agree on all three workloads. `validationWork` is
still slower than interp (0.03× vs 0.01×), but the crossing hotspots have shrunk a lot. The remaining
`qz.method_call` (200k, string `indexOf`) and `qz.rem` (100k) are not optimized; a zero-remainder fast path
for `rem` was fully reverted because it broke `-0`/host-fallback semantics.

The static field-name cache for `field_order_lit` was reverted on 2026-11-24: the dedicated A/B was only
about 0.6ms/30k calls, far below run-to-run variation on this machine, not worth the extra state. Re-measured
on the same basis after the revert: `computeWork` 28.836ms, `jsonWork` 1342.846ms, `validationWork`
2367.801ms, all checks agree, `test_aot.js ALL PASS`; absolute times vary a lot across rounds, so only the
reduction in crossing counts is treated as a reliable gain signal.

Single-argument string `indexOf(ASCII literal)` is now lowered to wasm: `qzs_indexof_ascii` scans UTF-8 bytes
and accumulates UTF-16 code units at the match point by UTF-8 lead byte (+2 for a 4-byte lead); non-string
receivers still go through host dispatch. The new `test_indexof_inline.js` verifies zero `qz.method_call`,
UTF-8 Chinese/surrogate-pair indices, an empty needle and a loud throw for non-strings; `test_aot.js ALL
PASS`. Re-measured on the same basis: `validationWork` p50 dropped from 2367.801ms to 601.030ms, checks
agree; `computeWork` 29.278ms, `jsonWork` 1234.067ms. Remaining unoptimized `indexOf` forms: multi-argument
`fromIndex`, non-ASCII needle.

`%` on finite numbers (including zero remainder) no longer falls back to `qz.rem`: the wasm side uses
`r==0 ? a*0 : r` to preserve JS's `-0`/`+0` sign semantics, and non-finite operands still go to the host. The
new `test_numeric_rem_zero_sign.js` verifies signs, negatives and the non-finite fallback; re-measured on the
same basis, `validationWork` p50 dropped from 601.030ms to 321.494ms, checks agree, `test_aot.js ALL PASS`.

## `+` on static numbers goes straight to f64 (2026-11-24)

When `checker` proves both operands are static `number` (excluding any/unknown/union/type parameter), `+`
skips BigInt, string concatenation and handle dispatch and emits `f64.add` directly. `any + any` still takes
the original concatenation path. `test_numeric_add_static.js` verifies decimals, `-0 + 0`, `NaN`, `Infinity`
and string concatenation semantics. Merged single-module, same basis: `validationWork(200000)` 5.01×,
`computeWork` still >5×; G2 with the default `N=500` is noisy, the `VALIDATION_N` env var can be used for
stable re-measurement. `test_numeric_add_static.js`, `test_numeric_rem_zero_sign.js`, `test_indexof_inline.js`
and `test_aot.js` are all green.

## Priorities

1. Reduce the JS shim cost per crossing (highest leverage, covers all four workloads).
2. Land host-builtin results (especially `JSON.parse`) on the wasm side, or provide a batch interface.
3. Static type narrowing to remove the known-type fallbacks of `sne`/`truthy`/`seq`/`rem`.
4. Cache `field_order_lit` and skip handle-watermark maintenance in pure-POJO loops.
5. Use batch host calls for zod; do not regress host-backed class semantics.

## Reproduction

The profiler is a one-off tool and is not committed; the method is to wrap `qz.*` after the glue's
`const qz = makeQzvm(...)` and before `WebAssembly.instantiate`, record call counts/time, and warm up in the
harness before zeroing. CI baseline commands are in `bench/aot-product/README.md`.
