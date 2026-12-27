/**
 * qzjs polyfill: lazy installation primitives
 *
 * Lazy registration mechanism (design doc §3.1/§3.2): installLazy defines a
 * configurable+enumerable getter on globalThis. On first access the unit's ensure first `delete`s that
 * property (clearing the accessor slot so the original setup's `globalThis.x = v` lands normally as a
 * data property in strict mode), then runs the original setupXxx unchanged; afterwards the property is
 * stably a data property whose descriptor is bit-for-bit identical to an eager install. JS consumers
 * cannot observe any difference between lazy and eager.
 *
 * Key design points:
 *   - the getter does not delete itself -- the unit's ensure clears the whole unit's accessor surface.
 *     Otherwise, in a multi-name unit (fetch/streams/caches...), a "second access to the second name"
 *     would wrongly delete the data properties produced by setup (see §3.1 multi-facet unit).
 *   - setter semantics match eager assignment: in strict mode assigning to an accessor with no setter
 *     throws TypeError, while assigning to an eager data property does not. The setter first calls
 *     ensure() to materialize the unit as data properties, then stores the value -- so monkey-patching
 *     (`globalThis.fetch = custom`) behaves as with eager; assigning to a non-writable property
 *     (localStorage) still throws TypeError, also as with eager.
 *   - ensure's done flag is set before setup: when a cascading setup re-enters a getter of the same
 *     unit midway it short-circuits, with no second setup and no infinite loop.
 *
 * Unit (lazyUnit): a set of global names + a set of host-object sub-properties ([[obj, prop], …])
 * share one ensure and one done flag. On first trigger the whole unit's accessor surface is cleared
 * (including untriggered sibling names) before setup runs, so assignments to sibling names inside
 * setup land directly as data properties.
 */

/* lazyUnit's ensure: the first call clears the whole unit's accessor surface and runs setup; repeat
 * calls short-circuit (done is set beforehand: a cascading setup re-entering a getter of the same
 * unit short-circuits, with no second setup and no infinite loop). If setup throws, the unit's whole
 * accessor surface is restored and done reset -- the failure stays visible (the exception propagates
 * to the trigger) and retryable, matching eager's "startup failure is diagnosable", with no silent
 * half-materialization left behind (surface deleted, done stuck true, later accesses always undefined). */

/* Lazy getter on an internal object (never globalThis). First assignment after
 * ensure() materializes a normal data property. */
export function installLazyOn(obj, name, ensure) {
  Object.defineProperty(obj, name, {
    configurable: true,
    enumerable: true,
    get() {
      ensure();
      var d = Object.getOwnPropertyDescriptor(obj, name);
      if (!d || typeof d.get === 'function') {
        /* setup did not materialize this name: return undefined as a stable
         * data property instead of recursing through this getter forever. */
        Object.defineProperty(obj, name, {
          value: undefined, writable: true, enumerable: true, configurable: true,
        });
        return undefined;
      }
      return obj[name];
    },
    set(v) {
      Object.defineProperty(obj, name, {
        value: v, writable: true, enumerable: true, configurable: true,
      });
    },
  });
}

/* Top-level global lazy getter. */
export function installLazy(name, ensure) {
  Object.defineProperty(globalThis, name, {
    configurable: true,
    enumerable: true,
    get() {
      ensure();
      return globalThis[name];
    },
    set(v) {
      ensure();
      globalThis[name] = v;
    },
  });
}

/* Lazy getter for a host-object sub-property (qzjs.fs / navigator.serviceWorker / crypto.subtle). */
export function installLazyProp(obj, prop, ensure) {
  Object.defineProperty(obj, prop, {
    configurable: true,
    enumerable: true,
    get() {
      ensure();
      return obj[prop];
    },
    set(v) {
      ensure();
      obj[prop] = v;
    },
  });
}

/* Unit registrar: globalNames top-level globals + props [[obj, prop], ...] sub-properties share ensure.
 * First trigger: clear the whole unit's accessor surface → run setup unchanged. The returned ensure lets
 * other units cascade (e.g. fetch→streams/blob, worker→message-channel).
 * Invariant: setup must be self-contained -- it references its own products through closures (local
 * classes/functions defined first, assigned to globalThis at the end) and must never read this unit's
 * global names/sub-properties midway through setup (the surface is already deleted and done is set,
 * so it would read undefined). All 17 existing setups satisfy this shape. */
export function lazyUnit(globalNames, props, setup) {
  var done = false;
  /* install: register the accessor surface for the whole unit (globalNames + props). Any data property
   * partially materialized during setup is always configurable:true (each setup's assignment/defineProperty
   * stays configurable), so it can be overwritten back into an accessor; the exception recovery relies on this. */
  function install() {
    for (var k = 0; k < globalNames.length; k++) installLazy(globalNames[k], ensure);
    for (var m = 0; m < props.length; m++) installLazyProp(props[m][0], props[m][1], ensure);
  }
  function ensure() {
    if (done) return;
    done = true;
    for (var i = 0; i < globalNames.length; i++) {
      /* Clear only this unit's registered accessor surface; a data property counts as an external
       * override by the host/page (host intent), and deleting it would remove a property the host
       * implementation is using -- keep it, and setup's defineProperty side try-catches
       * non-redefinable names to preserve the status quo. */
      var d = Object.getOwnPropertyDescriptor(globalThis, globalNames[i]);
      if (d && (typeof d.get === 'function' || typeof d.set === 'function')) {
        delete globalThis[globalNames[i]];
      }
    }
    for (var j = 0; j < props.length; j++) {
      var pr = Object.getOwnPropertyDescriptor(props[j][0], props[j][1]);
      if (pr && (typeof pr.get === 'function' || typeof pr.set === 'function')) {
        delete props[j][0][props[j][1]];
      }
    }
    try {
      setup();
    } catch (e) {
      install();
      done = false;
      throw e;
    }
  }
  install();
  return ensure;
}
