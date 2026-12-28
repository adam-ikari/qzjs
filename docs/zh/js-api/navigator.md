---
title: navigator
description: qzjs 中的 navigator API —— 平台与运行时信息、用户代理以及硬件并发数。
---

# navigator

WinterTC `navigator` 全局对象，提供运行时标识和硬件并发数。相比浏览器的 `navigator` 非常精简——没有 DOM，没有用户代理嗅探。

## 全局对象

| 全局对象 | 类型 | 描述 |
|--------|------|-------------|
| `navigator` | `Navigator` | 运行时信息 |

## 属性

### `navigator.hardwareConcurrency`

宿主 CPU 数的只读快照。Linux 上默认在运行时创建时读取一次
`_SC_NPROCESSORS_ONLN`；宿主可通过 `qz_config_t.hardware_concurrency`
覆盖（0 = 自动）。严格模式返回 `1`。

```js
console.log('CPU 核心数:', navigator.hardwareConcurrency); // 例如 12
```

用于确定工作线程池的大小：

```js
let parallelism = Math.min(8, navigator.hardwareConcurrency);
let results = await Promise.all(
    Array(parallelism).fill(0).map((_, i) => processBatch(i))
);
```

### `navigator.userAgent`

运行时标识字符串。

```js
console.log(navigator.userAgent);
// "qzjs/1.0" 或类似内容
```

这是有意精简的——不是类似浏览器的 user agent 字符串。确切的格式可能在不同 qzjs 版本之间变化。

## 错误上报

### `reportError(error)`

全局函数（不是 `navigator` 上的方法）。向 `globalThis` 分发一个 `ErrorEvent`，触发所有 `error` 事件监听器：

```js
try {
    throw new Error('出了点问题');
} catch (err) {
    reportError(err);
}
```

## 不包含的内容

以下浏览器特定的 `navigator` 属性**不可用**：

- `navigator.languages`
- `navigator.cookieEnabled`
- `navigator.geolocation`
- `navigator.clipboard`
- `navigator.mediaDevices`

以下属性存在：`navigator.language`（`'en-US'`）、`navigator.platform`（`'wintercg'`）、`navigator.onLine`（`true`）、`navigator.serviceWorker`、`navigator.storage`。

## 注意事项

- `hardwareConcurrency` 只读；严格模式返回 `1`
- 不支持 `navigator.sendBeacon()` —— 请手动使用 `fetch()` 实现 `keepalive` 语义