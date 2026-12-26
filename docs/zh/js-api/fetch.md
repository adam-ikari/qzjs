---
title: fetch
description: qzjs 中的 fetch API —— HTTP 和 HTTPS 请求、请求头、流式响应、AbortController 以及 WinterTC 兼容性。
---

# fetch API

WHATWG Fetch API，支持流式传输与分块传输解码。

## 全局对象

| 全局对象 | 类型 | 描述 |
|--------|------|-------------|
| `fetch(input, init?)` | function | 发起 HTTP 请求，返回 `Promise<Response>` |
| `Headers` | class | 不区分大小写的 HTTP 请求头容器 |
| `Request` | class | HTTP 请求表示 |
| `Response` | class | HTTP 响应表示 |

## fetch()

```js
let response = await fetch('https://example.com/api/data', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ key: 'value' }),
    signal: controller.signal
});
```

### 参数

| 参数 | 类型 | 描述 |
|-----------|------|-------------|
| `input` | `string \| Request` | URL 或 Request 对象 |
| `init.method` | `string` | HTTP 方法（默认：`"GET"`） |
| `init.headers` | `Headers \| object \| [string, string][]` | 请求头 |
| `init.body` | `string \| Uint8Array \| ArrayBuffer \| ReadableStream \| null` | 请求体 |
| `init.redirect` | `string` | `'follow'`（默认，最多 20 跳）/ `'manual'`（返回 `opaqueredirect`）/ `'error'`（3xx 抛 `TypeError`） |
| `init.keepalive` | `boolean` | keep-alive 提示（默认：`false`） |
| `init.cache` | `string` | 缓存模式（默认：`'default'`） |
| `init.mode` | `string` | 请求模式（默认：`'cors'`） |
| `init.credentials` | `string` | 凭据策略（默认：`'same-origin'`） |
| `init.signal` | `AbortSignal` | 用于取消的中止信号 |

### Response 对象

```js
let response = await fetch('https://example.com');

response.status;       // 200
response.statusText;   // "OK"
response.ok;           // true（状态码 200-299）
response.headers;      // Headers 实例
response.url;          // 请求 URL
response.type;         // "default"、"error"、"opaqueredirect"
response.body;         // ReadableStream 或 null
response.bodyUsed;     // 在消费之前为 false

// 消费响应体
let text = await response.text();
let json = await response.json();
let buffer = await response.arrayBuffer();

// 静态方法
let errResponse = Response.error();
let redirect = Response.redirect('https://other.com', 302);
let jsonResponse = Response.json({ ok: true });
```

## Headers

```js
let headers = new Headers();
headers.set('Content-Type', 'application/json');
headers.append('Accept', 'text/html');
headers.get('Content-Type');    // "application/json"
headers.has('Content-Type');    // true
headers.delete('Accept');

// 迭代
for (let [name, value] of headers) {
    console.log(name, value);
}

// 从对象构造
let h = new Headers({ 'X-Custom': 'value' });

// 从已有的 Headers 构造
let copy = new Headers(h);

// 从键值对数组构造
let fromPairs = new Headers([['Content-Type', 'text/plain']]);
```

## 流式响应

响应体通过 `ReadableStream` 流式传输（当传输层支持流式时）：

```js
let response = await fetch('https://example.com/large-file');
let reader = response.body.getReader();

while (true) {
    let { done, value } = await reader.read();
    if (done) break;
    console.log('收到数据块:', value.length, '字节');
}
```

## 中止请求

```js
let controller = new AbortController();

// 5 秒后中止
setTimeout(() => controller.abort(), 5000);

try {
    let response = await fetch('https://slow-server.com', {
        signal: controller.signal
    });
} catch (err) {
    if (err.name === 'AbortError') {
        console.log('请求已被中止');
    }
}
```

## 错误处理

```js
try {
    let response = await fetch('https://invalid.url');
    if (!response.ok) {
        throw new Error(`HTTP ${response.status}: ${response.statusText}`);
    }
    let data = await response.json();
} catch (err) {
    if (err instanceof TypeError) {
        console.error('网络错误:', err.message);
    } else {
        console.error('其他错误:', err);
    }
}
```

## 注意事项

- 仅支持 HTTP/HTTPS 协议（不支持 `file://`、`data://`）
- 仅支持 HTTP/HTTPS 协议（不支持 `file://`、`data://`）
- 默认跟随重定向（`init.redirect` 默认 `'follow'`，最多 20 跳；`Location` 相对响应 URL 解析，301/302/303 按规范把 POST 改为 GET）。`redirect: 'manual'` 返回 `opaqueredirect` 响应；`redirect: 'error'` 遇到 3xx 抛 `TypeError`
- `Headers.get(name)` 只在头不存在时返回 `null`——存在但值为空的头返回 `''`
- `Request`/`Response` 构造器校验输入：`method` 必须是合法 HTTP token（非空、无空白），URL 必须是绝对地址，`status` 必须是 200–599 的整数（`Response.error()` 内部用 status 0）
- `request.arrayBuffer()` / `response.arrayBuffer()` 返回真实 `ArrayBuffer`；`request.blob()` / `response.blob()` 返回 `Blob` 实例（带响应体的 content-type）
- 请求体接受字符串、`Uint8Array`、`ArrayBuffer` 或 `ReadableStream`（传输时序列化为字节）
- 请求头行最大长度为 4096 字节（实现限制）