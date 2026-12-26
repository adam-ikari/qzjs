---
title: performance
description: qzjs 中的 performance API —— performance.now() 用于高精度时间戳和性能测量。
---

# performance

高精度时间测量 API。提供 `now()`、`timeOrigin` 以及 `mark()`/`measure()` 用于性能分析。

## 全局对象

| 全局对象 | 类型 | 描述 |
|--------|------|-------------|
| `performance` | `Performance` | 时间测量接口 |
| `PerformanceObserverEntryList` | `object` | 传给 PerformanceObserver 回调的条目列表（`getEntries*`） |

## performance.now()

返回相对于运行时启动的高精度时间戳，单位为毫秒（微秒精度）。

```js
let start = performance.now();

// ... 执行工作 ...

let elapsed = performance.now() - start;
console.log(`操作耗时 ${elapsed.toFixed(3)}ms`);
```

返回值是 `DOMHighResTimeStamp`（双精度浮点数）。它相对于 `performance.timeOrigin`。

## performance.timeOrigin

在 qzjs 中恒为 `0`：`now()` 本身已相对于运行时高分辨率时钟的原点，且不跟踪墙钟纪元。

```js
performance.timeOrigin + performance.now(); // 不等价于 Date.now()
```

## performance.mark(name)

记录一个命名时间戳：

```js
performance.mark('start-work');

// ... 执行工作 ...

performance.mark('end-work');
```

## performance.measure(name, startMark?, endMark?)

测量两个标记之间的持续时间：

```js
performance.mark('a');
// ... 工作 ...
performance.mark('b');

let measure = performance.measure('work', 'a', 'b');
console.log('持续时间:', performance.getEntriesByName('work')[0].duration, 'ms');

// 不带标记：测量自 timeOrigin 以来的时间
let fullTime = performance.measure('total');
```

### measure() 返回值

`measure()` 返回 `undefined`。记录下来的条目会保留，可用 `performance.getEntriesByName('work')` 取回：

```js
{
    name: 'work',
    entryType: 'measure',
    startTime: 1234.567,
    duration: 456.789
}
```

## 性能测量模式

```js
function benchmark(fn, iterations = 1000) {
    let start = performance.now();

    for (let i = 0; i < iterations; i++) {
        fn();
    }

    let total = performance.now() - start;
    return {
        total: total,
        avg: total / iterations,
        opsPerSec: iterations / (total / 1000)
    };
}

let result = benchmark(() => {
    crypto.getRandomValues(new Uint8Array(32));
});
console.log(`${result.opsPerSec.toFixed(0)} 次/秒`);
```

## 注意事项

- 使用平台的高分辨率单调时钟（`pal.hrtime`），不可用时回退到毫秒级 `pal.timeNow()`
- `now()` 返回双精度毫秒数，有 `hrtime` 时保留亚毫秒精度
- `performance.now()` 单调递增（永不倒退）
- 已实现 `mark()`、`measure()`、`getEntries()`、`getEntriesByName()`、`getEntriesByType()`、`clearMarks()`、`clearMeasures()`
- `PerformanceObserver` 存在，但同步派发（在 `mark()`/`measure()` 调用内送达，而非微任务）
- 不支持 `performance.clearResourceTimings()`、`performance.toJSON()`、`performance.memory`、`performance.timing`