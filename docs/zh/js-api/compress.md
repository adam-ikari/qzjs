---
title: compress
description: qzjs 的压缩 —— CompressionStream 与 DecompressionStream，经 miniz 支持 gzip、deflate、deflate-raw。
---

# 压缩 API

WHATWG 的 `CompressionStream` / `DecompressionStream` 接口，由原生 miniz
扩展支撑。`CompressionStream` 压缩写入的块；`DecompressionStream` 反向操作。

## 全局

| Global | 类型 | 说明 |
|--------|------|------|
| `CompressionStream` | class | 压缩写入块的变换流。 |
| `DecompressionStream` | class | 解压写入块的变换流。 |

两者都是标准 [Streams](/zh/js-api/streams)——暴露 `.readable` 与 `.writable`，
可被 pipe 进管道。

## new CompressionStream(format)

创建压缩变换。`format` 默认 `'gzip'`。

| 格式 | 线上格式 |
|--------|-------------|
| `'gzip'` | gzip 包装（10 字节头 + DEFLATE + CRC32 + ISIZE） |
| `'deflate'` | zlib 包装（2 字节头 + DEFLATE + Adler-32 尾） |
| `'deflate-raw'` | 裸 DEFLATE，无包装 |

```js
let cs = new CompressionStream('gzip');
let rs = new ReadableStream({ start(c) { c.enqueue(new TextEncoder().encode('hello world')); c.close(); } });
let chunks = [];

await rs
  .pipeThrough(cs)
  .pipeTo(new WritableStream({ write(c) { chunks.push(c); } }));

let gzipBytes = chunks[0]; // gzip 压缩数据的 Uint8Array
```

## new DecompressionStream(format)

创建解压变换。`format` 默认 `'gzip'`，必须与产生数据的包装匹配
（`'gzip'`、`'deflate'` 或 `'deflate-raw'`）。

```js
let ds = new DecompressionStream('gzip');
let rs = new ReadableStream({ start(c) { c.enqueue(gzipBytes); c.close(); } });
let out = [];

await rs
  .pipeThrough(ds)
  .pipeTo(new WritableStream({ write(c) { out.push(c); } }));

let text = new TextDecoder().decode(out[0]); // "hello world"
```

不支持的格式名抛 `Error: CompressionStream: unsupported format: <fmt>`（`DecompressionStream:` 同理）。

## 与 HTTP 管道配合

典型用法是压缩 fetch 响应体：

```js
let res = await fetch('https://example.com/big.json');
let decompressed = res.body.pipeThrough(new DecompressionStream('gzip'));
let text = await new Response(decompressed).text();
```

## 构建选项

压缩功能要求构建时 `QZ_WITH_COMPRESS=ON`（默认）。关闭时这些类仍存在，但可读侧会报 `TypeError: Native compression extension not available`。见[构建选项](/zh/guide/build-options)。

## 说明

- 原生实现是 `miniz`。
- 输入分块应为 `Uint8Array` 或 `ArrayBuffer`（其它类型经 `new Uint8Array(...)` 转换）。
- 一次性处理：流关闭前完整输入都留在内存里，因此超大流不受内存上限约束。
- 畸形的、截断的或空的 DEFLATE 输入会让可读侧报错（有迭代次数上限），而不是产出部分输出或永久挂起。
- `serve()` 的 HTTP handler 可用 `CompressionStream` 生成 `Content-Encoding: gzip`
  响应（见 [serve](/zh/js-api/serve) 与
  [httpserver 示例](https://github.com/adam-ikari/qzjs/tree/master/examples/httpserver)）。
