/**
 * qzjs worker boot shim -- standalone IIFE compiled to bytecode by build.js with qjsc,
 * injected and executed in every worker thread (no more eval of a C-embedded source string).
 *
 * Dependencies: the worker thread already has the full polyfill injected (the context provides internal.__qz_serialize__ /
 * internal.__qz_deserialize__ / internal.__qz_lookup_port__ / internal.__qz_port_from_ref__ /
 * __qz_deliver_port_msg__ / MessageEvent / MessagePort / dispatchEvent),
 * and the C side temporarily injects __native_inject__ (the worker-side pal)
 * for this evaluation and removes it immediately afterwards.
 *
 * Purpose: override postMessage / internal.__qz_dispatch__ / close / importScripts
 * so that postMessage()/onmessage/close() inside the worker script work with worker semantics.
 *
 * Service Worker mode (SW-1, see service-worker.js): the parent thread's first message
 * {__qz_sw__:'enter',url,scope} enters SW mode -- injecting self.registration /
 * self.skipWaiting / self.clients; later {__qz_sw_lifecycle__:'install'|
 * 'activate'} triggers ExtendableEvent, and once all waitUntil promises settle it sends back
 * {__sw_event__:true,phase:'install_done'|'activate_done'}. SW-side control messages
 * SW-1 fetch interception: parent thread {__qz_sw_fetch__:{fetchId,request:{url,method,
 * headers,body}}} → FetchEvent (the Request rebuilt from flat fields) → fetch listener;
 * after respondWith(promise<Response>) settles, sends back {__sw_event__,phase:
 * 'fetch_response'|'fetch_fallback',fetchId, response:{status,statusText,
 * headers,body}}. fetch() inside the SW carries a reentrancy flag and is not intercepted recursively.
 */
(function(pal){
  var internal = pal.__qz_internal || (pal.__qz_internal = {});

  /* SW control channel: send the serialized control message straight to the parent thread (bypassing the user's postMessage) */
  function swEmit(obj){
    pal.postMessage(internal.__qz_serialize__(obj));
  }

  /* ExtendableEvent: base class for install/activate events; waitUntil delays the lifecycle */
  /* Event is a class and cannot be reused via call -- wrap it with direct prototype inheritance */
  function makeExtendable(type){
    var ev = new Event(type);
    var promises = [];
    ev.waitUntil = function(p){
      if (p && typeof p.then === 'function') promises.push(Promise.resolve(p));
    };
    ev._promises = promises;
    return ev;
  }
  /* Dispatch the install/activate lifecycle event; if a handler throws (reported via the global
   * error event, dispatchEvent swallows exceptions internally) or waitUntil rejects → send back with error */
  function swDispatchLifecycle(phase){
    var ev = makeExtendable(phase);
    var failed = null;
    function onErr(e){
      if (failed) return;
      failed = (e && ((e.error && (e.error.message || e.error)) || e.message)) || 'lifecycle handler error';
    }
    self.addEventListener('error', onErr);
    try {
      self.dispatchEvent(ev);
    } catch (err) {
      self.removeEventListener('error', onErr);
      swEmit({ __sw_event__: true, phase: phase + '_done', error: String(err && err.message || err) });
      return;
    }
    self.removeEventListener('error', onErr);
    if (failed !== null) {
      swEmit({ __sw_event__: true, phase: phase + '_done', error: String(failed) });
      return;
    }
    var ps = ev._promises;
    if (!ps.length) {
      swEmit({ __sw_event__: true, phase: phase + '_done' });
      return;
    }
    Promise.all(ps.map(function(p){
      return p.then(function(){ return null; }, function(err){
        return String(err && (err.message || err) || 'waitUntil rejected');
      });
    })).then(function(errs){
      for (var i = 0; i < errs.length; i++) {
        if (errs[i] !== null) {
          swEmit({ __sw_event__: true, phase: phase + '_done', error: errs[i] });
          return;
        }
      }
      swEmit({ __sw_event__: true, phase: phase + '_done' });
    });
  }
  /* Enter SW mode: inject the ServiceWorkerGlobalScope-specific globals.
   * The internal.__qz_sw_mode__ flag makes fetch() inside the SW thread bypass interception (prevents
   * self-recursion, design §7.2); qzjs is single-client (main thread), so clients returns constants per design §3.2. */
  function swEnter(msg){
    internal.__qz_sw_mode__ = true;
    self.registration = {
      scope: msg.scope != null ? msg.scope : '/',
      scriptURL: msg.url,
    };
    self.skipWaiting = function(){
      swEmit({ __sw_event__: true, phase: 'skipWaiting' });
      return Promise.resolve();
    };
    var mainClient = { id: 'main', type: 'window', url: '' };
    self.clients = {
      claim: function(){ return Promise.resolve(); },
      matchAll: function(){ return Promise.resolve([mainClient]); },
      get: function(id){ return Promise.resolve(id === 'main' ? mainClient : null); },
    };
    mainClient.postMessage = function(data){
      swEmit(data);
    };
  }

  /* ---- SW-1: FetchEvent dispatch ----
   * Parent thread {__qz_sw_fetch__:{fetchId,request:{url,method,headers,body}}}:
   * rebuild Request → FetchEvent → fetch listener. Once respondWith(promise<Response>)
   * settles, send back fetch_response; on reject / unserializable / respondWith never called →
   * fetch_fallback (the main thread falls back to the network). No browser-side 30s timeout -- the timeout lives on the main thread. */
  function serializeResponse(resp){
    if (!resp || typeof resp !== 'object' || typeof resp.arrayBuffer !== 'function') {
      return Promise.resolve(null);
    }
    return resp.arrayBuffer().then(function(buf){
      var headers = {};
      resp.headers.forEach(function(v, n){ headers[n] = v; });
      return {
        status: resp.status,
        statusText: resp.statusText || '',
        headers: headers,
        body: buf ? new Uint8Array(buf) : null,
      };
    }, function(){
      return null; /* body read failed → fall back to the network */
    });
  }

  function swDispatchFetch(payload){
    var fetchId = payload.fetchId;
    var info = payload.request;
    var req;
    try {
      req = new Request(info.url, {
        method: info.method || 'GET',
        headers: info.headers || {},
        body: info.body != null ? info.body : undefined,
      });
    } catch (err) {
      swEmit({ __sw_event__: true, phase: 'fetch_fallback', fetchId: fetchId });
      return;
    }
    var ev = makeExtendable('fetch');
    ev.request = req;
    ev.clientId = 'main';
    var responded = null;
    ev.respondWith = function(p){
      if (responded) throw new TypeError('FetchEvent.respondWith: already called');
      responded = Promise.resolve(p).then(serializeResponse);
    };
    self.dispatchEvent(ev);
    var onX = self['onfetch'];
    if (typeof onX === 'function') {
      try { onX.call(self, ev); } catch (e) { /* same as dispatchEvent: swallowed */ }
    }
    if (!responded) {
      swEmit({ __sw_event__: true, phase: 'fetch_fallback', fetchId: fetchId });
      return;
    }
    responded.then(function(serialized){
      if (serialized) {
        swEmit({ __sw_event__: true, phase: 'fetch_response', fetchId: fetchId, response: serialized });
      } else {
        swEmit({ __sw_event__: true, phase: 'fetch_fallback', fetchId: fetchId });
      }
    });
  }

  globalThis.postMessage = function(v, transfer){
    var ports = [];
    var abT;
    if (transfer && transfer.length) {
      abT = [];
      for (var i = 0; i < transfer.length; i++) {
        var t = transfer[i];
        if (typeof MessagePort !== 'undefined' && t instanceof MessagePort) {
          /* ref.peerThread = the endpoint where the transferred port's peer currently lives (from the
           * receiver's perspective). Peer in this worker ('local') → from the receiver (parent) that is
           * this worker's endpoint = this worker's §8.2 path; already elsewhere (path) → kept as is.
           * The ref carries the owner: across processes local ids collide between processes, so the
           * receiver registers by (owner path,id) (§8.2). */
          var sp = (typeof pal.selfPath === 'function') ? pal.selfPath() : [pal.workerId()];
          ports.push({ id: t._id, peerId: t._peerId, owner: t._owner,
                       peerThread: (t._peerThread === 'local' ? sp : t._peerThread) });
          t._detached = true;
          /* §8.2 routing table: this port moved from this worker to the parent endpoint. */
          if (internal.__qz_port_moved__)
            internal.__qz_port_moved__(t._owner, t._id, sp.slice(0, sp.length - 1));
          var peer = internal.__qz_lookup_port__(t._peerId, t._owner);
          /* The peer now lives at the parent endpoint = this worker's path minus its last element. */
          if (peer) peer._peerThread = sp.slice(0, sp.length - 1);
        } else { abT.push(t); }
      }
      if (!abT.length) abT = undefined;
    }
    var db = internal.__qz_serialize__(v, abT);
    if (ports.length) {
      /* PORT_TRANSFER frame op=2: 16B header + SC({__qz_ports, __qz_payload}) */
      pal.postMessage(
        internal.__qz_port_xfer_frame__(
          internal.__qz_serialize__({ __qz_ports: ports, __qz_payload: db })), 1);
    } else {
      pal.postMessage(db);
    }
  };
  internal.__qz_dispatch__ = function(data, source, kind){
    /* kind=1 (PORT_TRANSFER): split by frame header first, bypassing the SW/ordinary message path */
    if (kind === 1 && internal.__qz_port_frame_op__) {
      var op = internal.__qz_port_frame_op__(data);
      if (op === 1) {                       /* port message: deliver to a port in this runtime or relay */
        internal.__qz_route_port_message__(data);
        return;
      }
      if (op !== 2) return;                  /* unknown op: drop */
      data = internal.__qz_port_frame_body__(data);   /* strip the routing header */
    }
    var o = internal.__qz_deserialize__(data);
    /* Shutdown drain (M-P4): the parent sends this through the normal message
     * path, so FIFO guarantees every message queued before it was dispatched.
     * Reply with the dispatched count; do not deliver it to the user handler. */
    if (o && typeof o === 'object' && o.__qz_drain__ !== undefined) {
      pal.postMessage(internal.__qz_serialize__({ __qz_drain_ack__: o.__qz_drain__,
                                         n: internal.__qz_drained__ || 0 }));
      return;
    }
    internal.__qz_drained__ = (internal.__qz_drained__ || 0) + 1;
    /* SW control messages (parent thread → SW thread), kept out of the user message stream */
    if (o && typeof o === 'object' && o.__qz_sw__ === 'enter') {
      swEnter(o);
      return;
    }
    if (o && typeof o === 'object' && o.__qz_sw_lifecycle__) {
      swDispatchLifecycle(String(o.__qz_sw_lifecycle__));
      return;
    }
    if (o && typeof o === 'object' && o.__qz_sw_fetch__) {
      swDispatchFetch(o.__qz_sw_fetch__);
      return;
    }
    if (o && typeof o === 'object' && o.__qz_ports) {
      var ports = [];
      for (var i = 0; i < o.__qz_ports.length; i++) {
        ports.push(internal.__qz_port_from_ref__(o.__qz_ports[i]));
      }
      var inner = internal.__qz_deserialize__(o.__qz_payload);
      globalThis.dispatchEvent(new MessageEvent('message', {data: inner, ports: ports}));
    } else {
      globalThis.dispatchEvent(new MessageEvent('message', {data: o}));
    }
  };
  globalThis.close = function(){ pal.workerClose(); };
  globalThis.importScripts = function(){
    for (var i = 0; i < arguments.length; i++) {
      var url = String(arguments[i]);
      if (url.indexOf('file://') !== 0)
        throw new Error('importScripts: only file:// URLs');
      var code = pal.fsReadSync(url.slice(7));
      (0, eval)(code);
    }
  };
})(globalThis.__native_inject__);
