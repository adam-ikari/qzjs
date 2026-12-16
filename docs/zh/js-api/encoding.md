---
title: TextEncoder / TextDecoder
description: qzjs 中的编码 API —— TextEncoder、TextDecoder、UTF-8 编码/解码、流式解码与致命错误模式。
---

# TextEncoder / TextDecoder

WHATWG Encoding API，用于在字符串和字节数组之间使用标准字符编码进行转换。

## 全局对象

| 全局对象 | 描述 |
|--------|-------------|
| `TextEncoder` | 将字符串编码为 UTF-8 `Uint8Array` |
| `TextDecoder` | 将 `Uint8Array` 解码回字符串 |

## TextEncoder

### 构造函数

```js
let encoder = new TextEncoder();  // 始终为 UTF-8
```

`TextEncoder` 构造函数不接受参数——UTF-8 是唯一支持的编码。

### encode()

```js
let encoded = encoder.encode('Hello, 世界!');
// Uint8Array: [72, 101, 108, 108, 111, 44, 32, 228, 184, 150, 231, 149, 140, 33]

let bytes = encoder.encode('{"key":"value"}');
// 用作请求体
await fetch('/api', { method: 'POST', body: bytes });
```

### encodeInto()

直接编码到已有的 `Uint8Array` 中：

```js
let buffer = new Uint8Array(1024);
let result = encoder.encodeInto('Hello', buffer);
console.log(result.read);    // 5（已读取的字符数）
console.log(result.written); // 5（已写入的字节数）
```

返回 `{ read: number, written: number }`，其中 `read` 计 UTF-16 代码单元、`written` 计字节。缓冲区太小时，编码在最后一个放得下的字符处停止，两个数字都只覆盖这段前缀。

### encoding 属性

```js
console.log(encoder.encoding); // "utf-8"
```

## TextDecoder

### 构造函数

```js
let decoder = new TextDecoder();             // UTF-8（默认）
let decoder2 = new TextDecoder('utf-8');     // 显式 UTF-8
let decoder3 = new TextDecoder('ascii');     // windows-1252 别名（需 QZ_WITH_NONUTF_ENCODINGS）
let decoder4 = new TextDecoder('latin1');    // windows-1252 别名（需 QZ_WITH_NONUTF_ENCODINGS）
```

### 选项

```js
let decoder = new TextDecoder('utf-8', {
    fatal: false,           // false = 将无效字节替换为 U+FFFD
                            // true  = 遇到无效输入时抛出 TypeError
    ignoreBOM: false        // false = 如果存在 BOM 则去除
                            // true  = 将 BOM 保留在输出中
});
```

### decode()

```js
let bytes = new Uint8Array([72, 101, 108, 108, 111]);
let text = decoder.decode(bytes);  // "Hello"

// 部分解码（流式）
let text1 = decoder.decode(chunk1, { stream: true });  // 部分解码
let text2 = decoder.decode(chunk2, { stream: true });  // 更多数据
let text3 = decoder.decode();                           // 刷新
```

当 `stream: true` 时，缓冲区末尾不完整的多字节序列会被保留到下一次调用。这对于解码流式 HTTP 响应至关重要。

### encoding 属性

```js
console.log(decoder.encoding); // "utf-8"
```

## 支持的编码

| 编码 | TextEncoder | TextDecoder | 备注 |
|----------|------------|-------------|-------|
| `utf-8` | ✅ | ✅ | 默认，完整 Unicode |
| `windows-1252`（`ascii`、`latin1`、`iso-8859-1` 等标签） | ❌ | ✅ 仅在 `QZ_WITH_NONUTF_ENCODINGS` 下 | WHATWG 标签集合；`ascii` 与 `latin1` 都是 windows-1252 的别名，不是独立编码 |

没有 `hex` 或 `base64` 的 TextDecoder。

## 常见模式

### 字符串 ↔ 字节

```js
// 字符串转字节
let bytes = new TextEncoder().encode('Hello');

// 字节转字符串
let text = new TextDecoder().decode(bytes);
```

### 流式解码（用于 fetch 响应）

```js
let response = await fetch('https://example.com/large-text');
let reader = response.body.getReader();
let decoder = new TextDecoder();
let result = '';

while (true) {
    let { done, value } = await reader.read();
    if (done) break;
    result += decoder.decode(value, { stream: true });
}
result += decoder.decode(); // 刷新剩余字节
```

### 在 Crypto 中使用 TextEncoder

```js
let keyData = new TextEncoder().encode('my-secret-key');
let hash = await crypto.subtle.digest('SHA-256', keyData);
```

## 注意事项

- `TextEncoder` 仅支持 UTF-8 输出（符合规范）
- `TextDecoder` 默认支持 `utf-8`；`latin1` / `windows-1252` 标签需要 `QZ_WITH_NONUTF_ENCODINGS`。未知标签在非 fatal 时回退到 UTF-8，`{ fatal: true }` 时抛 `RangeError`
- `TextEncoderStream` 与 `TextDecoderStream` 可用（基于 Streams 实现）
- BOM 处理：UTF-8 BOM（0xEF 0xBB 0xBF）默认被去除，除非设置 `ignoreBOM: true`