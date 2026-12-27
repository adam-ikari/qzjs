---
title: navigator
description: The navigator API in qzjs — platform and runtime information, user agent, and hardware concurrency.
---

# navigator

WinterTC `navigator` global providing runtime identification and hardware concurrency. Minimal compared to browser `navigator` — no DOM, no user agent sniffing.

## Global

| Global | Type | Description |
|--------|------|-------------|
| `navigator` | `Navigator` | Runtime information |

## Properties

### `navigator.hardwareConcurrency`

A read-only snapshot of the host CPU count. By default the runtime reads
`_SC_NPROCESSORS_ONLN` once at creation on Linux; the host can override it
through `qz_config_t.hardware_concurrency` (0 = auto). Strict mode returns `1`.

```js
console.log('CPU cores:', navigator.hardwareConcurrency); // e.g. 12
```

Use this for sizing worker pools:

```js
let parallelism = Math.min(8, navigator.hardwareConcurrency);
let results = await Promise.all(
    Array(parallelism).fill(0).map((_, i) => processBatch(i))
);
```

### `navigator.userAgent`

Runtime identifier string.

```js
console.log(navigator.userAgent);
// "qzjs/1.0 (WinterTC)"
```

This is intentionally minimal — not a browser-like user agent string. The exact format may change between qzjs versions.

## Error reporting

### `reportError(error)`

A global function (not a method on `navigator`). Dispatch an `ErrorEvent` to `globalThis`, which triggers any `error` event listeners:

```js
try {
    throw new Error('Something went wrong');
} catch (err) {
    reportError(err);
}
```

## Not Included

The following browser-specific `navigator` properties are **not available**:

- `navigator.languages`
- `navigator.cookieEnabled`
- `navigator.geolocation`
- `navigator.clipboard`
- `navigator.mediaDevices`

These are present: `navigator.language` (`'en-US'`), `navigator.platform` (`'wintercg'`), `navigator.onLine` (`true`), `navigator.serviceWorker` and `navigator.storage`.

## Notes

- `hardwareConcurrency` is read-only; strict mode returns `1`
- There is no `navigator.sendBeacon()` — use `fetch()` with `keepalive` semantics manually
