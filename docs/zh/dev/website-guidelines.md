# 网站规范

如何构建、编辑和部署 qzjs 文档网站。

## 技术栈

- **VitePress** —— 静态站点生成器
- **Mermaid** —— 架构图（通过 `vitepress-plugin-mermaid`）
- **Node.js** —— 构建工具链（`npm run build`）
- **GitHub Pages** —— 托管（推送到 master 时自动部署）

## 快速开始

```bash
cd docs
npm install        # 仅首次
npm run dev        # 开发服务器 http://localhost:5173/qzjs/
npm run build      # 生产构建 → ../build/docs-dist/
npm run preview    # 预览生产构建
```

## 内容规则

### 页面结构

每个 `.md` 文件都必须有 frontmatter：

```yaml
---
title: 页面标题
description: SEO 描述 —— 面向搜索引擎的一句话摘要。
---
```

### 语言

- **英文**页面放在 `docs/` 根目录
- **中文**页面放在 `docs/zh/`（镜像目录结构）
- 新增英文页面时，立即创建中文版本
- 两个版本都必须加入 `docs/.vitepress/config.mjs` 侧边栏

### 写作风格

- 代码块必须标注语言：` ```c `、` ```js `、` ```bash `
- 技术标识符在翻译中保持不变（C99、CMake、QuickJS-ng、WinterTC、WAMR）
- 用根相对路径链接其他页面：`/guide/quickstart`、`/zh/guide/quickstart`
- 不暴露内部实现细节（桥接内部）
- C API 参考位于 `/c-api/`，但**不**在主导航中——它是给嵌入者的

### SEO

- 每个页面必须有唯一的 `<title>`（来自 frontmatter）和 `<meta description>`
- sitemap 由 `docs/scripts/generate-sitemap.mjs` 自动生成（构建后运行）
- robots.txt 自动生成
- Open Graph 标签在 `config.mjs` 的 head 段配置
- 首页带 Schema.org `SoftwareApplication`

## 导航

侧边栏结构定义在 `docs/.vitepress/config.mjs`：

```js
const sidebar = {
  guide: [...],   // 入门、核心概念、进阶
  jsApi: [...],   // Web API、平台 API、数据与事件
}
const nav = [
  { text: 'Guide', link: '/guide/' },
  { text: 'JS API', link: '/js-api/' },
  { text: 'GitHub', link: 'https://github.com/adam-ikari/qzjs' },
]
```

**规则：**
- C API 页面存在但**不**在导航中（仅供嵌入者搜索）
- 中文导航镜像英文，但标签为中文
- 每个新页面都必须加入 en 和 zh 两个侧边栏

## 新增页面

1. 创建带 frontmatter 的 `docs/section/new-page.md`
2. 加入 `docs/.vitepress/config.mjs` 侧边栏（en 部分）
3. 加入 `docs/.vitepress/config.mjs` 侧边栏（zh 部分）
4. 创建中文翻译 `docs/zh/section/new-page.md`
5. 构建：`cd docs && npm run build` —— 必须显示 0 个死链
6. 确认 sitemap URL 数量正确增加
7. 提交并推送 —— GitHub Pages 自动部署

## Polyfill 重新构建

编辑 `src/polyfill/src/*.js` 时：

```bash
cd src/polyfill
QJSC=../../build/deps/quickjs-ng/qjsc npm run build
# 这会重新生成 build/<bin>/generated/polyfill/polyfill_<mode>.c（rodata
# 默认：polyfill_default.c）—— 中间产物从不落在 src/。
# 然后重新构建 qzjs：cmake --build build
```

## 提交前检查清单

- [ ] `npm run build` 通过，0 个死链
- [ ] 新页面有 frontmatter（title + description）
- [ ] en 和 zh 两个版本都存在（或明确决定跳过 zh）
- [ ] 两种语言的侧边栏条目都已添加
- [ ] 代码块有语言标注
- [ ] 没有暴露内部实现细节
- [ ] 链接使用根相对路径
- [ ] 面向用户的内容中不出现 "polyfill"（改用 "WinterTC 运行时"）
