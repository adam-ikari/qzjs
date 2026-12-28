---
title: 定时器
description: qzjs 中的定时器 API —— setTimeout、clearTimeout、setInterval、clearInterval 以及微任务调度。
---

# 定时器 API

标准的 `setTimeout` / `setInterval`，支持毫秒级精度。由运行时自有 loop 上的 libuv 定时器（`uv_timer_*`）支持（ISOLATED 为 `qzjs-rt` 进程，THREAD 为内部 `qzjs` 线程；约 1ms 精度）。

## 全局对象

| 全局对象 | 描述 |
|--------|-------------|
| `setTimeout(callback, delay, ...args)` | 在 `delay` 毫秒后运行 `callback` |
| `clearTimeout(id)` | 取消一个 timeout |
| `setInterval(callback, delay, ...args)` | 每隔 `delay` 毫秒运行 `callback` |
| `clearInterval(id)` | 取消一个 interval |
| `setImmediate(callback, ...args)` | 在当前 poll 阶段之后运行 `callback`（宿主循环上的零延迟定时器） |
| `clearImmediate(id)` | 取消待执行的 `setImmediate` |
| `requestAnimationFrame(callback)` / `cancelAnimationFrame(id)` | 调度或取消下一帧回调（由运行时定时器循环驱动） |

## setTimeout

```js
// 1 秒后运行
let id = setTimeout(() => {
    console.log('已过 1 秒');
}, 1000);

// 带参数
setTimeout((name, age) => {
    console.log(name, age);
}, 500, 'Alice', 30);

// 在触发前取消
clearTimeout(id);
```

### 延迟范围

延迟被限制在 `0..2147483647`：小于 0 的值和非数字都视为 0（尽快执行）。没有浏览器那种 **4ms 嵌套限制**，所以 `setTimeout(cb, 0)` 链不会随嵌套深度变慢。

### 返回值

`setTimeout` 和 `setInterval` 返回数字句柄（而非对象）。`setTimeout` 的句柄是每个上下文内的槽位下标（`0` 是有效句柄），在清除或触发后会被重用；`setInterval` 的句柄是负数，单调递减、从不重用。两个区间不会冲突，`clearTimeout` / `clearInterval` 都能接受。

## setInterval

```js
// 每 500ms 运行一次
let counter = 0;
let id = setInterval(() => {
    counter++;
    console.log('滴答:', counter);
    if (counter >= 10) clearInterval(id);
}, 500);
```

## clearTimeout / clearInterval

两个函数可以互换使用——`clearTimeout` 可以取消 interval，反之亦然。

```js
let id = setInterval(() => console.log('滴答'), 1000);
clearTimeout(id);  // 同样有效
```

传入无效句柄（已清除、垃圾值）会被静默忽略。

## 定时器生命周期

```
setTimeout(cb, 1000)
    │
    ▼
uv_timer_start(1s, 单次) 在 qzjs 的内部循环上
    │
    ▼  （1000ms 后，循环唤醒）
    │
定时器回调在运行时自有 loop 上触发 → cb() 被调用
```

对于 `setInterval`，uv 定时器会重复；每次触发都会重新运行回调，直到被清除。

## 上下文生命周期

- 定时器在运行时自有 loop 上按上下文管理
- 运行时关闭时（`qz_destroy`）定时器会自动取消
- 没有定时器能跨重启存活 — 请在 `initial_script` 中重新创建它们

## 最大定时器数量

每个上下文最多支持 `QZ_MAX_HANDLES`（256）个并发定时器句柄。在表满时创建定时器会抛出 `RangeError: too many timers`，而不是返回句柄，因此回调永远不会被调用。单次定时器在触发或被清除时释放槽位。

## 注意事项

- 定时器精度即 libuv 的精度（约 1ms）
- 不需要 `queueMicrotask` 包装器——它作为 `globalThis.queueMicrotask` 可用
- `setTimeout(cb, 0)` 在下一个事件循环 tick 时执行，而非立即执行