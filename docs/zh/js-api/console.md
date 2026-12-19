---
title: console
description: qzjs 中的 console API —— console.log、console.error、console.warn 以及结构化日志。
---

# console API

WHATWG Console 标准，用于日志记录和调试。

## 全局对象

| 全局对象 | 类型 | 描述 |
|--------|------|-------------|
| `console` | object | 日志记录和调试接口 |

## 方法

### `console.log(...args)`

记录信息性消息。参数在输出中以空格分隔。

```js
console.log('你好，世界！');
console.log('值:', 42, '状态:', true);
console.log({ key: 'value' });  // 对象会被序列化
```

### `console.info(...args)`

与 `console.log` 输出相同（都用 INFO 级别）。

```js
console.info('服务器已在端口 8080 上启动');
```

### `console.warn(...args)`

记录警告消息（写入 stderr）。

```js
console.warn('调用了已弃用的 API');
```

### `console.error(...args)`

记录错误消息（写入 stderr）。

```js
console.error('连接数据库失败');
console.error('错误详情:', err.message, err.stack);
```

### `console.debug(...args)`

记录调试消息。

```js
console.debug('请求头:', JSON.stringify(headers));
```

## 日志级别

每个方法映射到一个数字日志级别，只用于选择输出流（`>= 2` → stderr）；级别本身不会打印：

| 方法 | 级别 | 值 |
|--------|-------|-------|
| `console.debug()` | DEBUG | 0 |
| `console.log()` / `.info()` | INFO | 1 |
| `console.warn()` | WARN | 2 |
| `console.error()` | ERROR | 3 |

## 实现

`console.*` 通过运行时的 `pal.log(level, message)` 原语输出：`log` / `info` / `debug` 写入标准输出，`warn` / `error` 写入标准错误，每条一行且不带级别前缀（与 node/deno 输出一致）。console 没有宿主回调。

## 格式化

Logger 操作遵循 Console 标准。第一个参数是含格式说明符的字符串时，按后续参数替换：`%s`（字符串）、`%d` / `%i`（数字 / 整数）、`%f`（浮点）、`%o`（详细对象）、`%O`（对象）、`%c`（消耗参数，不输出）和 `%%`。没有剩余参数时说明符原样输出。其余参数用空格连接追加。

值使用紧凑的 inspect 形式而不是 JSON：`{a: 1, b: 'x'}`、`[1, 2]`、`Map(1) {'k' => 1}`、`Set(2) {1, 2}`、`Uint8Array(2) [1, 2]`、`[Function: fn]`、循环引用 `[Circular *1]`，错误打印 `Error: message` 加堆栈。嵌套超过两层（`dir()` 和 `%O` 为三层）打印 `[Object]` / `[Array]`。

## 注意事项

- 完整方法集：`log`、`info`、`debug`、`warn`、`error`、`assert`、`clear`、`count`、`countReset`、`dir`、`dirxml`、`group`、`groupCollapsed`、`groupEnd`、`table`、`time`、`timeLog`、`timeEnd`、`trace`。
- `group` / `groupCollapsed` 会缩进其后的输出直到 `groupEnd`；`table` 渲染对齐的表格；`trace` 输出 `Trace:` 前缀。
- `clear()` 是空操作：文本流无法清空。
- `time` / `timeLog` / `timeEnd` 按 label 共享计时器，缺失时告警；同一 label 再次 `time` 保留第一次的起点。
- 日志级别是内部的：输出不带 `[WARN]` / `[ERROR]` / `[DEBUG]` 前缀。Node 的 `Console` 类不属于这个命名空间，由 node-compat 层提供。
