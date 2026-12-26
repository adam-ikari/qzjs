/**
 * qzjs polyfill: console
 *
 * Implements the WHATWG Console Standard (https://console.spec.whatwg.org/)
 * on top of the pal.log(level, message) primitive: the Logger operation with
 * its format specifiers (%s %d %i %f %o %O %c %%), groups with indentation,
 * dir/dirxml/table generic formatting, counting and timing.
 *
 * The interactive parts of a browser console (collapsing, clearing, CSS
 * styling, expandable objects) have no meaning on a text stream: %c consumes
 * its argument and prints nothing, clear() is a no-op, groupCollapsed behaves
 * like group.
 *
 * Level mapping: 0=debug, 1=info/log, 2=warn, 3=error
 */

export function setupConsole(pal) {
  const LEVELS = {
    debug: 0,
    log: 1,
    info: 1,
    warn: 2,
    error: 3
  };

  const timers = new Map();
  const counts = new Map();
  let groupDepth = 0;

  // ── value formatting (the spec's "optimally useful" / "generic" forms) ──

  function quote(s) {
    return "'" + String(s)
      .replace(/\\/g, '\\\\')
      .replace(/'/g, "\\'")
      .replace(/\n/g, '\\n')
      .replace(/\r/g, '\\r')
      .replace(/\t/g, '\\t') + "'";
  }

  function isIdent(key) {
    return /^[A-Za-z_$][A-Za-z0-9_$]*$/.test(key);
  }

  function constructorName(v) {
    try {
      var c = v.constructor;
      return c && c.name ? c.name : '';
    } catch (e) {
      return '';
    }
  }

  /**
   * Render one value. Strings are quoted here (top-level plain arguments are
   * printed raw by the Logger). depth is the nesting level, seen tracks the
   * ancestors for circular references, generic adds detail (dir/%O).
   */
  function inspectValue(v, depth, seen, generic, limit) {
    const t = typeof v;
    if (v === null) return 'null';
    if (t === 'undefined') return 'undefined';
    if (t === 'string') return quote(v);
    if (t === 'number') return Object.is(v, -0) ? '-0' : String(v);
    if (t === 'bigint') return String(v) + 'n';
    if (t === 'boolean') return String(v);
    if (t === 'symbol') return String(v);
    if (t === 'function') {
      const name = v.name ? ': ' + v.name : '';
      return /^class[\s{]/.test(Function.prototype.toString.call(v)) ? '[class ' + (v.name || '(anonymous)') + ']' : '[Function' + name + ']';
    }

    // objects: circular reference -> numbered marker, like Node/browsers
    const idx = seen.indexOf(v);
    if (idx >= 0) return '[Circular *' + (idx + 1) + ']';

    const maxDepth = limit === undefined ? (generic ? 3 : 2) : limit;
    if (depth > maxDepth) {
      if (Array.isArray(v)) return '[Array]';
      if (v instanceof Map) return '[Map]';
      if (v instanceof Set) return '[Set]';
      return '[Object]';
    }

    if (v instanceof Error) {
      // QuickJS's Error.stack holds frames only: keep the "Error: message" head.
      const head = String(v);
      const st = v.stack;
      if (!st) return head;
      return st.indexOf(v.message) >= 0 ? st : head + '\n' + st;
    }
    if (v instanceof Date) return isNaN(v.getTime()) ? 'Invalid Date' : v.toISOString();
    if (v instanceof RegExp) return String(v);

    const next = seen.concat([v]);

    if (Array.isArray(v)) {
      if (v.length === 0) return '[]';
      const parts = [];
      for (let i = 0; i < v.length; i++) {
        parts.push(Object.prototype.hasOwnProperty.call(v, i) ? inspectValue(v[i], depth + 1, next, generic, limit) : '<empty>');
      }
      return '[' + parts.join(', ') + ']';
    }
    if (ArrayBuffer.isView(v) && !(v instanceof DataView)) {
      const ctor = constructorName(v) || 'TypedArray';
      const parts = [];
      for (let i = 0; i < v.length && i < 100; i++) parts.push(String(v[i]));
      if (v.length > 100) parts.push('… ' + (v.length - 100) + ' more');
      return ctor + '(' + v.length + ') [' + parts.join(', ') + ']';
    }
    if (v instanceof Map) {
      if (v.size === 0) return 'Map(0) {}';
      const parts = [];
      v.forEach(function (val, key) {
        parts.push(inspectValue(key, depth + 1, next, generic, limit) + ' => ' + inspectValue(val, depth + 1, next, generic, limit));
      });
      return 'Map(' + v.size + ') {' + parts.join(', ') + '}';
    }
    if (v instanceof Set) {
      if (v.size === 0) return 'Set(0) {}';
      const parts = [];
      v.forEach(function (val) { parts.push(inspectValue(val, depth + 1, next, generic, limit)); });
      return 'Set(' + v.size + ') {' + parts.join(', ') + '}';
    }
    if (v instanceof Promise) return 'Promise { … }';
    if (v instanceof ArrayBuffer) return 'ArrayBuffer(' + v.byteLength + ') {}';

    // plain object (or an instance): ClassName { key: value, ... }
    let keys;
    try { keys = Object.keys(v); } catch (e) { keys = []; }
    const body = keys.map(function (k) {
      return (isIdent(k) ? k : quote(k)) + ': ' + inspectValue(v[k], depth + 1, next, generic, limit);
    }).join(', ');
    const ctor = constructorName(v);
    const head = Object.getPrototypeOf(v) === null ? '[Object: null prototype]'
      : ctor && ctor !== 'Object' ? ctor : '';
    const inner = body ? (head ? ' ' + body + ' ' : body) : '';
    return head + '{' + inner + '}';
  }

  // ── the Logger operation ────────────────────────────────────────────────

  function formatSpecifier(spec, arg, generic) {
    switch (spec) {
      case 's': return String(arg);
      case 'd': return typeof arg === 'symbol' ? 'NaN' : String(Number(arg));
      case 'i': return typeof arg === 'symbol' ? 'NaN' : String(parseInt(arg, 10));
      case 'f': return typeof arg === 'symbol' ? 'NaN' : String(parseFloat(arg));
      case 'o': return inspectValue(arg, 0, [], true);
      case 'O': return inspectValue(arg, 0, [], generic);
      case 'c': return ''; // CSS styling: consume the argument, print nothing
      default: return '%' + spec;
    }
  }

  function logger(args) {
    if (!args.length) return '';
    const first = args[0];
    if (typeof first !== 'string' || !/%[sdifoOc%]/.test(first)) {
      return args.map(function (a) {
        return typeof a === 'string' ? a : inspectValue(a, 0, [], false);
      }).join(' ');
    }
    let used = 0;
    const rest = args.slice(1);
    const text = first.replace(/%([sdifoOc%])/g, function (m, spec) {
      if (spec === '%') return '%';
      if (used >= rest.length) return m; // no argument left: keep the specifier
      return formatSpecifier(spec, rest[used++], false);
    });
    const tail = rest.slice(used).map(function (a) {
      return typeof a === 'string' ? a : inspectValue(a, 0, [], false);
    });
    return tail.length ? text + ' ' + tail.join(' ') : text;
  }

  function write(level, args) {
    const text = String(logger(args));
    if (groupDepth > 0 && text) {
      const prefix = '  '.repeat(groupDepth);
      pal.log(level, text.split('\n').map(function (line) { return prefix + line; }).join('\n'));
      return;
    }
    pal.log(level, text);
  }

  // ── table ───────────────────────────────────────────────────────────────

  function tableRows(data, properties) {
    if (data === null || typeof data !== 'object') {
      write(LEVELS.log, [data]);
      return null;
    }
    if (Array.isArray(data)) {
      const rows = [];
      let columns = null;
      for (let i = 0; i < data.length; i++) {
        const item = data[i];
        if (item !== null && typeof item === 'object' && !Array.isArray(item)) {
          if (!columns) columns = [];
          for (const k of Object.keys(item)) if (columns.indexOf(k) < 0) columns.push(k);
        }
      }
      if (!columns) {
        for (let i = 0; i < data.length; i++) rows.push([String(i), inspectValue(data[i], 0, [], false)]);
        return { head: ['(index)', 'Values'], rows: rows };
      }
      if (properties) columns = columns.filter(function (k) { return properties.indexOf(k) >= 0; });
      for (let i = 0; i < data.length; i++) {
        const item = data[i] === null || typeof data[i] !== 'object' ? {} : data[i];
        rows.push([String(i)].concat(columns.map(function (k) { return inspectValue(item[k], 0, [], false); })));
      }
      return { head: ['(index)'].concat(columns), rows: rows };
    }
    const keys = properties || Object.keys(data);
    return {
      head: ['(index)', 'Values'],
      rows: keys.map(function (k) { return [k, inspectValue(data[k], 0, [], false)]; })
    };
  }

  function printTable(head, rows) {
    const widths = head.map(function (h, i) {
      return Math.max.apply(null, [String(h).length].concat(rows.map(function (r) { return String(r[i] === undefined ? '' : r[i]).length; })));
    });
    function line(l, m, r) {
      return l + widths.map(function (w) { return '─'.repeat(w + 2); }).join(m) + r;
    }
    function row(cells) {
      return '│' + widths.map(function (w, i) {
        const cell = String(cells[i] === undefined ? '' : cells[i]);
        return ' ' + cell + ' '.repeat(w - cell.length) + ' ';
      }).join('│') + '│';
    }
    const out = [line('┌', '┬', '┐'), row(head), line('├', '┼', '┤')];
    for (const r of rows) out.push(row(r));
    out.push(line('└', '┴', '┘'));
    pal.log(LEVELS.log, out.join('\n'));
  }

  // ── the console namespace ───────────────────────────────────────────────

  function timerLabel(label) { return label === undefined ? 'default' : String(label); }

  const console = {
    log: function (...args) { write(LEVELS.log, args); },
    info: function (...args) { write(LEVELS.info, args); },
    debug: function (...args) { write(LEVELS.debug, args); },
    warn: function (...args) { write(LEVELS.warn, args); },
    error: function (...args) { write(LEVELS.error, args); },

    assert: function (condition, ...args) {
      if (!condition) write(LEVELS.error, ['Assertion failed:'].concat(args));
    },

    clear: function () {
      // A text stream cannot be cleared; the browser's console UI can.
    },

    count: function (label) {
      label = timerLabel(label);
      const n = (counts.get(label) || 0) + 1;
      counts.set(label, n);
      write(LEVELS.info, [label + ': ' + n]);
    },

    countReset: function (label) {
      label = timerLabel(label);
      if (!counts.has(label)) {
        write(LEVELS.warn, ["Count for '" + label + "' does not exist"]);
        return;
      }
      counts.delete(label);
    },

    time: function (label) {
      label = timerLabel(label);
      if (timers.has(label)) return; // the spec keeps the first start time
      timers.set(label, pal.timeNow());
    },

    timeLog: function (label, ...data) {
      label = timerLabel(label);
      if (!timers.has(label)) {
        write(LEVELS.warn, ["Timer '" + label + "' does not exist"]);
        return;
      }
      write(LEVELS.info, [label + ': ' + (pal.timeNow() - timers.get(label)).toFixed(3) + 'ms'].concat(data));
    },

    timeEnd: function (label) {
      label = timerLabel(label);
      if (!timers.has(label)) {
        write(LEVELS.warn, ["Timer '" + label + "' does not exist"]);
        return;
      }
      const elapsed = pal.timeNow() - timers.get(label);
      timers.delete(label);
      write(LEVELS.info, [label + ': ' + elapsed.toFixed(3) + 'ms']);
    },

    trace: function (...args) { write(LEVELS.debug, ['Trace:'].concat(args)); },

    dir: function (item, options) {
      // The options are inspect hints (depth, showHidden); only depth is honoured.
      const depth = options && typeof options.depth === 'number' ? options.depth : 3;
      pal.log(LEVELS.log, inspectValue(item, 0, [], true, depth));
    },

    dirxml: function (...args) { write(LEVELS.log, args); },

    table: function (data, properties) {
      const t = tableRows(data, properties);
      if (t) printTable(t.head, t.rows);
    },

    group: function (...args) {
      if (args.length) write(LEVELS.log, args);
      groupDepth++;
    },

    groupCollapsed: function (...args) {
      // No collapsing on a text stream: same output as group.
      if (args.length) write(LEVELS.log, args);
      groupDepth++;
    },

    groupEnd: function () {
      if (groupDepth > 0) groupDepth--;
    }
  };

  globalThis.console = console;
}
