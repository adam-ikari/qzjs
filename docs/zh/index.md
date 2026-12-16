---
layout: home

hero:
  name: "Qz.js"
  text: "在 C 程序里嵌入 JavaScript"
  tagline: 一个小型 C 库：运行带标准 Web API 的 JavaScript，运行时由库自己管理。
  image:
    light: /logo.svg
    dark: /logo-dark.svg
    alt: Qz.js
  actions:
    - theme: brand
      text: 快速开始
      link: /zh/guide/quickstart
    - theme: alt
      text: 宿主集成
      link: /zh/guide/host-integration
    - theme: alt
      text: JS API
      link: /zh/js-api/

features:
  - icon: 🧩
    title: 可嵌入的 C API
    details: "创建不透明运行时（`qz_t`），发 JSON 进去，取 JSON 出来。宿主不直接操作 JS 对象，也不驱动 JS 事件循环。"
  - icon: 🌐
    title: 标准 Web API
    details: "提供与 WinterTC 对齐的全局 API，例如 fetch、crypto.subtle、streams、timers、URL、TextEncoder、WebSocket、fs、serve()。模块预编译为字节码，首次使用时再初始化。"
  - icon: 🔁
    title: 运行时自己管事件循环
    details: "qzjs 自己拥有 libuv 循环和工作线程。默认 ISOLATED 模式下 JS 跑在独立主 RT 进程；THREAD 模式下跑在内部线程。库不会回调宿主代码。"
  - icon: 🪶
    title: 体积小、从源码构建
    details: "严格 C99。运行时和依赖都通过 CMake 从源码构建。项目给出的数据：minimal 配置 strip 后约 2.45 MiB，简单脚本启动不到 5 ms。"
  - icon: 🔒
    title: 隔离的运行时实例
    details: "没有全局运行时状态。同一进程里可以跑多个独立的 `qz_t` 实例，支持多上下文和 Worker。"
  - icon: 🧰
    title: 原生扩展
    details: "压缩、加密、文本编解码、WebAssembly 引擎（默认 WAMR，可选 wasm3）作为编译期开关提供。"
  - icon: 🛠️
    title: TypeScript 工具链
    details: "`qzc` 可以把 JavaScript 编译成 QuickJS 字节码，也可以把 TypeScript 编译成 JS loader 加 wasm 模块，由 qzjs 运行。wasm 还可以交给下游工具链生成原生 AOT 或 C 产物。"

---

## 为什么用 qzjs

当 C 程序需要运行用户脚本、插件或业务逻辑时，通常要自己接三样东西：JS 引擎、事件循环、可用的 API 面。

qzjs 把这几块打包成一个库：

- **引擎 + API**：QuickJS-ng（ES2023）加上与 WinterTC 对齐的 Web API 全局对象。
- **执行模型**：运行时自己管理循环和线程；宿主通过邮箱收发 JSON 消息。
- **集成边界**：一组小的 C API（`qz_create`、`qz_post_message`、`qz_recv_message`、`qz_destroy`）。

它不是 Node.js、Bun 这类通用应用运行时，而是给宿主程序嵌入 JavaScript 用的库。

## 快速开始

```bash
# 克隆仓库（含子模块）
git clone --recursive https://github.com/adam-ikari/qzjs.git
cd qzjs

# 配置并构建
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

```c
#include <qzjs/qzjs.h>
#include <stdio.h>

int main(void) {
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = "globalThis.onmessage = function (e) { postMessage(e.data); };";
    qz_t *rt = qz_create(&cfg);   /* 无回调、无 loop 注入 */
    if (!rt) return 1;

    qz_post_message(rt, "{\"cmd\":\"echo\",\"data\":\"hi\"}", 26);

    for (;;) {
        char *json = NULL;
        size_t len = 0;
        int r = qz_recv_message(rt, &json, &len, 5000);
        if (r != 0) break; /* 1 = 超时，-1 = 错误 */
        printf("received: %.*s\n", (int)len, json);
        qz_free_message(json);
    }

    qz_destroy(rt);
    return 0;
}
```

完整步骤见[快速开始](/zh/guide/quickstart)。完整 C 边界说明见[宿主集成](/zh/guide/host-integration)。

## 它怎么接入

```mermaid
flowchart LR
    HOST["宿主应用<br/>你的 C 代码"] <-->|"JSON 入：qz_post_message<br/>JSON 出：qz_recv_message"| RT["qzjs 运行时（qz_t）<br/>自己管理 loop + worker"]
    RT --> JS["QuickJS-ng + Web API<br/>fetch · crypto · streams · timers · fs · ..."]
    RT --> UV["libuv 事件循环"]
```

## 工具链

`qzc` 可以把 TypeScript 编译成在 qzjs 上运行的 loader 和 wasm 模块，也可以把 JavaScript 编译成 QuickJS 字节码。

```bash
# TypeScript -> loader + wasm
build/qzc/ hello.ts -o dist/hello
cd dist && ../build/qzjs hello.js

# JavaScript -> 字节码
build/qzc/ input.js -o output.bc
build/qzjs --bytecode output.bc
```

详见 [TypeScript 编译为 Wasm](/zh/qzc/) 和 [AOT 编译](/zh/guide/aot)。

## 下一步

- [宿主集成](/zh/guide/host-integration) — 把运行时接进真实应用
- [JS API](/zh/js-api/) — 可用的 Web API 与平台模块
- [TypeScript 编译为 Wasm](/zh/qzc/) — 把 TypeScript 编译成 loader 和 wasm
- [AOT 编译](/zh/guide/aot) — 把计算密集的 TypeScript 编译成原生 AOT
