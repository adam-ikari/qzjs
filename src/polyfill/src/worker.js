/**
 * qzjs polyfill: Web Worker (parent side)
 *
 * W3C-style Worker class backed by a real execution backend (worker_backend):
 *
 *   THREAD  — each worker is its own qz_t with its own thread/loop/JSRuntime
 *             (execution model A), spawned via pal.spawnWorker (C-side slot).
 *   PROCESS — layered spawn: the JS layer wraps generic process primitives
 *             (pal.processSpawn etc.; C only provides "launch any executable +
 *             envelope byte channel") into Worker semantics. Write a temp
 *             script → processSpawn(qzjs-rt) → processOnMessage/processPost/
 *             processTerminate. The public interface (new Worker/postMessage/onmessage/
 *             terminate) is identical to the THREAD backend.
 *
 *   - new Worker(url)           — load script synchronously (file:// only in v1,
 *                                 via pal.fsReadSync), spawn worker, returns
 *                                 instance keyed by worker id.
 *   - w.postMessage(value)      — structured-clone bytes → per-backend send
 *                                 (pal.workerPost / pal.processPost).
 *   - w.terminate()             — per-backend stop (pal.workerTerminate /
 *                                 pal.processTerminate).
 *   - w.onmessage               — fires with MessageEvent whose data is
 *                                 deserialized from the worker's bytes.
 *   - w.onerror                 — fires when the worker script throws at the
 *                                 top level; the event's data is
 *                                 {type:'error', error:<message>}.
 *
 * Inbound routing: internal.__qz_dispatch__(data, source). source 0 = host (delegates
 * to host-messaging's handler verbatim); source > 0 = THREAD worker id. PROCESS
 * worker inbound arrives via pal.processOnMessage callback directly (per-handle,
 * no source label) and funnels into the same deliverToWorker dispatch.
 * internal.__qz_worker_post__(workerId, bytes) is the unified parent→worker byte
 * channel (both backends) that message-channel.js uses for MessagePort routing.
 *
 * Depends on: MessageEvent (message-channel.js), internal.__qz_serialize__ /
 * internal.__qz_deserialize__ (structured-clone.js), host-messaging.js (invoked after
 * it in index.js so the host handler can be captured for delegation).
 */

import { internal } from './internal.js';
export function setupWorker(pal) {
  var self = globalThis;
  /* ── Shutdown drain (M-P4) ──
   * The host's graceful close calls internal.__qz_drain_workers__ from the C idle check.
   * We send a sentinel through each PROCESS worker's normal message path; the
   * worker boot replies with the dispatched count once it reaches the sentinel
   * (FIFO: every earlier message was dispatched). A 5s timer keeps the loop
   * non-idle while waiting and makes the timeout visible. */
  var drainState = null;
  var drainDone = false;
  function drainAck(id) {
    if (!drainState || !drainState.pending.has(id)) return;
    drainState.pending.delete(id);
    if (drainState.pending.size) return;
    if (drainState.timer !== null) clearTimeout(drainState.timer);
    drainState = null;
    drainDone = true;
  }
  internal.__qz_drain_workers__ = function () {
    if (drainDone) return true;
    if (drainState) return !!drainState.done;
    var procs = [];
    workers.forEach(function (w) {
      if (w && w._proc && !w._proc._dead) procs.push(w);
    });
    if (!procs.length) { drainDone = true; return true; }
    var st = { pending: new Set(), done: false, timer: null };
    drainState = st;
    st.timer = setTimeout(function () {
      st.timer = null;
      st.done = true;
      internal.__qz_drain_timed_out__ = true;
      st.pending.clear();   /* the runtime reports the timeout (log + exit code) */
    }, 5000);
    for (var i = 0; i < procs.length; i++) {
      var w = procs[i];
      st.pending.add(w._id);
      try { w.postMessage({ __qz_drain__: w._id }); }
      catch (e) { st.pending.delete(w._id); }
    }
    if (!st.pending.size) {
      if (st.timer !== null) clearTimeout(st.timer);
      drainState = null; drainDone = true;
      return true;
    }
    return false;
  };
  var workers = new Map();   /* worker id -> Worker instance (THREAD ids 1-16,
                                PROCESS ids >= 1000; the two backends never collide) */


  /* §8.2 this runtime's path chain (C-side pal.selfPath; root runtime = []). Used for
   * endpoint identity (owner/peerThread of port proxies) and worker-death table cleanup. */
  var selfPath = (typeof pal.selfPath === 'function') ? pal.selfPath() : [];
  function childPath(id) {
    var p = selfPath.slice();
    if (typeof id === 'number') p.push(id);
    return p;
  }
  // Synchronous script load. v1: file:// only.
  function loadScript(url) {
    if (typeof url !== 'string' || url.indexOf('file://') !== 0) {
      throw new Error('Worker: only file:// URLs are supported in v1');
    }
    return pal.fsReadSync(url.slice('file://'.length));
  }

  /* ── PROCESS backend wrapper (layered spawn, Phase C) ──
   * Source is piped to the child process (--script-stdin + opts.source) → processSpawn →
   * processOnMessage/processPost/processTerminate. Worker ids start at 1000,
   * clear of the C thread backend slots 1-16. No /tmp script file is written any more: the source
   * only ever travels in memory and over the socketpair -- no plaintext on disk, no unlink/leak,
   * no name collisions, and no argv length limit. */
  var procWorkerSeq = 1000;
  function ProcessWorker(code) {
    var id = ++procWorkerSeq;
    /* §8.2: this node's full path = parent path ++ [local slot id], passed to the child
     * via --path (process ids are allocated locally by the direct parent and collide across
     * levels -- only the path chain can disambiguate routing). */
    var pathArg = selfPath.concat([id]).join(',');
    var argv = ['qzjs-rt', '--qzjs-worker', '--parent-fd', '3',
                '--worker-id', String(id), '--path', pathArg,
                '--script-stdin'];
    var handle = pal.processSpawn(null, argv,
                   { role: 0, id: id, handshake: true, source: code });
    this._id = id;
    this._handle = handle;
    this._dead = false;
    this._closing = false;   /* M-P4 §9.3: closing notification when the worker closes itself */
  }
  ProcessWorker.prototype.post = function (bytes, kind, corr) {
    if (this._dead) return false;
    return pal.processPost(this._handle, bytes, kind, corr);
  };
  ProcessWorker.prototype.terminate = function () {
    if (this._dead) return;
    this._dead = true;
    pal.processTerminate(this._handle);
  };
  /* Liveness ping (parent → sub worker, explicit calls only): detects whether the sub worker
   * event loop is blocked. Returns 0=healthy / 1=timeout (sub worker loop blocked) / -1=channel dead. */
  ProcessWorker.prototype.ping = function (timeoutMs) {
    if (this._dead) return -1;
    return pal.processPing(this._handle, timeoutMs === undefined ? 1000 : timeoutMs);
  };

  function Worker(url) {
    var code = loadScript(url);
    var isProc = pal.workerBackend() === 'process';
    this._onmsg = null;
    this._onerror = null;
    this._onmsgErr = null;
    this._listeners = new Map();      /* type -> [{callback, once}] (EventTarget support) */
    var w = this;
    if (isProc) {
      this._proc = new ProcessWorker(code);
      this._id = this._proc._id;
      this._send = function (bytes, kind, corr) { return w._proc.post(bytes, kind, corr); };
      this._terminate = function () { w._proc.terminate(); };
      /* Inbound: received directly from processOnMessage ((bytes, kind); kind=1 = PORT_TRANSFER frame).
       * EOF (bytes === null) → mark dead + clear the endpoint routing table (peer ports get an error,
       * later posts are silently dropped); post/terminate stay idempotent and safe.
       * kind=4 (STORAGE, M-P4 §10.2) → this worker's localStorage request (the request half of a
       * synchronous RPC) → handed to the owner handler (internal.__qz_storage_dispatch__ registered by
       * local-storage.js); it does not enter the application message stream.
       * kind=3 (CONTROL) → protocol plane, not the application message stream; the worker's own
       * closing notification is consumed here (the subsequent EOF is then not treated as a crash, §9.3). */
      pal.processOnMessage(this._proc._handle, function (bytes, kind, corr) {
        if (bytes === null) {
          /* §9.3 crash detection: peer EOF. A normal termination does not fire onerror --
           *   · explicit terminate: ProcessWorker.terminate() sets _dead before killing the process;
           *   · worker self close(): the process backend sends CONTROL closing first, then exits (_closing);
           * any other EOF (kill -9 / segfault) = crash → dispatch an error event on the main RT side. */
          var crashed = !w._proc._dead && !w._proc._closing;
          w._proc._dead = true;
          /* EOF is terminal for this worker: remove it from the live table so
           * shutdown drain / later idle checks do not wait on it, and so the
           * Worker object can be collected. */
          workers.delete(w._proc._id);
          /* A worker that dies while a shutdown drain is waiting on it can no
           * longer send its ack; retire it so the drain does not time out. */
          if (drainState) drainAck(w._proc._id);
          /* §8.2 endpoint-death table cleanup (path-chain identity: this worker's child endpoints). */
          if (internal.__qz_endpoint_dead__)
            internal.__qz_endpoint_dead__(childPath(w._proc._id));
          if (crashed) w._deliverError('Worker process exited unexpectedly');
          return;
        }
        if (kind === 3) {
          /* Payload is an ArrayBuffer (C side JS_NewArrayBufferCopy) -- scan by bytes for
           * "closing" to detect a self-close (avoiding Uint8Array assumptions). */
          var u8 = (bytes instanceof Uint8Array) ? bytes : new Uint8Array(bytes);
          var txt = '';
          for (var i = 0; i < u8.length; i++) txt += String.fromCharCode(u8[i]);
          if (txt.indexOf('closing') >= 0) w._proc._closing = true;
          return;
        }
        if (kind === 4) {
          /* §10.2 single-owner proxy: the owner (root runtime) executes in place; a non-root
           * runtime is a relay node (N-P4) -- it forwards the subtree's request up to the parent, and
           * the owner's reply coming back down the parent channel is paired by corr on the C side
           * (concurrent correlation ids, see ipc_envelope.h). */
          if (typeof internal.__qz_storage_dispatch__ === 'function')
            internal.__qz_storage_dispatch__(bytes, w._proc._id, corr);
          else if (typeof pal.storageRelay === 'function')
            pal.storageRelay(bytes, w._proc._id, corr);
          return;
        }
        var ww = workers.get(w._proc._id);
        if (ww) deliverToWorker(ww, bytes, kind);
      });
    } else {
      var id = pal.spawnWorker(code);   /* blocks synchronously until the worker is ready; throws Error on failure */
      this._id = id;
      this._send = function (bytes, kind) { return pal.workerPost(w._id, bytes, kind); };
      this._terminate = function () { pal.workerTerminate(w._id); };
    }
    workers.set(this._id, this);
    Object.defineProperty(this, 'onmessage', {
      get: function () { return w._onmsg; },
      set: function (fn) { w._onmsg = fn; },
      configurable: true,
    });
    Object.defineProperty(this, 'onerror', {
      get: function () { return w._onerror; },
      set: function (fn) { w._onerror = fn; },
      configurable: true,
    });
    Object.defineProperty(this, 'onmessageerror', {
      get: function () { return w._onmsgErr; },
      set: function (fn) { w._onmsgErr = fn; },
      configurable: true,
    });
  }

  Worker.prototype.addEventListener = function (type, callback, options) {
    if (typeof type !== 'string') return;
    if (typeof callback !== 'function' &&
        !(callback && typeof callback.handleEvent === 'function')) return;
    if (!this._listeners.has(type)) this._listeners.set(type, []);
    var list = this._listeners.get(type);
    for (var i = 0; i < list.length; i++) {
      if (list[i].callback === callback) return;
    }
    list.push({ callback: callback, once: !!(options && options.once) });
  };

  Worker.prototype.removeEventListener = function (type, callback) {
    if (typeof type !== 'string') return;
    var list = this._listeners.get(type);
    if (!list) return;
    for (var i = 0; i < list.length; i++) {
      if (list[i].callback === callback) { list.splice(i, 1); return; }
    }
  };

  Worker.prototype.dispatchEvent = function (event) {
    var type = event && event.type;
    if (typeof type !== 'string') return false;
    var handlers = [];
    var list = this._listeners.get(type);
    if (list) handlers = handlers.concat(list.slice());
    if (type === 'message' && typeof this._onmsg === 'function') handlers.push(this._onmsg);
    if (type === 'error' && typeof this._onerror === 'function') handlers.push(this._onerror);
    if (type === 'messageerror' && typeof this._onmsgErr === 'function') handlers.push(this._onmsgErr);
    for (var i = 0; i < handlers.length; i++) {
      var entry = handlers[i];
      try {
        /* entry has two forms: a bare function (built-in handlers like onmessage) or
         * {callback, once} (objects stored by addEventListener; callback may be a
         * function or an object with handleEvent) */
        var target = typeof entry === 'function' ? entry : entry.callback;
        var cb = typeof target === 'function'
          ? target
          : (target && typeof target.handleEvent === 'function' ? target.handleEvent : undefined);
        if (typeof cb === 'function') cb.call(this, event);
      } catch (err) {
        if (typeof globalThis.reportError === 'function') globalThis.reportError(err);
        else if (globalThis.console) console.error('Error in worker event listener:', err);
      }
      if (entry && entry.once && list) {
        var idx = list.indexOf(entry);
        if (idx >= 0) list.splice(idx, 1);
      }
    }
    return true;
  };

  /* C-side worker error notification (wire format {type:'error', error:<msg>}) →
   * ErrorEvent('error'), keeping e.data for the historical onerror contract. */
  Worker.prototype._deliverError = function (msg) {
    var ev;
    try {
      ev = new ErrorEvent('error', { message: String(msg), error: new Error(String(msg)), cancelable: true });
    } catch (err) {
      try { ev = new Event('error'); } catch (e2) { ev = { type: 'error' }; }
      ev.message = String(msg);
    }
    ev.data = { type: 'error', error: String(msg) };
    this.dispatchEvent(ev);
  };

  Worker.prototype.postMessage = function (value, transfer) {
    /* Pull the MessagePorts out of the transfer list (other ArrayBuffers serialize as usual),
     * encode them into a PORT_TRANSFER frame (op=2): 16B header + SC({__qz_ports, __qz_payload}).
     * Transfer semantics: the original port is marked detached; the peer port left on the parent
     * side gets _peerThread pointing at the worker (future messages are delivered to that endpoint).
     * The ref carries the owner -- across processes local ids collide between processes, so the
     * receiver registers proxies by (owner,id) (§8.2). */
    var ports = [];
    var abTransfer;
    if (transfer && transfer.length) {
      abTransfer = [];
      for (var i = 0; i < transfer.length; i++) {
        var t = transfer[i];
        if (typeof MessagePort !== 'undefined' && t instanceof MessagePort) {
          /* ref.peerThread = the endpoint where the transferred port's peer currently lives
           * (from the receiver's perspective). Peer still in this runtime ('local') → from the
           * receiver that is this sender endpoint = selfPath; already elsewhere (path) → kept as is. */
          ports.push({ id: t._id, peerId: t._peerId, owner: t._owner,
                       peerThread: (t._peerThread === 'local'
                                      ? selfPath.slice() : t._peerThread) });
          t._detached = true;   /* the original port was transferred and is no longer usable */
          /* §8.2 routing table: this port moved from this runtime to the sub worker (the peer may
           * still send to the old endpoint → when this runtime finds it locally but the port is
           * detached, the table redirects it). */
          if (internal.__qz_port_moved__)
            internal.__qz_port_moved__(t._owner, t._id, childPath(this._id));
          var peer = internal.__qz_lookup_port__(t._peerId, t._owner);
          if (peer) peer._peerThread = childPath(this._id);  /* the peer now lives in the sub worker */
        } else {
          abTransfer.push(t);
        }
      }
      if (!abTransfer.length) abTransfer = undefined;
    }
    var dataBytes = internal.__qz_serialize__(value, abTransfer);
    if (ports.length) {
      var wrapped = internal.__qz_serialize__(
        { __qz_ports: ports, __qz_payload: dataBytes });
      this._send(internal.__qz_port_xfer_frame__(wrapped), 1);
    } else {
      this._send(dataBytes);
    }
  };

  Worker.prototype.terminate = function () {
    try {
      this._terminate();
    } finally {
      workers.delete(this._id);
      /* Explicit termination must clear the endpoint routing table too (the process backend has
       * a separate EOF path; this covers normal termination of both THREAD and process backends,
       * and calling twice is idempotent). */
      if (internal.__qz_endpoint_dead__)
        internal.__qz_endpoint_dead__(childPath(this._id));
    }
  };

  /* Liveness ping (parent → sub worker, explicit calls only): detects whether the sub worker event loop
   * is blocked. PROCESS backend goes through pal.processPing; THREAD backend always returns 0 (same-process
   * loop, no separate event loop to probe -- a busy thread means a busy main thread, so the semantics do not apply and it is treated as healthy).
   * Returns 0=healthy / 1=timeout (sub worker loop blocked) / -1=channel dead. */
  Worker.prototype.ping = function (timeoutMs) {
    if (this._proc && typeof this._proc.ping === 'function')
      return this._proc.ping(timeoutMs);
    return 0;   /* THREAD backend: no separate event loop, always healthy */
  };

  /* Whether this is a C-side worker error notification: {type:'error', error:<string>}.
   * error must be a string to rule out misrouted user messages as far as possible; telling
   * them apart completely needs a C-side wire marker (see the report). */
  function isWorkerError(d) {
    return d && typeof d === 'object' &&
           d.type === 'error' && typeof d.error === 'string';
  }

  /* Common inbound dispatch: cloned bytes → deserialize → MessageEvent/port routing/error notification.
   * Shared by THREAD's internal.__qz_dispatch__ and PROCESS's processOnMessage callback.
   * kind=1 (PORT_TRANSFER) first splits by frame header: op=1 is a port message (deliver or relay
   * by dest endpoint), op=2 is a port transfer list (unpack, rebuild proxies, then dispatch MessageEvent). */
  function deliverToWorker(w, dataBytes, kind) {
    var d;
    if (kind === 1 && internal.__qz_port_frame_op__) {
      var op = internal.__qz_port_frame_op__(dataBytes);
      if (op === 1) {
        internal.__qz_route_port_message__(dataBytes);
        return;   /* a port message belongs to a port, not dispatched to Worker.onmessage */
      }
      if (op !== 2) return;   /* unknown op: not part of the protocol, drop */
      dataBytes = internal.__qz_port_frame_body__(dataBytes);  /* strip the routing header */
    }
    try { d = internal.__qz_deserialize__(dataBytes); }
    catch (err) {
      /* Deserialization failed: fire the worker's messageerror event per spec */
      var errEv;
      try { errEv = new MessageEvent('messageerror'); }
      catch (e2) { errEv = new Event('messageerror'); }
      w.dispatchEvent(errEv);
      return;
    }
    if (d && typeof d === 'object' && d.__qz_drain_ack__ !== undefined) { drainAck(d.__qz_drain_ack__); return; }
    /* Worker message carrying transferred MessagePorts: unpack ports + payload */
    if (d && typeof d === 'object' && d.__qz_ports) {
      var ports = [];
      try {
        for (var i = 0; i < d.__qz_ports.length; i++) {
          ports.push(internal.__qz_port_from_ref__(d.__qz_ports[i]));
        }
      } catch (err) { reportError(err); return; }
      var inner;
      try { inner = internal.__qz_deserialize__(d.__qz_payload); }
      catch (err) { reportError(err); return; }
      if (isWorkerError(inner)) { w._deliverError(inner.error); return; }
      var ev2;
      try { ev2 = new MessageEvent('message', { data: inner, ports: ports }); }
      catch (err) { reportError(err); return; }
      w.dispatchEvent(ev2);
      return;
    }
    if (isWorkerError(d)) { w._deliverError(d.error); return; }
    var e;
    try {
      e = new MessageEvent('message', { data: d });
    } catch (err) {
      reportError(err);
      return;
    }
    w.dispatchEvent(e);
  }

  globalThis.Worker = Worker;

  /* Unified parent→worker byte channel (THREAD: pal.workerPost; PROCESS: processPost).
   * message-channel.js uses it to route MessagePort cross-thread messages. An existing worker
   * counts as a successful delivery (THREAD's workerPost returns undefined; PROCESS's processPost
   * returning false for a dead handle is silenced here to match THREAD semantics). corr = STORAGE
   * relay correlation id (echoed back in the owner's reply, defaults to undefined → 0). */
  internal.__qz_worker_post__ = function (workerId, bytes, kind, corr) {
    var w = workers.get(workerId);
    if (!w) return false;
    w._send(bytes, kind, corr);
    return true;
  };

  // Route inbound messages: source 0 = host JSON, > 0 = THREAD worker bytes.
  // (PROCESS worker inbound bypasses this — processOnMessage callback.)
  var hostDispatch = internal.__qz_dispatch__;
  internal.__qz_dispatch__ = function (data, source, kind) {
    if (source === 0) {
      /* Nested spawn: this worker also loaded the Worker polyfill → use the overridden dispatch; parent
       * messages (including PORT_TRANSFER frames) must pass kind through to the boot shim for splitting,
       * otherwise port frames are deserialized as ordinary messages (the whole frame has a routing header → null/garbage). */
      hostDispatch(data, source, kind);
      return;
    }
    var w = workers.get(source);
    if (!w) return;
    deliverToWorker(w, data, kind);
  };
}
