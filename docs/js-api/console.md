---
title: console
description: The console API in qzjs — console.log, console.error, console.warn, and structured logging.
---

# console API

The WHATWG Console standard for logging and debugging.

## Global

| Global | Type | Description |
|--------|------|-------------|
| `console` | object | Logging and debugging interface |

## Methods

### `console.log(...args)`

Log informational messages. Arguments are space-separated in output.

```js
console.log('Hello, world!');
console.log('Value:', 42, 'Status:', true);
console.log({ key: 'value' });  // objects serialized
```

### `console.info(...args)`

Same output as `console.log` (both use the INFO level).

```js
console.info('Server started on port 8080');
```

### `console.warn(...args)`

Log a warning message (written to stderr).

```js
console.warn('Deprecated API called');
```

### `console.error(...args)`

Log an error message (written to stderr).

```js
console.error('Failed to connect to database');
console.error('Error details:', err.message, err.stack);
```

### `console.debug(...args)`

Log a debug message.

```js
console.debug('Request headers:', JSON.stringify(headers));
```

## Log Levels

Each method maps to a numeric log level, used only to choose the output stream (`>= 2` → stderr); the level itself is not printed:

| Method | Level | Value |
|--------|-------|-------|
| `console.debug()` | DEBUG | 0 |
| `console.log()` / `.info()` | INFO | 1 |
| `console.warn()` | WARN | 2 |
| `console.error()` | ERROR | 3 |

## Implementation

`console.*` goes through the runtime's `pal.log(level, message)` primitive,
which writes `log` / `info` / `debug` to standard output and `warn` / `error`
to standard error, one message per line with no level prefix (matching
node/deno output). There is no host callback for console.

## Formatting

Arguments are converted to strings and joined with spaces: strings and primitives via `String()`, objects via `JSON.stringify()`. `Error` objects print their `"Error: message"` head plus stack frames, and functions/symbols print via `String()`. Values JSON cannot serialize (e.g. circular objects) fall back to `String()`. Complex objects are best logged one property at a time.

## Notes

- `console.trace()`, `console.dir()`, `console.time()` / `timeEnd()`, `console.assert()`, `console.count()`, `console.group()` / `groupEnd()`, `console.table()` and `console.clear()` also exist (`table` prints indented JSON, `group` does not indent, `clear` is a no-op)
- Stack traces from `console.error` are not automatically included — pass `err.stack` explicitly
- Log levels are internal: output carries no `[WARN]` / `[ERROR]` / `[DEBUG]` prefix
