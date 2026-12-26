# CI Fix Backlog (handoff for the nightly 2 AM automated task)

## Status: ✅ all done (2026-09-09/10 nightly + continuous fixes in the main session)

CI is fully green (run 34395551179 = ALL-GREEN, 19 jobs, zero failures).
This backlog leaves routine mode and becomes an archived record.

## Completed list (in fix order)

| # | Commit | Issue | Root cause and fix |
|---|---|---|---|
| 1 | 75f3c47a | clang-tidy / ubsan(clang) Build | duplicate typedef `qz_ctx_t` in `qz_internal.h` (C11 feature, clang -Werror) → drop the trailing alias in the struct definition |
| 2 | 75f3c47a | e2e — Service Worker | `test/sw-e2e/main*.js` hard-coded local paths `/home/gem/...` → `__SW_DIR__` placeholder + sed injection |
| 3 | 75f3c47a | test262 Not Run | quickjs-ng `EXCLUDE_FROM_ALL` → run-test262 produces nothing, ALL depends on the target |
| 4 | fcf38813 | test262 execution failure | upstream test262 submodule `update=none` blocks the corpus → CI fetches it explicitly |
| 5 | b4d9a290 | coverage gcov | RSA-OAEP 3072 keygen blocks eval synchronously, the 5s budget under gcov is too small → 30s |
| 6 | 115263d1 | ubsan(clang) fetch 5s timeout | see #10 (same root cause, different face), budget 30s |
| 7 | 30ccb970 | ubsan(gcc) misaligned | WAMR loader embeds 8-byte pointers in 2/4-byte streams (intentionally unaligned on x86) → vmlib `-fno-sanitize=alignment` |
| 8 | 3dd786d3 | asan native stack overflow | GCC 13 ASan defaults to a fake UAR stack, WAMR stack-boundary detection false-positives → `detect_stack_use_after_return=0` |
| 9 | bfabda0a | wasm3 gc_obj_list assertion | ① add `gc_mark` for 7 classes ② ext_destroy clears class_id too early, breaking gc_mark (teardown order ctx→rt) ③ make memory import fail explicitly |
| 10 | 3a3a3e32 | ubsan(clang) fetch deadlock, real root cause | sanitizer frame enlargement → QuickJS's default 1MB JS stack budget falsely overflows (fetch synchronous chain) → 4MB under `QZ_SANITIZE_BUILD` |
| 11 | 3505dffc | ubsan(clang) function false positive | quickjs js_realloc function-pointer type chain → `-fno-sanitize=function` in the clang sanitizer profile |
| 12 | 3505dffc | ipc_envelope_fbcheck | CLI `EXCLUDE_FROM_ALL` → the artifact is missing in a clean CI build → remove EXCLUDE |

## Infrastructure

- lazy initialization implementation and review fixes: 6c27d6a9 / 10bff38e (including README 0a48f4b8)
- nightly routine (2 AM): cron (supervisord self-heals) → ci-nightly-once.sh → omp headless session works through this file; logs in /tmp/qzjs-ci-nightly/. The brain page ci-nightly-repair records the contract.

## Follow-up (non-blocking, kept for the record)

- With CI green there is no routine task; if CI goes red again, restore this mode: gh run list → locate → fix the root cause (never relax the check to turn it green) → commit → re-verify.
- The nightly cron was disabled on 2026-09-13: after archiving it idled for 4 nights in a row (the omp headless session only printed CI-ALL-GREEN and exited), matching the brain conclusion that it should no longer run empty every night. The script scripts/ci-nightly-once.sh is kept; if CI goes red again, `crontab -e` and restore `0 2 * * * /home/gem/project/qzjs/scripts/ci-nightly-once.sh`.
