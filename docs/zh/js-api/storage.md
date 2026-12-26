---
title: storage
description: qzjs 中的存储 API —— 使用 getItem、setItem、removeItem 和 clear 进行键值持久化。
---

# storage — 键值存储 API

qzjs 扩展 API，用于持久化键值存储。作为 `qzjs.storage` 上的方法暴露。

## 全局对象

| 全局对象 | 描述 |
|--------|-------------|
| `qzjs.storage` | 键值存储命名空间 |

## 方法

### `qzjs.storage.get(key)`

按键检索值。

```js
let token = await qzjs.storage.get('auth_token');
if (token) {
    console.log('令牌:', token);
} else {
    console.log('未认证');
}
```

返回：`Promise<string | null>`。如果键不存在则返回 `null`。

### `qzjs.storage.set(key, value)`

按键存储值。如果键已存在则覆盖。

```js
await qzjs.storage.set('auth_token', 'eyJhbGci...');
await qzjs.storage.set('last_login', new Date().toISOString());
await qzjs.storage.set('settings', JSON.stringify({ theme: 'dark' }));
```

返回：`Promise<void>`。

### `qzjs.storage.delete(key)`

删除一个键值对。

```js
await qzjs.storage.delete('auth_token');
```

返回：`Promise<void>`。键不存在时以字符串 `'not found'` reject。

## 完整示例

```js
// 会话管理
async function login(username, password) {
    let response = await fetch('https://api.example.com/login', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ username, password })
    });
    let data = await response.json();

    await qzjs.storage.set('auth_token', data.token);
    await qzjs.storage.set('user', JSON.stringify(data.user));

    return data.user;
}

async function logout() {
    await qzjs.storage.delete('auth_token');
    await qzjs.storage.delete('user');
}

async function getUser() {
    let userData = await qzjs.storage.get('user');
    return userData ? JSON.parse(userData) : null;
}
```

## 存储 vs. 文件系统

**storage** 适用于小型、频繁访问的键值对（配置、令牌、用户偏好）。**fs** 适用于较大的文档、脚本或结构化数据文件。

| 特性 | qzjs.storage | qzjs.fs |
|---------|-------------|---------|
| 数据模型 | 键值 | 文件路径 |
| 值大小 | 小型（通常 < 4KB） | 最大到可用内存 |
| 原子性 | 单键操作 | 读取-修改-写入 |
| 使用场景 | 令牌、设置、缓存 | 脚本、文档、配置文件 |
| 后端调用 | `storage_get/set/del` | `fs_read/write/remove` |

## 存储后端

`qzjs.storage.*` 解析到运行时自有的内存键值映射（在 `uv_io.c` 中实现，首次使用时惰性分配，默认容量 128 条）。只有一种实现且无持久化 — 存储仅在运行时存活期间存在，重启后丢失。你依赖的键应在启动时（重新）初始化（例如在 `initial_script` 中）。


## localStorage / sessionStorage

qzjs 同时暴露标准 Web Storage 全局 `localStorage` 与 `sessionStorage`
（首次访问时惰性安装）。与 `qzjs.storage`（内存态、每运行时）不同，
`localStorage` **跨运行时重启持久化**——由磁盘文件支撑（默认
`~/.qzjs/localstorage.json`），而 `sessionStorage` 是每运行时的副本。

```js
localStorage.setItem('token', 'abc123');   // 运行时销毁后仍存在
const v = localStorage.getItem('token');   // 'abc123'

sessionStorage.setItem('temp', 'x');        // 运行时销毁后消失
```

两者都支持标准 `getItem` / `setItem` / `removeItem` / `clear` 方法以及
`length` / `key(i)` 枚举。需要跨越运行时生命周期的状态用 `localStorage`；
临时的进程内键值对用 `qzjs.storage`。

### Worker 内

PROCESS 后端 worker 里这两个全局是主运行时存储区的同步代理（主运行时是唯一所有者）；THREAD 后端 worker 不挂载它们，符合保守的无 DOM 默认。后端差异见 [Workers](/zh/js-api/worker)。

## 注意事项

- 存储是**每个运行时独立的**（同一运行时的所有上下文共享），不是每个上下文独立
- 键没有 TTL / 过期时间（请使用时间戳自行实现）
- 键没有固定长度限制（按 C 字符串存储）
- 值是字符串——使用 `JSON.stringify()` 序列化对象
- 错误以普通字符串 reject（`'not found'`、`'storage full'`、`'invalid key'`），不是 `Error` 对象
- 达到容量上限后（默认 128 条）`set` 以 `'storage full'` reject
- 存储数据不会静态加密（如有需要请使用 `crypto.subtle.encrypt`）