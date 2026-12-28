/**
 * qzjs polyfill: Event and EventTarget
 *
 * Standard DOM Event model implementation.
 * Pure JS - no PAL primitives needed.
 */

export function setupEventTarget() {
  /* Recursion-depth guard for listener error reporting: reportError -> dispatch
   * error event -> if the error listener throws again it calls reportError
   * again, so cap the depth to prevent infinite recursion */
  var _listenerErrorDepth = 0;
  /**
   * Event class
   *
   * Represents an event that can be dispatched to an EventTarget.
   */
  class Event {
    constructor(type, options) {
      /* WebIDL: type is a DOMString, non-strings go through String() (new Event(123) -> '123') */
      type = String(type);

      this._type = type;
      this._bubbles = options?.bubbles ?? false;
      this._cancelable = options?.cancelable ?? false;
      this._composed = options?.composed ?? false;
      this._defaultPrevented = false;
      this._propagationStopped = false;
      this._immediatePropagationStopped = false;
      this._target = null;
      this._currentTarget = null;
      this._eventPhase = Event.NONE;
      this._timeStamp = Date.now();
    }

    get type() { return this._type; }
    get bubbles() { return this._bubbles; }
    get cancelable() { return this._cancelable; }
    get composed() { return this._composed; }
    get defaultPrevented() { return this._defaultPrevented; }
    get target() { return this._target; }
    get currentTarget() { return this._currentTarget; }
    get eventPhase() { return this._eventPhase; }
    get timeStamp() { return this._timeStamp; }

    get NONE() { return Event.NONE; }
    get CAPTURING_PHASE() { return Event.CAPTURING_PHASE; }
    get AT_TARGET() { return Event.AT_TARGET; }
    get BUBBLING_PHASE() { return Event.BUBBLING_PHASE; }

    preventDefault() {
      if (this._cancelable) {
        this._defaultPrevented = true;
      }
    }

    stopPropagation() {
      this._propagationStopped = true;
    }

    stopImmediatePropagation() {
      this._propagationStopped = true;
      this._immediatePropagationStopped = true;
    }

    // Internal methods for EventTarget
    _initEvent(type, bubbles, cancelable) {
      this._type = type;
      this._bubbles = bubbles;
      this._cancelable = cancelable;
      this._defaultPrevented = false;
      this._propagationStopped = false;
      this._immediatePropagationStopped = false;
    }

    _setTarget(target) {
      this._target = target;
    }

    _setCurrentTarget(target) {
      this._currentTarget = target;
    }

    _setEventPhase(phase) {
      this._eventPhase = phase;
    }

    composedPath() {
      /* Only returns path during dispatch (eventPhase != 0). After dispatch
       * (eventPhase === 0), returns empty array per spec. */
      if (this._eventPhase === 0) return [];
      const path = [];
      let target = this._target;
      while (target) {
        path.push(target);
        target = target._getParent?.();
      }
      return path;
    }
  }

  // Event phase constants
  Event.NONE = 0;
  Event.CAPTURING_PHASE = 1;
  Event.AT_TARGET = 2;
  Event.BUBBLING_PHASE = 3;

  /**
   * CustomEvent class
   *
   * Event with custom data payload.
   */
  class CustomEvent extends Event {
    constructor(type, options) {
      super(type, options);
      this._detail = options?.detail ?? null;
    }

    get detail() { return this._detail; }
  }

  /**
   * EventTarget class
   *
   * Base class for objects that can receive events.
   */
  class EventTarget {
    constructor() {
      this._listeners = new Map();
      this._onceListeners = new Set();
    }

    addEventListener(type, callback, options) {
      if (typeof type !== 'string') {
        throw new TypeError('Event type must be a string');
      }

      if (callback === null || callback === undefined) {
        return;
      }

      if (typeof callback !== 'function' && typeof callback !== 'object') {
        throw new TypeError('Callback must be a function or object');
      }

      // Normalize options
      let capture = false;
      let once = false;
      let passive = false;

      if (typeof options === 'boolean') {
        capture = options;
      } else if (typeof options === 'object' && options !== null) {
        capture = options.capture ?? false;
        once = options.once ?? false;
        passive = options.passive ?? false;
      }

      // Create listener key (type + capture)
      const key = type + (capture ? ':capture' : '');

      if (!this._listeners.has(key)) {
        this._listeners.set(key, []);
      }

      const listenerList = this._listeners.get(key);

      // Check if already added
      for (const entry of listenerList) {
        if (entry.callback === callback) {
          return; // Already registered
        }
      }

      // Add listener
      listenerList.push({
        callback: callback,
        once: once,
        passive: passive
      });
    }

    removeEventListener(type, callback, options) {
      if (typeof type !== 'string') {
        throw new TypeError('Event type must be a string');
      }

      if (callback === null || callback === undefined) {
        return;
      }

      let capture = false;
      if (typeof options === 'boolean') {
        capture = options;
      } else if (typeof options === 'object' && options !== null) {
        capture = options.capture ?? false;
      }

      const key = type + (capture ? ':capture' : '');
      const listenerList = this._listeners.get(key);

      if (!listenerList) return;

      // Find and remove
      for (let i = 0; i < listenerList.length; i++) {
        if (listenerList[i].callback === callback) {
          listenerList.splice(i, 1);
          return;
        }
      }
    }

    dispatchEvent(event) {
      if (!event || typeof event.type !== 'string') {
        throw new TypeError('Argument must be an Event object');
      }

      // Set event target
      event._setTarget(this);
      event._setCurrentTarget(this);
      event._setEventPhase(Event.AT_TARGET);

      // At the target phase, capture and non-capture listeners both fire.
      // The spec requires registration order across capture/bubble, but
      // since we store them in separate lists we can't reconstruct that.
      // Fire capture listeners first, then bubble — closer to spec than
      // the old code which fired bubble then capture.
      const captureKey = event.type + ':capture';
      const bubbleKey = event.type;

      for (const key of [captureKey, bubbleKey]) {
        const listenerList = this._listeners.get(key);
        if (!listenerList) continue;

        const listeners = listenerList.slice();
        for (const entry of listeners) {
          if (event._immediatePropagationStopped) break;
          /* Spec "invoke": the snapshot only fixes the order; a listener
           * removed (or fired once) by an earlier callback must not run. */
          if (listenerList.indexOf(entry) < 0) continue;

          try {
            /* Spec (WHATWG DOM "invoke" algorithm step 2.2): a once listener must be
             * removed from the listener list before invoke -- otherwise a nested
             * dispatch of the same type inside the callback still finds the once
             * listener in the list and calls it twice (nested-dispatch regression). */
            if (entry.once) {
              const idx = listenerList.indexOf(entry);
              if (idx >= 0) listenerList.splice(idx, 1);
            }

            const callback = typeof entry.callback === 'function'
              ? entry.callback
              : entry.callback.handleEvent;

            if (typeof callback === 'function') {
              callback.call(this, event);
            }
          } catch (err) {
            /* Spec: a throwing listener must be reported as an uncaught error (fires global onerror) */
            if (_listenerErrorDepth < 5 && typeof globalThis.reportError === 'function') {
              _listenerErrorDepth++;
              try { globalThis.reportError(err); } finally { _listenerErrorDepth--; }
            } else if (globalThis.console) {
              console.error('Error in event listener:', err);
            }
          }

        }
      }
      // Reset transient event state after dispatch (not _target — that's
      // the event's original target, which should persist per spec).
      event._setEventPhase(0);
      event._setCurrentTarget(null);

      return !event._defaultPrevented;
    }
  }

  // Register on globalThis
  globalThis.Event = Event;
  globalThis.CustomEvent = CustomEvent;
  globalThis.EventTarget = EventTarget;

  // The global object itself is an EventTarget (WHATWG). Without this, host
  // messaging (onmessage via self.addEventListener) and the error/rejection
  // handler properties (onerror & co, which use this.addEventListener and
  // globalThis.dispatchEvent in reportError) all throw "not a function".
  var globalTarget = new EventTarget();
  globalThis.addEventListener = globalTarget.addEventListener.bind(globalTarget);
  globalThis.removeEventListener = globalTarget.removeEventListener.bind(globalTarget);
  globalThis.dispatchEvent = globalTarget.dispatchEvent.bind(globalTarget);
}
