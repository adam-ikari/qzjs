/**
 * qzjs polyfill: MessageChannel, MessagePort, MessageEvent
 *
 * TC55/ECMA-429 requires MessageChannel for structured communication
 * between execution contexts. MessagePort extends EventTarget.
 *
 * Cross-thread MessagePort transfer (transferable):
 *   - Every port gets a globally-unique id (pal.portCreate, atomically
 *     allocated in C). A MessageChannel holds one entangled pair (id1/id2).
 *   - Same-thread messaging stays a direct JS object reference
 *     (_entangledPort). Cross-thread messaging (after a port is transferred
 *     to a Worker) goes through the existing worker byte channels
 *     (pal.workerPost parent→worker, pal.postMessage worker→parent) wrapped
 *     as {__port_msg: {target: <peerId>, payload: <serialized bytes>}}.
 *   - Every thread keeps a local registry (id → MessagePort). Inbound
 *     dispatch (worker.js / worker boot shim) recognizes {__port_msg} and
 *     routes to the local port.
 *
 * Depends on: EventTarget (must be loaded after event-target.js).
 */

import { internal } from './internal.js';
export function setupMessageChannel(pal) {
  if (typeof globalThis.EventTarget !== 'function') {
    throw new Error('MessagePort requires EventTarget to be loaded first');
  }
  if (typeof globalThis.structuredClone !== 'function') {
    throw new Error('MessagePort requires structuredClone to be loaded first');
  }

  /* Local port registry: (owner, id) → MessagePort. Each runtime (JSRuntime)
   * has its own copy of this module, so the Map is per-runtime.
   *
   * M-P3 endpoint identity: a port is identified by (owner, id), owner being
   * the endpoint that created it — 0 = mainRT/root, >0 = the worker id the
   * direct parent assigned at spawn (§8.2 "ids are allocated locally by the direct
   * parent": every runtime allocates ids locally, so two isolated processes both
   * hand out 1,2 — only the owner disambiguates). Under THREAD the C allocator is
   * process-global and ids never collide, but the composite key stays unique, so
   * behaviour is unchanged there. */
  var portRegistry = new Map();
  /* True inside a worker runtime: its pal has workerClose but not workerPost. */
  var inWorker = typeof pal.workerClose === 'function';

  /* ── §8.2 endpoint identity = path chain (u16 array of slot ids assigned by each
   * parent level, starting at the rt tree root) ──
   * root (main RT/host runtime) = []; child = parent path ++ [slot id assigned by
   * the parent]. The C side pal.selfPath() returns this runtime's full chain
   * (THREAD worker degrades to [workerId], flat PROCESS worker is [slot], nested
   * is [slot, slot, ...]). */
  function toPath(v) {
    if (v === undefined || v === null) return [];
    if (Array.isArray(v)) return v.slice();
    return [v | 0];
  }
  var ownerSelf = toPath(typeof pal.selfPath === 'function'
                           ? pal.selfPath()
                           : (inWorker ? pal.workerId() : []));
  /* This runtime's direct parent endpoint path (the root has no parent → itself,
   * as an unreachable placeholder). */
  function parentPath() {
    return ownerSelf.length ? ownerSelf.slice(0, ownerSelf.length - 1)
                            : ownerSelf.slice();
  }

  function pathEq(a, b) {
    if (!a || !b || a.length !== b.length) return false;
    for (var i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
  }
  /* strict prefix (not a true descendant when pref is shorter than or equal to p) */
  function pathIsPrefix(pref, p) {
    if (!pref || !p || pref.length >= p.length) return false;
    for (var i = 0; i < pref.length; i++) if (pref[i] !== p[i]) return false;
    return true;
  }

  /* §8.2 routing table (the "re-aim and forward" half of LCA relaying): port
   * identity → the new endpoint path where that port currently lives. After this
   * runtime transfers a port away again (a worker passing a port received from its
   * parent to a child / transferring its own port to the parent), the peer still
   * sends to the old endpoint -- if this runtime receives it but has no deliverable
   * port locally, it re-aims dest to the new endpoint from this table and forwards
   * hop by hop. The payload is not decoded, bytes stay as-is (§7.2). */
  var redirects = new Map();
  /* Transfer hook: a port moved from this runtime to destPath (called by
   * worker.js / boot shim) */
  internal.__qz_port_moved__ = function (owner, id, destPath) {
    redirects.set(portKey(toPath(owner), id), toPath(destPath));
  };
  function pathKey(p) { return p.join(','); }
  function portKey(ownerPath, id) { return pathKey(ownerPath) + ':' + id; }
  function registerPort(p) {
    if (p._id) portRegistry.set(portKey(p._owner, p._id), p);
  }
  function lookupPort(id, owner) {
    return portRegistry.get(portKey(owner === undefined ? ownerSelf : toPath(owner), id));
  }

  /* ── §8.2 port frames ──
   * A PORT_TRANSFER envelope payload is a variable-length LE routing header
   * followed by opaque structured-clone bytes (ipc_envelope.h): op, then the
   * dest path (where the target port currently lives), the key path (the
   * target port's home endpoint) and key_port. Routing compares the dest path
   * with this runtime's own path: equal → deliver locally; dest is a strict
   * descendant → forward down its next element; otherwise → forward up (the
   * LCA relay). The payload stays opaque (§7.2). */
  var OP_PORT_MSG = 1, OP_PORT_XFER = 2, PORT_HDR_MIN = 8;

  function toU8(b) { return b instanceof Uint8Array ? b : new Uint8Array(b); }
  function rdU16(u8, off) { return u8[off] | (u8[off + 1] << 8); }
  function rdU32(u8, off) {
    return (u8[off] | (u8[off + 1] << 8) | (u8[off + 2] << 16) |
            (u8[off + 3] << 24)) >>> 0;
  }
  function wrU16(u8, off, v) { u8[off] = v & 0xff; u8[off + 1] = (v >>> 8) & 0xff; }
  function wrU32(u8, off, v) {
    u8[off] = v & 0xff; u8[off + 1] = (v >>> 8) & 0xff;
    u8[off + 2] = (v >>> 16) & 0xff; u8[off + 3] = (v >>> 24) & 0xff;
  }
  /* Encode: 4-byte preamble + u16 path chain + u32 key_port, followed by opaque SC
   * bytes. */
  function portFrame(op, destPath, keyPath, keyPort, body) {
    var b = toU8(body);
    var dp = toPath(destPath), kp = toPath(keyPath);
    var hdr = PORT_HDR_MIN + 2 * (dp.length + kp.length);
    var u8 = new Uint8Array(hdr + b.length);
    u8[0] = op & 0xff; u8[1] = dp.length; u8[2] = kp.length; u8[3] = 0;
    var off = 4, i;
    for (i = 0; i < dp.length; i++) { wrU16(u8, off, dp[i]); off += 2; }
    for (i = 0; i < kp.length; i++) { wrU16(u8, off, kp[i]); off += 2; }
    wrU32(u8, off, keyPort >>> 0); off += 4;
    u8.set(b, off);
    return u8;
  }
  /* Parse the frame header → {op, dest, key, keyPort, hdr}; null if invalid/too short. */
  function portFrameHeader(bytes) {
    var u8;
    try { u8 = toU8(bytes); } catch (e) { return null; }
    if (u8.length < PORT_HDR_MIN) return null;
    var dl = u8[1], kl = u8[2];
    var hdr = PORT_HDR_MIN + 2 * (dl + kl);
    if (u8.length < hdr) return null;
    var off = 4, dest = [], key = [], i;
    for (i = 0; i < dl; i++) { dest.push(rdU16(u8, off)); off += 2; }
    for (i = 0; i < kl; i++) { key.push(rdU16(u8, off)); off += 2; }
    var keyPort = rdU32(u8, off); off += 4;
    return { op: u8[0], dest: dest, key: key, keyPort: keyPort, hdr: hdr };
  }
  /* Hop-by-hop forwarding: dest is a strict descendant of this runtime → send down
   * to the next element; otherwise forward up to the parent. The root runtime has no
   * parent, so a non-descendant dest is dropped (unreachable). */
  function forwardFrame(bytes, destPath) {
    if (pathIsPrefix(ownerSelf, destPath)) {
      var next = destPath[ownerSelf.length];
      if (internal.__qz_worker_post__)
        internal.__qz_worker_post__(next, bytes, 1);
      return true;
    }
    if (inWorker) { pal.postMessage(bytes, 1); return true; }
    return false;
  }


  /* op=2 (port transfer list) frame: delivered to the directly connected peer
   * channel; dest/key in the header take no part in routing (the receiver knows the
   * sender from the channel it arrived on) and are all empty. Used by worker.js /
   * the boot shim when building transfer frames, so the header layout is not
   * duplicated elsewhere. */
  function portXferFrame(body) { return portFrame(OP_PORT_XFER, [], [], 0, body); }
  /* Take the opaque SC bytes after the routing header of a PORT_TRANSFER frame
   * (used when unpacking op=2). */
  function portFrameBody(bytes) {
    var h = portFrameHeader(bytes);
    return toU8(bytes).subarray(h ? h.hdr : PORT_HDR_MIN);
  }
  /* ================================================================
   * MessageEvent
   * ================================================================ */
  class MessageEvent extends Event {
    constructor(type, options) {
      super(type, options);
      this._data = options?.data ?? null;
      this._origin = options?.origin ?? '';
      this._lastEventId = options?.lastEventId ?? '';
      this._source = options?.source ?? null;
      this._ports = options?.ports ?? [];
    }

    get data() { return this._data; }
    get origin() { return this._origin; }
    get lastEventId() { return this._lastEventId; }
    get source() { return this._source; }
    get ports() { return this._ports; }
  }

  /* ================================================================
   * MessagePort
   * ================================================================ */
  class MessagePort extends EventTarget {
    constructor(id, peerId, owner) {
      super();
      this._id = id;            /* allocated locally by owner (pal.portCreate) */
      this._peerId = peerId;    /* local id of the entangled peer (same owner as this port) */
      this._owner = owner === undefined ? ownerSelf : owner;  /* birth endpoint; unchanged by transfer */
      this._entangledPort = null;   /* direct reference within the same runtime */
      this._peerThread = 'local';   /* where the peer currently is: 'local' | 'parent' | workerId(>0) */
      this._detached = false;   /* transferred/closed */
      this._peerGone = false;   /* peer endpoint is dead (§8.2 failure semantics) */
      this._started = false;
      this._messageQueue = [];
      this._onmessage = null;
      this._onmessageerror = null;
    }

    get onmessage() { return this._onmessage; }
    set onmessage(fn) {
      if (this._onmessage) {
        this.removeEventListener('message', this._onmessage);
      }
      this._onmessage = fn;
      if (fn) {
        this.addEventListener('message', fn);
      }
      this._start();
    }

    get onmessageerror() { return this._onmessageerror; }
    set onmessageerror(fn) {
      if (this._onmessageerror) {
        this.removeEventListener('messageerror', this._onmessageerror);
      }
      this._onmessageerror = fn;
      if (fn) {
        this.addEventListener('messageerror', fn);
      }
    }

    /* Cross-runtime send: SC message bytes → PORT_TRANSFER frame (kind=1) → peer
     * endpoint channel. dest = where the peer currently lives (§8.2 path chain);
     * key = (owner path, peerId) target port identity. forwardFrame decides up/down
     * per hop (LCA relay). If the peer endpoint is dead → drop silently (matching the
     * spec semantics of silent postMessage after terminate). */
    _sendRemote(payloadBytes) {
      if (this._peerGone) return;
      var dest = toPath(this._peerThread);
      if (pathEq(dest, ownerSelf)) {
        /* Peer is in this runtime: deliver directly to the port in this table (no
         * detour through a channel). */
        var lp = portRegistry.get(portKey(this._owner, this._peerId));
        if (lp) lp._deliverRemote(toU8(payloadBytes));
        return;
      }
      var frame = portFrame(OP_PORT_MSG, dest, this._owner, this._peerId,
                            payloadBytes);
      /* Send down if the target is downstream of this runtime, otherwise up
       * (forwardFrame decides the direction). */
      forwardFrame(frame, dest);
    }

    postMessage(message, transfer) {
      if (this._detached) {
        throw new Error('MessagePort: port is detached');
      }
      if (this._peerThread === 'local') {
        if (!this._entangledPort) return;
        // Structured clone the message data. Clone failure must rethrow to
        // the postMessage caller (WHATWG HTML §message-port-post-steps:
        // "failed to serialize" → throw a "DataCloneError" DOMException).
        // messageerror is only for receive-side deserialization failures.
        var data = globalThis.structuredClone(
          message, transfer ? { transfer: transfer } : undefined);

        var event = new MessageEvent('message', { data: data, ports: [] });
        var peer = this._entangledPort;

        /* postMessage never runs the receiver's handler synchronously: the
         * message is a task, so it lands after the caller's own microtasks
         * (WHATWG HTML §message-port-post-steps). Queuing as a microtask
         * keeps that ordering in this single-threaded runtime. */
        queueMicrotask(function () {
          if (peer._started) {
            peer.dispatchEvent(event);
          } else {
            peer._messageQueue.push(event);
          }
        });
      } else {
        /* Cross-thread: serialize the message (including transfer) → wrap → send */
        var bytes = internal.__qz_serialize__(message, transfer);
        this._sendRemote(bytes);
      }
    }

    /* Inbound: receive a cross-thread port message (payload is serialized bytes) */
    _deliverRemote(payloadBytes) {
      var v;
      try { v = internal.__qz_deserialize__(payloadBytes); }
      catch (err) {
        var errEvent = new MessageEvent('messageerror', { data: err });
        this.dispatchEvent(errEvent);
        return;
      }
      var event = new MessageEvent('message', { data: v, ports: [] });
      if (this._started) {
        this.dispatchEvent(event);
      } else {
        this._messageQueue.push(event);
      }
    }

    start() {
      this._start();
    }

    _start() {
      if (this._started) return;
      this._started = true;

      // Flush queued messages
      for (var i = 0; i < this._messageQueue.length; i++) {
        this.dispatchEvent(this._messageQueue[i]);
      }
      this._messageQueue = [];
    }

    close() {
      this._detached = true;
      this._entangledPort = null;
      this._started = false;
      this._messageQueue = [];
      portRegistry.delete(portKey(this._owner, this._id));   /* leave the table: routing no longer hits it */
    }
  }

  /* ================================================================
   * MessageChannel
   * ================================================================ */
  class MessageChannel {
    constructor() {
      var ids = pal.portCreate();
      this._port1 = new MessagePort(ids.id1, ids.id2);
      this._port2 = new MessagePort(ids.id2, ids.id1);
      this._port1._entangledPort = this._port2;
      this._port2._entangledPort = this._port1;
      registerPort(this._port1);
      registerPort(this._port2);
    }

    get port1() { return this._port1; }
    get port2() { return this._port2; }
  }
  internal.__qz_port_xfer_frame__ = portXferFrame;
  internal.__qz_port_frame_body__ = portFrameBody;
  globalThis.MessageChannel = MessageChannel;
  globalThis.MessagePort = MessagePort;
  globalThis.MessageEvent = MessageEvent;

  /* For worker.js / boot shim to look up a local port (updating the peer endpoint on
   * transfer) */
  internal.__qz_lookup_port__ = lookupPort;

  /* ================================================================
   * Cross-process routing helpers (used by worker.js / boot shim dispatch)
   * ================================================================ */
  /* The op of a PORT_TRANSFER frame (0 = not a port frame). The receiver checks
   * kind=1 + op first: op=1 goes endpoint routing, op=2 is a port transfer list. */
  internal.__qz_port_frame_op__ = function (bytes) {
    var u8;
    try { u8 = toU8(bytes); } catch (e) { return 0; }
    if (u8.length < PORT_HDR_MIN) return 0;
    if (u8[0] === OP_PORT_XFER) return OP_PORT_XFER;   /* op is byte 0, not a u32 */
    var h = portFrameHeader(u8);
    return h ? h.op : 0;
  };

  /* op=1: deliver or forward hop by hop according to the frame header's dest path
   * (§8.2) --
   *   dest == this runtime's path → deliver locally to the port at
   *     (key path, key_port); if that port was transferred away again → re-aim and
   *     forward per the routing table (LCA relay);
   *   dest is a strict descendant of this path → send down to the next element;
   *   otherwise → forward up to the parent (the parent applies the same rule; the
   *     direction flips at the LCA).
   * Returns true when consumed. Target endpoint dead / no such port → drop silently
   * (no throw). */
  internal.__qz_route_port_message__ = function (bytes) {
    var h = portFrameHeader(bytes);
    if (!h) return false;
    var u8 = toU8(bytes);
    if (pathEq(h.dest, ownerSelf)) {
      var key = portKey(h.key, h.keyPort);
      var port = portRegistry.get(key);
      if (port && !port._detached) {
        port._deliverRemote(u8.subarray(h.hdr));
        return true;
      }
      /* §8.2 re-aim forwarding: this runtime once had that port (since transferred
       * away / removed from the table), so re-aim dest to its new endpoint from the
       * routing table, re-encode the header (payload bytes as-is) and keep forwarding
       * hop by hop. */
      var redir = redirects.get(key);
      if (redir) {
        var rf = portFrame(h.op, redir, h.key, h.keyPort, u8.subarray(h.hdr));
        forwardFrame(rf, redir);
      }
      return true;   /* target endpoint dead / no such port → drop silently (no throw) */
    }
    return forwardFrame(u8, h.dest);
  };

  /* Endpoint death (fd EOF / terminate) → clean the routing tables (§8.2 failure
   * semantics):
   *   - proxy ports belonging to that endpoint: the real port vanished with the
   *     process → remove from the table and set peerGone;
   *   - local ports whose peer is at that endpoint: dispatch an 'error' event (peer
   *     unreachable), later postMessage calls are dropped silently. Idempotent
   *     (repeated death notifications have no effect).
   * owner is the §8.2 path chain (array; a number is normalized to a one-element
   * path). */
  internal.__qz_endpoint_dead__ = function (owner) {
    var op = toPath(owner);
    /* That endpoint is dead → routing entries landing on it are stale (re-aim
     * target unreachable). */
    var stale = [];
    redirects.forEach(function (d, k) {
      if (d.length >= op.length && pathEq(d.slice(0, op.length), op))
        stale.push(k);
    });
    for (var si = 0; si < stale.length; si++) redirects.delete(stale[si]);
    var dead = [];
    portRegistry.forEach(function (p, k) {
      if (pathEq(p._owner, op)) dead.push([k, p, 'own']);
      else if (Array.isArray(p._peerThread) && pathEq(p._peerThread, op))
        dead.push([k, p, 'peer']);
    });
    for (var i = 0; i < dead.length; i++) {
      var k = dead[i][0], p = dead[i][1], why = dead[i][2];
      if (p._peerGone) continue;   /* idempotent: repeated death notices have no effect */
      /* Always only set _peerGone (postMessage drops silently), **never**
       * _detached -- the latter makes postMessage throw, while the spec semantics
       * after terminate are silent. */
      p._peerGone = true;
      if (why === 'own') {
        p._entangledPort = null;
        portRegistry.delete(k);   /* leave the table: routing no longer hits that endpoint's port */
      } else {
        var ev;
        try {
          ev = new Event('error');
          ev.message = 'MessagePort: peer endpoint ' + owner + ' is gone';
        } catch (e) { ev = { type: 'error' }; }
        try { p.dispatchEvent(ev); } catch (e2) { /* listener exception does not affect cleanup */ }
      }
    }
  };

  /* Called by structured-clone when deserializing a MessagePort reference:
   * info = {id, peerId, owner, peerThread} → returns a new usable MessagePort
   * proxy (the original is detached after transfer; a new reference is always a
   * new object; the local table entry for the same (owner,id) is overwritten with
   * the new proxy).
   *
   * Entanglement rebuild: if the peer (lookupPort(info.peerId, info.owner)) is
   * already local -- a multi-hop transfer bringing the port back to its birth
   * runtime (parent→worker→parent) -- rebuild same-runtime entanglement (both
   * sides _peerThread='local' + _entangledPort pointing at each other), after
   * which the two ports dispatch locally and directly; otherwise the peer is at
   * another endpoint and remote routing follows info.peerThread. */
  internal.__qz_port_from_ref__ = function (info) {
    if (!info || info.id === undefined || info.id === null) {
      throw new DOMException('invalid MessagePort reference', 'DataCloneError');
    }
    var owner = info.owner === undefined ? ownerSelf : toPath(info.owner);
    var p = new MessagePort(info.id, info.peerId, owner);
    p._detached = false;
    var peer = lookupPort(info.peerId, owner);
    if (peer && peer !== p) {
      p._peerThread = 'local';
      p._entangledPort = peer;
      peer._peerThread = 'local';
      peer._entangledPort = p;
    } else {
      /* Peer at another endpoint: §8.2 path chain. 'local' (the peer should be in
       * this runtime but is not in the table) degrades to this runtime's own path;
       * compatible with the old wire's 'parent'/numeric labels. */
      var pt = info.peerThread;
      if (pt === undefined || pt === null || pt === 'local')
        p._peerThread = ownerSelf.slice();
      else if (pt === 'parent')
        p._peerThread = parentPath();
      else
        p._peerThread = toPath(pt);
    }
    registerPort(p);
    return p;
  };
}
