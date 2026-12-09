---
title: Documentation System Redesign
date: 2026-12-08
status: proposal
scope: Repository-wide documentation system (site docs/, dev, architecture, brain, README/CHANGELOG)
---

# Documentation System Redesign (2026-12-08)

## Conclusion

Layered by "fact lifespan + reader", each layer answers exactly one class of question. **The documentation system holds only what is currently valid**: dated specs, plans, and archives are not part of it and are deleted from the working tree during migration (git history remains the record). Bilingual docs use en as the source and zh as a mirror. CI checks guard against the staleness we have measured, and the PR process assigns ownership.

## Current state (measured, master `87dc497d`)

Site `docs/`: guide 22, js-api 26, c-api 3, dev 4, architecture 2, superpowers 9, archive 21, zh 55. zh largely mirrors en, with only 6 en-only files (architecture 2, dev 2, `CI_FIX_BACKLOG.md`, `qwrt-architecture-design.md`). Other documentation surfaces: root README, CHANGELOG, CONTRIBUTING/SECURITY, 95 brain pages, component READMEs (`src/qzvm/aot`, `bench/aot-product`, `examples/*`).

All four problem classes have measured evidence:

1. **Stale**: docs reference paths that do not exist (old src/ paths from before modularization, old test script paths, and so on; PR #76 fixed a batch); `docs/guide/build-options.md` is missing 4 real CMake options (`QZ_PROCESS_MODEL`, `QZ_POLYFILL_MODE`, `QZ_WAMR_MULTI_MODULE`, `QZ_WITH_WAMR_DEBUG_INTERP`); the 130x/50x/9x in `src/qzvm/aot/README.md` disagree with the corrected numbers in brain.
2. **Duplicated**: the same conclusion is scattered across README, docs, brain, and component READMEs. AOT performance numbers exist in at least three places, and they contradict each other.
3. **Structure mixed with old material**: dated specs/plans sit in the same site tree as current docs; dev docs (Testing/Debugging/Website Guidelines) are mixed into the guide navigation.
4. **Bilingual**: the structural mirror is maintained by hand, with no check at all.

## Goals and non-goals

Goals: every fact has exactly one owner; docs are verifiable; old material no longer mixes in; bilingual sync is checkable; responsibility lands in the PR process.

Non-goals: full documentation coverage; turning brain into user docs; rewriting the content quality itself; keeping a historical documentation layer.

## Layering model

| Layer | Location | Reader | Question it answers | Lifespan |
|---|---|---|---|---|
| 0 Entry | `README.md` | New users/contributors | What is this, how to run it in 60 seconds, where to look next | Long |
| 1 Guide | `docs/guide` + `docs/zh/guide` | Users | How to use it | Medium |
| 2 Reference | `docs/js-api`, `docs/c-api` + zh | Users | Interface contracts | Follows the API |
| 3 Development | `docs/dev` (+ zh) | Contributors | How to build, test, debug, write docs | Medium |
| 4 Architecture | `docs/architecture` | Contributors | How the system is layered, where the boundaries are | Long |
| 5 Memory | `brain/` | Agents / maintainers | Why, what was overturned, timeline | Permanent |

Rules:

- **Current state in docs, rationale and history in brain.** The git commit history is the only source of "historical docs".
- README is entry-only and carries no detailed tables; details sink into docs or brain.
- Component READMEs (e.g. `src/qzvm/aot/README.md`) only cover "how to use" that component; global performance conclusions go back to brain, without copying numbers.

## Single source and the brain boundary

Criteria (executable):

- Facts directly verifiable from the current code (paths, options, interfaces, current performance) → **docs**.
- Timelines, overturned conclusions, adjudication rationale → **brain**.
- Keep one complete body for each conclusion; the other location holds only a link.

Good example: `build-options.md` documents options and defaults; brain records "why this default, how many times it changed before".
Bad example: AOT performance multipliers appear in the component README, the guide, and the brain timeline all at once.

Performance numbers may be written in only two ways: a measurement with a CI run id, or a pointer to the brain baseline page `aot-perf-memory-baseline`. Hand-copied multipliers are forbidden.

## Bilingual strategy

- en is the source; zh mirrors the directory structure.
- The file set under `docs/zh` must match en; untranslated pages may exist, but their frontmatter must carry `translation: pending` and they must be on the allowlist.
- **The allowlist has caps**: at most 2 entries per directory, and no more than 10% of the en page count in total; every release takes inventory, and exceeding the cap fails.
- Both navigations use the same set of page ids, extracted and validated from the VitePress configuration by the check script.

## Disposing of old docs

`docs/superpowers/{specs,plans}`, `docs/superpowers/*.md`, `docs/archive` are not part of the new system:

- Delete them from the working tree during migration (git history keeps them; recover with `git log -- path` when needed).
- Remove links to them from current docs, or replace each with one sentence: "for the old proposal see git history".
- For architecture conclusions that are still valid, extract them into `docs/architecture` first, then delete the originals.

## Staleness checks (CI)

Each check is limited to a scan scope so false positives do not blow up the allowlist:

| Check | Scope | Problem addressed |
|---|---|---|
| `docs-paths` | docs (everything except zh), README, component READMEs | Old source paths |
| `cmake-options` | **User options** in `CMakeLists.txt` vs `build-options.md` | Missing options |
| `zh-parity` | `docs/` vs `docs/zh/` file sets + navigation ids | Bilingual drift |
| `dead-links` | VitePress build + `brain lint-links` | Broken links |
| `perf-numbers` | `docs/guide`, `docs/js-api`, `docs/c-api`, `docs/architecture`, `README.md` | Unsourced multipliers |

- Internal options (`QZ_PROFILE_LAST`, `*_C99_PATCH`, etc.) need not be documented for users.
- Admit existing violations through an allowlist first and burn it down; a check that stays red long-term is a design failure.
- Fix the one existing brain broken link (`aot-host-builtin-carrier → [[Call]]`) before enabling the check.
- Checks must finish within a few minutes.

## Ownership mechanism

- The PR template gains a "documentation impact" checkbox: when changing interfaces/options/performance/paths, the corresponding docs must be updated or the change explained as unnecessary.
- When a check fails, the PR author fixes it; bypassing via the allowlist is not allowed (the allowlist only permits deletions of entries).
- Take inventory of the zh allowlist before each release.

## Target structure

```text
README.md                 # entry
CHANGELOG.md
docs/
  index.md
  guide/                  # + zh/guide
  js-api/  c-api/         # + zh
  dev/                    # contributor docs (including this design)
  architecture/           # currently valid architecture notes
  assets/ public/ scripts/ .vitepress/
brain/                    # project memory (maintained via the brain CLI)
```

## Migration steps

- **P1 Enable checks**: the five CI checks + PR template, allowlisting existing violations first (fixing the existing broken links along the way).
- **P2 Delete old material**: remove superpowers/archive and similar old docs, and clean up references to them from current docs.
- **P3 Fix stale content**: paths, option tables, performance numbers, driven to zero against the check lists.
- **P4 Deduplicate**: drop the table from the AOT README and point to brain; slim down the README; keep component READMEs scoped to their component.
- **P5 Renavigate**: move dev out of guide; sync the reference area for en/zh.

Merge P1 and P2 into one short cycle to reduce conflicts with code PRs during the migration window; then do P3–P5 in further batches. One PR per step, independently revertable.

## Acceptance criteria

- VitePress build passes with no dead links.
- The five checks run in CI permanently, with zero violations against master (empty allowlist).
- New PRs introduce no new broken links or stale paths (the checks are the metric).
- en/zh file sets match, and the allowlist is within its caps.
- Any performance multiplier can be traced to a run id or a brain baseline page.
- No dated spec/plan/archive directories remain under `docs/`.

## Failure modes (counterexamples first)

- After migration, readers still cannot tell which doc is the currently valid version → the layering did not reach the directories: failure.
- A long-red check gets disabled, or the allowlist only grows → the mechanism has degraded into decoration: failure.
- Checks take over ten minutes or go red on unrelated changes → the team will turn them off, which is worse than not having them.
- zh is left with English placeholders only and the allowlist spirals → bilingual is nominal only: failure.
- Old docs are deleted without cleaning up references → a pile of broken links remains: failure.
