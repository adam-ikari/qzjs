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

The Logger operation follows the Console Standard. When the first argument is
a string containing format specifiers, they are substituted from the following
arguments: `%s` (string), `%d` / `%i` (number / integer), `%f` (float), `%o`
(detailed object), `%O` (object), `%c` (consumes the argument, prints nothing)
and `%%`. A specifier with no argument left prints literally. Remaining
arguments are appended, space-separated.

Values use a compact inspect form rather than JSON: `{a: 1, b: 'x'}`,
`[1, 2]`, `Map(1) {'k' => 1}`, `Set(2) {1, 2}`, `Uint8Array(2) [1, 2]`,
`[Function: fn]`, `[Circular *1]` for cycles, and `Error: message` plus its
stack for errors. Nesting stops after two levels (three for `dir()` and `%O`)
and prints `[Object]` / `[Array]`.

## Notes

- The full method set is `log`, `info`, `debug`, `warn`, `error`, `assert`,
  `clear`, `count`, `countReset`, `dir`, `dirxml`, `group`, `groupCollapsed`,
  `groupEnd`, `table`, `time`, `timeLog`, `timeEnd` and `trace`.
- `group` / `groupCollapsed` indent everything logged until `groupEnd`;
  `table` renders an aligned table; `trace` prints the `Trace:` prefix.
- `clear()` is a no-op: a text stream cannot be cleared.
- `time` / `timeLog` / `timeEnd` share a timer per label and warn on a missing
  one; a second `time` with the same label keeps the first start.
- Log levels are internal: output carries no `[WARN]` / `[ERROR]` / `[DEBUG]`
  prefix. Node's `Console` class is not part of this namespace; the
  node-compat layer provides it.
