---
title: 文档体系重设计
date: 2026-12-08
status: proposal
scope: 全仓库文档体系（站点 docs/、dev、architecture、brain、README/CHANGELOG）
---

# 文档体系重设计（2026-12-08）

## 结论

按「事实寿命 + 读者」分层，每层只回答一类问题。**文档体系只装当前有效的内容**：
带日期的规格、计划、归档不纳入体系，迁移时从工作树删除（git 历史仍可追溯）。
双语以 en 为源、zh 镜像。用 CI 检查防住已实测到的过时，并用 PR 流程规定责任。

## 现状（实测，master `87dc497d`）

站点 `docs/`：guide 22、js-api 26、c-api 3、dev 4、architecture 2、superpowers 9、
archive 21、zh 55。zh 与 en 基本镜像，仅 6 个 en-only（architecture 2、dev 2、
`CI_FIX_BACKLOG.md`、`qwrt-architecture-design.md`）。其他文档面：根 README、
CHANGELOG、CONTRIBUTING/SECURITY、brain 95 页、组件 README（`src/qzvm/aot`、
`bench/aot-product`、`examples/*`）。

四类问题都有实测证据：

1. **过时**：docs 引用不存在的路径（`src/debugger.c`、`src/context.c`、
   `test/*.mjs` 等，PR #76 修了一批）；`docs/guide/build-options.md` 缺 4 个真实
   CMake 选项（`QZ_PROCESS_MODEL`、`QZ_POLYFILL_MODE`、`QZ_WAMR_MULTI_MODULE`、
   `QZ_WITH_WAMR_DEBUG_INTERP`）；`src/qzvm/aot/README.md` 的 130x/50x/9x 与
   brain 里修正后的数字不一致。
2. **重复**：同一个结论散在 README、docs、brain、组件 README。AOT 性能数字至少
   三份，且互相矛盾。
3. **结构与旧材料混杂**：带日期的 specs/plans 与当前文档同在站点树下；dev 文档
   （Testing/Debugging/Website Guidelines）混在 guide 导航里。
4. **双语**：结构镜像靠人工维持，没有任何检查。

## 目标与非目标

目标：每个事实只有一个 owner；文档可验证；旧材料不再混入；双语同步可检查；
责任落到 PR 流程。

非目标：不追求文档全覆盖；不把 brain 变成用户文档；不重写内容本身的质量；
不保留历史文档层。

## 分层模型

| 层 | 位置 | 读者 | 回答的问题 | 寿命 |
|---|---|---|---|---|
| 0 入口 | `README.md` | 新用户/贡献者 | 这是什么、60 秒怎么跑、去哪看 | 长期 |
| 1 指南 | `docs/guide` + `docs/zh/guide` | 用户 | 怎么用 | 中 |
| 2 参考 | `docs/js-api`、`docs/c-api` + zh | 用户 | 接口契约 | 随 API |
| 3 开发 | `docs/dev`（+ zh） | 贡献者 | 怎么构建、测试、调试、写文档 | 中 |
| 4 架构 | `docs/architecture` | 贡献者 | 系统如何分层、边界在哪 | 长期 |
| 5 记忆 | `brain/` | agent / 维护者 | 为什么、被推翻过什么、时间线 | 永久 |

规则：

- **现状在 docs，理由与历史在 brain。** git 提交历史是唯一的“历史文档”来源。
- README 只做入口，不承载细节表格；细节下沉到 docs 或 brain。
- 组件 README（如 `src/qzvm/aot/README.md`）只写该组件「怎么用」，全局性能结论
  回 brain，不复制数字。

## 单一来源与 brain 边界

判据（可执行）：

- 能被当前代码直接验证的事实（路径、选项、接口、当前性能）→ **docs**。
- 带时间线、被推翻的结论、裁决理由 → **brain**。
- 同一结论只保留一份完整正文，另一处只放链接。

正例：`build-options.md` 写选项与默认值；brain 记“为什么选这个默认值、之前改过几次”。
反例：AOT 性能倍率同时出现在组件 README、guide 和 brain timeline 三处。

性能数字只允许两种写法：带 CI run id 的测量，或指向 brain
`aot-perf-memory-baseline` 的基线页。禁止手抄倍率。

## 双语策略

- en 为源，zh 镜像目录结构。
- `docs/zh` 的文件集合必须与 en 一致；未翻译页允许存在，但 frontmatter 标
  `translation: pending` 并进入白名单。
- **白名单有上限**：同一目录最多 2 项，总数不超过 en 页面数的 10%；每次发布清点，
  超限即失败。
- 两侧导航使用同一批页面 id，由检查脚本从 VitePress 配置中抽取校验。

## 旧文档的处置

`docs/superpowers/{specs,plans}`、`docs/superpowers/*.md`、`docs/archive` 不属于新
体系：

- 迁移时从工作树删除（git 历史保留；需要时 `git log -- path` 找回）。
- 当前文档中指向它们的链接一并删除或改为一句“旧的方案见 git 历史”。
- 仍有效的架构结论，先提炼进 `docs/architecture`，再删除原件。

## 防过时检查（CI）

每条检查限定扫描范围，避免误报把 allowlist 撑爆：

| 检查 | 范围 | 对应问题 |
|---|---|---|
| `docs-paths` | docs（除 zh 外全部）、README、组件 README | 旧源码路径 |
| `cmake-options` | `CMakeLists.txt` 的**用户选项** vs `build-options.md` | 缺选项 |
| `zh-parity` | `docs/` vs `docs/zh/` 文件集合 + 导航 id | 双语漂移 |
| `dead-links` | VitePress build + `brain lint-links` | 断链 |
| `perf-numbers` | `docs/guide`、`docs/js-api`、`docs/c-api`、`docs/architecture`、`README.md` | 无出处的倍率 |

- 内部选项（`QZ_PROFILE_LAST`、`*_C99_PATCH` 等）不要求写进用户文档。
- 先以 allowlist 接入现有违规，逐步清零；检查长期漂红视为设计失败。
- 现有 1 条 brain 断链（`aot-host-builtin-carrier → [[Call]]`）在接入前修掉。
- 检查必须在几分钟内跑完。

## 责任机制

- PR 模板增加「文档影响」勾选项：改接口/选项/性能/路径时，必须更新对应文档或说明不需要。
- 检查失败时由 PR 作者负责修，不能靠 allowlist 绕过（allowlist 只允许删除条目）。
- 发布前清点 zh 白名单。

## 目标结构

```text
README.md                 # 入口
CHANGELOG.md
docs/
  index.md
  guide/                  # + zh/guide
  js-api/  c-api/         # + zh
  dev/                    # 贡献者文档（含本设计）
  architecture/           # 当前有效的架构说明
  assets/ public/ scripts/ .vitepress/
brain/                    # 项目记忆（brain CLI 维护）
```

## 迁移步骤

- **P1 接入检查**：五项 CI 检查 + PR 模板，先 allowlist 现有违规（同时修掉既有断链）。
- **P2 删除旧材料**：删除 superpowers/archive 等旧文档，清理当前文档对它们的引用。
- **P3 修过时内容**：路径、选项表、性能数字，按检查清单清零。
- **P4 去重**：AOT README 删表指向 brain；README 精简；组件 README 限本组件。
- **P5 导航重整**：dev 移出 guide，参考区按 en/zh 同步。

P1 与 P2 合成一个短周期批次，减少迁移期与代码 PR 的冲突；P3–P5 再分批。
每步一个 PR，独立可回滚。

## 验收标准

- VitePress build 通过，无死链。
- 五项检查常驻 CI，且对 master 零违规（allowlist 为空）。
- 新 PR 不引入新的断链或过时路径（检查即指标）。
- en/zh 文件集合一致，白名单在上限内。
- 任一性能倍率都能追到 run id 或 brain 基线页。
- `docs/` 下不再存在带日期的规格/计划/归档目录。

## 失败形态（先写反例）

- 迁移后读者仍分不清哪份文档是当前有效版本 → 分层没落到目录上，失败。
- 检查长期红灯被关闭，或 allowlist 只增不减 → 机制退化为装饰，失败。
- 检查要跑十分钟以上、经常因无关改动变红 → 团队会关掉它，比没有更糟。
- zh 只剩英文占位、白名单失控 → 双语名存实亡，失败。
- 删除旧文档时没有清理引用 → 留下大量断链，失败。
