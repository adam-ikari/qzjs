/**
 * qzjs Multi-Context + Soft Suspend/Resume (Task 5)
 *
 * The host only sees the main context; child contexts are created by
 * qzContext.spawn. Suspend = collect the target ctx's "user globals" into
 * structured-clone bytes and write them to disk (via pal.contextSuspend), then
 * have C destroy that JSContext; resume = C rebuilds the JSContext in the same
 * slot + re-injects polyfills + re-evals the init script, then
 * pal.contextResume triggers internal.__qz_ctx_restore__ to write the state back.
 *
 * Key point: only enumerable global keys added after the snapshot are captured
 * (_pristine is taken once all setups finish, before infrastructure is
 * mounted), so engine built-ins and polyfill-injected APIs are naturally
 * excluded -- they are re-established by the engine/re-injection on restore.
 * Non-cloneable properties (functions etc.) go into skipped.
 *
 * G4 design limit (see suspend-restore-design.md §5.1): Object.keys only
 * captures enumerable string keys. Non-enumerable properties
 * (defineProperty enumerable:false), Symbol-keyed properties, and properties
 * whose getter throws are not captured -- they are lost after restore. Users
 * should only use enumerable string-keyed globals.
 */

import { internal } from './internal.js';
export function setupContext(pal) {
  /* Snapshot: the enumerable global keys present after all polyfill setups and before this module mounts */
  var _pristine = Object.create(null);
  var names = Object.keys(globalThis);
  for (var i = 0; i < names.length; i++) _pristine[names[i]] = 1;

  /* This module's own infrastructure (mounted after the snapshot, and excluded on suspend too) */
  var _infra = {
    __qz_ctx_capture__: 1,
    __qz_ctx_restore__: 1,
    qzContext: 1
  };

  internal.__qz_ctx_capture__ = function() {
    var props = Object.create(null);
    var skipped = [];
    var keys = Object.keys(globalThis);
    for (var i = 0; i < keys.length; i++) {
      var n = keys[i];
      if (_pristine[n] || _infra[n]) continue;
      var v;
      try { v = globalThis[n]; } catch (e) { continue; }
      try {
        /* F4 audit: props is prototype-less and defineProperty creates own
         * properties, so a '__proto__' key cannot hit a prototype-chain setter. */
        Object.defineProperty(props, n, { value: internal.__qz_serialize__(v),
          writable: true, enumerable: true, configurable: true });
      } catch (e) {
        skipped.push(n);
      }
    }
    return internal.__qz_serialize__({ props: props, skipped: skipped });
  };

  internal.__qz_ctx_restore__ = function(bytes) {
    var rec = internal.__qz_deserialize__(bytes);
    var p = (rec && rec.props) || {};
    var keys = Object.keys(p);
    for (var i = 0; i < keys.length; i++) {
      var n = keys[i];
      if (_infra[n]) continue;
      var v;
      try { v = internal.__qz_deserialize__(p[n]); } catch (e) { continue; }
      try {
        /* F4 audit: defineProperty creates own data properties, so
         * '__proto__'/'constructor' keys cannot change the prototype or pollute globals. */
        Object.defineProperty(globalThis, n, { value: v,
          writable: true, enumerable: true, configurable: true });
      } catch (e) {}
    }
    return (rec && rec.skipped) || [];
  };

  globalThis.qzContext = {
    spawn: function(s) { return pal.contextSpawn(String(s)); },
    suspend: function(id, p) { return pal.contextSuspend(Number(id), String(p)); },
    resume: function(id, s, p) { return pal.contextResume(Number(id), String(s), String(p)); },
    destroy: function(id) { return pal.contextDestroy(Number(id)); }
  };
}
