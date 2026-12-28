---
title: Worker
description: qzjs 的 Web Worker API —— Worker 类、postMessage、terminate、worker 侧全局与消息传递。
---

# Worker API

W3C 风格的 `Worker` 类，由真实的 qzjs 运行时线程支撑。每个 worker 是各自的
`qz_t`，拥有自己的线程、事件循环与 JS 运行时（执行模型 A）。

## 全局

| Global | 类型 | 说明 |
|--------|------|------|
| `Worker` | class | 派生一个运行脚本文件的 worker 线程。 |

## new Worker(url)

同步加载脚本并派生 worker 线程。构造器阻塞直到 worker 就绪，然后返回一个
以 worker id 为键的实例。

```js
let w = new Worker('file:///app/tasks.js');
w.onmessage = (ev) => console.log('result:', ev.data);
w.postMessage({ op: 'sum', values: [1, 2, 3] });
```

**v1 限制：** 只接受 `file://` URL——脚本经宿主文件系统读取，因此当前版本
worker 仅限本地。

脚本加载失败或线程派生失败时抛 `Error`。

## Worker 实例

| 成员 | 类型 | 说明 |
|--------|------|------|
| `postMessage(value)` | `function` | 向 worker 发消息。值被 [structured-clone](/zh/js-api/structured-clone) 成字节并异步投递。 |
| `terminate()` | `function` | 停止 worker。停止其事件循环并在父销毁时 join 线程。 |
| `onmessage` | `callback` | 触发 `MessageEvent`，其 `data` 由 worker 的回复反序列化而来。 |
| `onmessageerror` | `callback` | worker 消息反序列化失败时触发 `MessageEvent('messageerror')`。 |
| `addEventListener(type, cb, options?)` / `removeEventListener(type, cb)` | `function` | Worker 实例上 `message`、`error`、`messageerror` 的标准事件注册。 |
| `onerror` | `callback` | worker 脚本顶层抛出时触发。`event.data` 是 `{ type: 'error', error: <message> }`。 |

```js
let w = new Worker('file:///app/counter.js');

w.onmessage = (ev) => {
  console.log('worker said:', ev.data);
};

w.onerror = (ev) => {
  console.error('worker crashed:', ev.data.error);
};

w.postMessage('increment');
// ...稍后...
w.terminate();
```

## Worker 侧全局

worker 脚本里可用以下全局（worker 运行时具备完整 [JS API](/zh/js-api/) 面，另加这些）：

| Global | 说明 |
|--------|------|
| `postMessage(value, transfer?)` | 向父线程发消息。支持 `MessagePort` 与 `ArrayBuffer` 的 structured-clone transfer。 |
| `onmessage` / `addEventListener('message', …)` | 接收父线程的消息。回调收到带 `data` 的 `MessageEvent`。 |
| `close()` | 在 worker 内部终止自己。 |
| `importScripts(...urls)` | 同步加载并运行额外脚本。v1 仅 `file://`。 |

```js
// tasks.js
onmessage = (ev) => {
  let { op, values } = ev.data;
  if (op === 'sum') {
    postMessage(values.reduce((a, b) => a + b, 0));
  } else if (op === 'die') {
    close();
  }
};
```

## 消息传递

- 消息以 [structured-clone](/zh/js-api/structured-clone) 字节经各线程的入站队列传递。
- 父 → worker 的投递经 `__qz_dispatch__`，worker 侧引导垫片反序列化并触发 `MessageEvent`。
- `MessagePort` 可随消息 transfer（父→worker 与 worker→父均可），也支持线程间多跳转发。

## 错误处理

- 进程内（THREAD）后端：worker 脚本顶层异常会先派发 `ErrorEvent`（触发 worker 自己的 `onerror`），再通知父线程的 `onerror`（`event.data = { type: 'error', error: <message> }`）。默认 PROCESS 后端（ISOLATED）则把异常打到 stderr（`qzjs-rt: script error: ...`），worker 与父线程的 `onerror` 都不会被通知。
- worker 发来的消息反序列化失败 → 父 Worker 实例派发 `messageerror`（`w.onmessageerror` 或 `addEventListener('messageerror', …)`）。
- worker 是独立运行时：未捕获的错误不会拖垮父线程。

## 说明

- 每个 worker 是独立 OS 线程 + 独立事件循环，适合 CPU 密集或阻塞性工作，不阻塞主运行时。
- 脚本在构造时同步加载，路径必须已存在于宿主文件系统。
- v1 不做 worker 池、module worker（`type: 'module'`）或按 `navigator.hardwareConcurrency` 伸缩。
- 后端可选 `THREAD`（进程内线程）或 `PROCESS`（fork+exec 独立进程）；构建时或运行时配置决定，语义等价。
