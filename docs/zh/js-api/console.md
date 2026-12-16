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

参数转换为字符串后用空格连接：字符串和原始类型走 `String()`，对象走 `JSON.stringify()`。`Error` 对象打印 `"Error: message"` 头部加堆栈帧，函数和 symbol 走 `String()`。JSON 无法序列化的值（如循环引用对象）回退到 `String()`。复杂对象最好逐个属性记录。

## 注意事项

- 也存在 `console.trace()`、`console.dir()`、`console.time()` / `timeEnd()`、`console.assert()`、`console.count()`、`console.group()` / `groupEnd()`、`console.table()` 和 `console.clear()`（`table` 打印缩进 JSON，`group` 不缩进，`clear` 是空操作）
- `console.error` 的堆栈跟踪不会自动包含——请显式传递 `err.stack`
- 日志级别是内部的：输出不带 `[WARN]` / `[ERROR]` / `[DEBUG]` 前缀