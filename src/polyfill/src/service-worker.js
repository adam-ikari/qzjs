/**
 * qzjs polyfill: Service Worker -- SW-1/2/3 (registration / lifecycle / messages + fetch interception)
 *
 * The SW script runs on its own worker thread (reusing Worker). The main-thread state
 * machine is driven by control messages from the worker side (protocol in worker-boot.js):
 *   register → new Worker(url) (synchronous spawn + top-level script eval)
 *     → {__qz_sw__:'enter'} → {__qz_sw_lifecycle__:'install'} → installing
 *   ← {__sw_event__,phase:'install_done'} → installed → (zero wait) activating
 *     → {__qz_sw_lifecycle__:'activate'}
 *   ← {__sw_event__,phase:'activate_done'} → activated → controller + controllerchange
 *   *_done with error / worker 'error' event → redundant.
 * Differences from browsers (by design, already decided): a single global
 * registration; scope accepted but ignored; install completion auto skipWaiting +
 * activation; register() resolves as soon as install succeeds.
 *
 * SW-3 update mechanism: register()/update() synchronously reads the script
 * (pal.fsReadSync) every time and compares bytes -- if the latest slot (installing >
 * waiting > active) has unchanged bytes → skip install and resolve the existing
 * registration; if bytes changed → go through install (an in-flight installing with
 * bytes equal to active is a rollback scenario → cancel the in-flight install first,
 * keep active). Multi-version switch: controller/active only switch at
 * activate_done (until then the old SW stays controller and keeps intercepting
 * fetch, no control vacuum), and the old SW is killed only after activate completes.
 */

export function setupServiceWorker(pal) {
  var self = globalThis;

  var currentRegistration = null;
  var controller = null;
  var readyResolve = null;
  var readyPromise = new Promise(function (resolve) { readyResolve = resolve; });

  /* ---- SW-1: fetch interception state ----
   * fetchSeq/pendingFetches: in-flight table of main-thread fetch() calls taken over
   * by the SW.
   * entry.resolve/reject = settle hooks of the fetch promise; onFallback(bytes)
   * = continue over the network when the SW falls back/times out/dies (bytes reused;
   * a streaming body cannot be re-read); onSettle = remove the abort listener after a
   * successful response (the fallback path keeps it listening and hands back to the
   * network). */
  var fetchSeq = 0;
  var pendingFetches = new Map();

  /* dispatchEvent + onX properties (EventTarget does not call onX; added uniformly here) */
  function fire(target, event) {
    target.dispatchEvent(event);
    var h = target['on' + event.type];
    if (typeof h === 'function') h.call(target, event);
  }
  /* SW-3: synchronously read the SW script source (pal.fsReadSync, same path as
   * worker.js loadScript). Every register/update re-reads the current file content
   * for byte comparison. */
  function loadSWScript(url) {
    if (typeof url !== 'string' || url.indexOf('file://') !== 0) {
      throw new Error('serviceWorker.register: only file:// script URLs are supported in SW-3');
    }
    return pal.fsReadSync(url.slice('file://'.length));
  }

  /* ---- ServiceWorker ---- */
  class ServiceWorker extends EventTarget {
    constructor(url, scriptBytes) {
      super();
      this._url = url;
      this._state = 'parsed';
      this._worker = null;    /* the real Worker instance from worker.js */
      this._settled = false;  /* activated / redundant are terminal */
      this._onok = null;      /* register() resolve/reject hooks */
      this._onfail = null;
      /* SW-3: script bytes (read synchronously when not passed in), the byte
       * comparison baseline for same-URL updates */
      this._scriptBytes = (scriptBytes !== undefined) ? scriptBytes : loadSWScript(url);
    }
    get state() { return this._state; }
    get scriptURL() { return this._url; }
    postMessage(data, transfer) {
      if (!this._worker) throw new TypeError('ServiceWorker.postMessage: worker is not running');
      this._worker.postMessage(data, transfer);
    }
    _setState(state) {
      if (this._state === state) return;
      this._state = state;
      if (state === 'activated' || state === 'redundant') this._settled = true;
      var ev = new Event('statechange');
      ev.state = state;
      fire(this, ev);
    }
    _kill() {
      if (!this._worker) return;
      var w = this._worker;
      this._worker = null;
      try { w.terminate(); } catch (err) { /* already terminated */ }
    }
  }

  /* ---- ServiceWorkerRegistration ---- */
  class ServiceWorkerRegistration extends EventTarget {
    constructor(url, scope) {
      super();
      this._url = url;
      this._scope = scope;
      this._installing = null;
      this._waiting = null;
      this._active = null;
    }
    get installing() { return this._installing; }
    get waiting() { return this._waiting; }
    get active() { return this._active; }
    get scope() { return this._scope; }
    /* SW-3: update() = re-run register's byte comparison for the same URL (skip if
     * identical / install if different) */
    update() { return container.register(this._url, { scope: this._scope }); }
    unregister() {
      var slots = [this._installing, this._waiting, this._active];
      for (var i = 0; i < slots.length; i++) {
        var s = slots[i];
        if (!s) continue;
        s._kill();
        if (s._state !== 'redundant') s._setState('redundant');
      }
      this._installing = this._waiting = this._active = null;
      if (controller && controller._state === 'redundant') {
        controller = null;
        fire(container, new Event('controllerchange'));
      }
      if (currentRegistration === this) currentRegistration = null;
      return Promise.resolve(true);
    }
  }

  /* ---- State machine ---- */
  function failSW(sw, registration, reason) {
    if (sw._settled) return;
    sw._kill();
    if (registration._installing === sw) registration._installing = null;
    if (registration._waiting === sw) registration._waiting = null;
    if (registration._active === sw) registration._active = null;
    sw._setState('redundant');
    var f = sw._onfail;
    sw._onok = sw._onfail = null;
    if (f) f(reason instanceof Error ? reason : new Error(String(reason)));
    /* SW died: fall all intercepted in-flight fetches back to the network
     * (expected behavior per design §7.2).
     * SW-3: flush only if the one that died is the current controller -- when a new
     * SW fails install/activate the old SW is still controller, its in-flight fetches
     * are still answered by it, and flushing would race it. */
    if (sw === controller) flushPendingFetches();
  }

  /* On SW termination/replacement fall all in-flight fetches back to the network
   * (clearing timers too) */
  function flushPendingFetches() {
    if (!pendingFetches.size) return;
    var entries = Array.from(pendingFetches.values());
    pendingFetches.clear();
    for (var i = 0; i < entries.length; i++) {
      if (entries[i].timer) clearTimeout(entries[i].timer);
      entries[i].onFallback(entries[i].bytes);
    }
  }

  /* install done → zero-wait activation. SW-3: the controller/active switch is
   * deferred to activate_done -- the old SW stays controller and keeps intercepting
   * during the new SW's install/activating (no control vacuum); replaced and killed
   * only after activate completes. */
  function activateSW(sw, registration) {
    /* C2: an activating worker stays in the _waiting slot (not cleared) -- only then
     * can an overlapping update supersede it; the old controller snapshot is
     * recomputed at activate_done from the real controller at that time (see
     * handleControl). */
    sw._setState('activating');
    try {
      sw._worker.postMessage({ __qz_sw_lifecycle__: 'activate' });
    } catch (err) {
      failSW(sw, registration, err);
    }
  }

  function handleControl(sw, registration, d) {
    /* The fetch reply is unrelated to lifecycle, handle it first: an activated
     * controller is terminal and must not be blocked by the terminal guard below. */
    if (d.phase === 'fetch_response' || d.phase === 'fetch_fallback') {
      var entry = pendingFetches.get(d.fetchId);
      if (!entry) return;
      pendingFetches.delete(d.fetchId);
      if (entry.timer) { clearTimeout(entry.timer); entry.timer = null; }
      if (d.phase === 'fetch_response' && d.response) {
        /* SW reply: rebuild the Response (body is the Uint8Array structuredCloned
         * from the peer). onSettle removes the abort listener (the promise has
         * settled, no longer needed). */
        var res = new Response(d.response.body != null ? d.response.body : null, {
          status: d.response.status || 200,
          statusText: d.response.statusText || '',
          headers: d.response.headers,
        });
        res._url = entry.url;
        if (entry.onSettle) entry.onSettle();
        entry.resolve(res);
      } else {
        /* SW fallback (no listener/respondWith rejected/serialize failed):
         * keep the abort listener (hand back to the network path) and continue over
         * the network. */
        entry.onFallback(entry.bytes);
      }
      return;
    }
    /* C2: terminal guard -- a late install_done/activate_done (delivered to the main
     * thread queue before terminate) from a superseded/killed SW must not revive it. */
    if (sw._settled) return;
    var failed = typeof d.error === 'string' && d.error !== '';
    if (d.phase === 'install_done') {
      if (failed) { failSW(sw, registration, new Error('install failed: ' + d.error)); return; }
      registration._installing = null;
      registration._waiting = sw;
      sw._setState('installed');
      var ok = sw._onok;
      sw._onok = null;
      if (ok) ok(registration);
      activateSW(sw, registration);
    } else if (d.phase === 'activate_done') {
      if (failed) { failSW(sw, registration, new Error('activate failed: ' + d.error)); return; }
      sw._setState('activated');
      /* SW-3: activate complete → the new SW becomes controller/active (the old SW is
       * replaced from now on).
       * C2: previous is recomputed from the real controller at activate_done (not the
       * activateSW snapshot), so overlapping activations never kill the wrong old SW;
       * the activating worker is removed from the _waiting slot. */
      registration._active = sw;
      if (registration._waiting === sw) registration._waiting = null;
      var previous = (controller !== sw) ? controller : null;
      controller = sw;
      if (previous && previous !== sw) {
        previous._kill();
        previous._setState('redundant');
        /* Old SW terminated: all its unanswered in-flight fetches fall back to the
         * network (the new SW does not know the old ids) */
        flushPendingFetches();
      }
      fire(container, new Event('controllerchange'));
      if (readyResolve) {
        var r = readyResolve;
        readyResolve = null;
        r(registration);
      }
    }
    /* phase === 'skipWaiting': qzjs waits zero anyway, ignore */
  }

  /* ---- navigator.serviceWorker ---- */
  var container = new EventTarget();

  Object.defineProperty(container, 'controller', {
    get: function () {
      return controller && controller._state === 'activated' ? controller : null;
    },
    configurable: true, enumerable: true,
  });
  Object.defineProperty(container, 'ready', {
    get: function () { return readyPromise; },
    configurable: true, enumerable: true,
  });
  Object.defineProperty(container, 'oncontrollerchange', {
    get: function () { return this._oncc || null; },
    set: function (fn) { this._oncc = fn; },
    configurable: true, enumerable: true,
  });

  /* ---- SW-1: interception entry in front of fetch.js's network path ----
   * Returns true = FetchEvent dispatched to the SW thread (the fetch promise is
   * driven by the reply message); false = no activated controller, fetch.js goes
   * straight to the network.
   * 30s timeout fallback (design §5 SW-1, matching browsers). */
  container.__qz_sw_intercept__ = function (request, bytes, resolve, reject, onFallback, onSettle) {
    var sw = controller;
    if (!sw || sw._state !== 'activated' || !sw._worker) return false;
    var fetchId = ++fetchSeq;
    var headers = {};
    request.headers.forEach(function (value, name) { headers[name] = value; });
    var entry = {
      resolve: resolve,
      onFallback: onFallback,
      onSettle: onSettle,
      bytes: bytes,
      url: request.url,
      timer: null,
    };
    pendingFetches.set(fetchId, entry);
    entry.timer = setTimeout(function () {
      if (!pendingFetches.has(fetchId)) return;
      pendingFetches.delete(fetchId);
      entry.timer = null;
      onFallback(bytes);
    }, 30000);
    try {
      sw._worker.postMessage({
        __qz_sw_fetch__: {
          fetchId: fetchId,
          request: { url: request.url, method: request.method, headers: headers, body: bytes || null },
        },
      });
    } catch (err) {
      if (entry.timer) clearTimeout(entry.timer);
      pendingFetches.delete(fetchId);
      return false;
    }
    return true;
  };

  container.register = function (url, options) {
    var scope = (options && options.scope != null) ? String(options.scope) : '/';

    var registration = (currentRegistration && currentRegistration._url === url)
      ? currentRegistration
      : new ServiceWorkerRegistration(url, scope);
    registration._scope = scope;

    /* SW-3: register/update reads the script synchronously (same file as new
     * Worker) and compares with the recorded bytes. Read failure → reject (same
     * semantics as a new Worker load failure). */
    var bytes;
    try {
      bytes = loadSWScript(url);
    } catch (err) {
      return Promise.reject(err);
    }

    /* SW-3: same-URL byte comparison. Latest slot first (installing > waiting > active). */
    var current = registration._installing || registration._waiting || registration._active;
    if (current) {
      /* I2: concurrent register/update for the same URL -- if the in-flight/waiting
       * worker's bytes equal this call's → kill nothing, reinstall nothing, resolve
       * the same registration directly (the first caller is unaffected). */
      if (current._scriptBytes === bytes) {
        currentRegistration = registration;
        return Promise.resolve(registration);
      }
      /* C1: rollback window -- in-flight installing bytes ≠ new bytes, but active
       * already holds the new bytes (the file was written back to the old version)
       * → cancel the in-flight install and keep active, otherwise the rollback is
       * swallowed. */
      if (current === registration._installing && registration._active &&
          registration._active._scriptBytes === bytes) {
        failSW(registration._installing, registration, new Error('superseded'));
        currentRegistration = registration;
        return Promise.resolve(registration);
      }
    }

    var sw = new ServiceWorker(url, bytes);
    var promise = new Promise(function (resolve, reject) {
      sw._onok = resolve;
      sw._onfail = reject;
    });

    /* An unfinished previous install attempt on the same registration is void */
    if (registration._installing) failSW(registration._installing, registration, new Error('superseded'));
    if (registration._waiting) failSW(registration._waiting, registration, new Error('superseded'));
    registration._installing = sw;
    currentRegistration = registration;

    var worker;
    try {
      /* Synchronous: spawn the worker thread + run the SW script top level
       * (install listener in place) */
      worker = new self.Worker(url);
    } catch (err) {
      /* I1: always go through failSW -- it clears the _installing slot, sets
       * redundant, and calls sw._onfail so the construction promise rejects (a
       * hand-written state line would miss _onfail → a dangling unsettled promise). */
      failSW(sw, registration, err);
      return promise;
    }
    sw._worker = worker;

    worker.addEventListener('message', function (ev) {
      if (ev.data && typeof ev.data === 'object' && ev.data.__sw_event__ === true) {
        handleControl(sw, registration, ev.data);
      } else {
        fire(sw, new MessageEvent('message', { data: ev.data }));
      }
    });
    /* worker.js turns the C-side {type:'error'} into an ErrorEvent('error') */
    worker.addEventListener('error', function (ev) {
      failSW(sw, registration, new Error(ev && ev.message ? ev.message : 'service worker script error'));
    });

    sw._setState('installing');
    try {
      /* 1) enter SW mode  2) dispatch install (see worker-boot.js) */
      worker.postMessage({ __qz_sw__: 'enter', url: url, scope: scope });
      worker.postMessage({ __qz_sw_lifecycle__: 'install' });
    } catch (err) {
      failSW(sw, registration, err);
    }
    return promise;
  };

  container.getRegistration = function () {
    return Promise.resolve(currentRegistration || null);
  };
  container.getRegistrations = function () {
    return Promise.resolve(currentRegistration ? [currentRegistration] : []);
  };

  if (!self.navigator) self.navigator = {};
  self.navigator.serviceWorker = container;
}
