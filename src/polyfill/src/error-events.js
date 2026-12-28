/**
 * qzjs polyfill: ErrorEvent, PromiseRejectionEvent
 *
 * TC55/ECMA-429 requires these event types for error reporting.
 *
 * Depends on: Event (must be loaded after event-target.js).
 */

export function setupErrorEvents() {
  if (typeof globalThis.Event !== 'function') {
    throw new Error('ErrorEvent requires Event to be loaded first');
  }

  /**
   * ErrorEvent
   *
   * Fired when an error occurs. Carries error details.
   */
  class ErrorEvent extends Event {
    constructor(type, options) {
      super(type, options);
      this._message = options?.message ?? '';
      this._filename = options?.filename ?? '';
      this._lineno = options?.lineno ?? 0;
      this._colno = options?.colno ?? 0;
      this._error = options?.error ?? null;
    }

    get message() { return this._message; }
    get filename() { return this._filename; }
    get lineno() { return this._lineno; }
    get colno() { return this._colno; }
    get error() { return this._error; }
  }

  /**
   * PromiseRejectionEvent
   *
   * Fired when a Promise is rejected without a handler.
   */
  class PromiseRejectionEvent extends Event {
    constructor(type, options) {
      super(type, { cancelable: type === 'unhandledrejection' });
      this._promise = options?.promise ?? null;
      this._reason = options?.reason ?? undefined;
    }

    get promise() { return this._promise; }
    get reason() { return this._reason; }
  }

  globalThis.ErrorEvent = ErrorEvent;
  globalThis.PromiseRejectionEvent = PromiseRejectionEvent;

  // QuickJS captures Error.stack as frames only ("    at fn (file:1:2)").
  // Node's stack starts with "Name: message", and every consumer of a stack
  // (console, loggers, HTTP error paths) expects that shape, so normalize in
  // the getter. A stack the user assigned by hand is left untouched unless it
  // looks like engine frames.
  (function () {
    const desc = Object.getOwnPropertyDescriptor(Error.prototype, 'stack');
    if (!desc || typeof desc.get !== 'function' || !desc.configurable) return;
    const getStack = desc.get;
    const setStack = desc.set;
    Object.defineProperty(Error.prototype, 'stack', {
      configurable: true,
      enumerable: desc.enumerable,
      get: function () {
        const s = getStack.call(this);
        if (typeof s !== 'string' || !/^\s+at\s/.test(s)) return s;
        let head;
        try {
          head = String(this.name || 'Error') + (this.message ? ': ' + String(this.message) : '');
        } catch (e) {
          return s;
        }
        return s.indexOf(head) >= 0 ? s : head + '\n' + s;
      },
      set: setStack,
    });
  })();
}
