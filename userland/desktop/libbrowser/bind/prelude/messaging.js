// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- MessageChannel
  // The ports of this heap that stand for an end of a pair that crosses agents (the number of the end -> the port).
  var remotePorts = new SAFE_MAP();
  // A port's messages wait in its queue until the port is started (start(), or an onmessage handler set), then
  // each is a task of its own.
  function portFlush(port) {
    if (port._pending || !port._started || port._queue.length === 0) return;
    port._pending = true;
    SET_TIMEOUT(function () {
      var item, ev;
      port._pending = false;
      while (port._open && port._queue.length !== 0) {
        item = port._queue.shift();
        // A message that could not be written or read only takes its place in the order.
        if (item.failed) continue;
        ev = new MessageEvent('message', { data: item.data, ports: item.ports });
        EVENT_TARGET_DISPATCH(port, ev);
      }
    }, 0);
  }
  // Closes a port (and the end it is, when it crosses agents); the messages that wait in it let go of the ports they own.
  function shut(port) {
    var queue = port._queue, early = port._early, i;
    if (port._neutered || !port._open) return;
    port._open = false; port._queue = []; port._early = null;
    if (port._id !== 0) { native.portClose(port._id); MAP_DELETE(remotePorts, port._id); }
    for (i = 0; i < queue.length; i++) dropItem(queue[i]);
    if (early !== null) early.forEach(dropItem);
  }
  // A message that is not delivered closes the ports it owns (those made for it when it arrived from another agent).
  function dropItem(item) {
    var i;
    if (item.own) for (i = 0; i < item.ports.length; i++) shut(item.ports[i]);
  }
  // A message that waited in a port that is carried goes to the end's next home under its number; one that could not be written there is a gap that is filled, and its ports are closed.
  function requeue(end, item) {
    var written = false;
    try { written = native.portRequeue(end, item.seq, item.data, item.ports, item.failed === true); } catch (e) {
      try { native.portRequeue(end, item.seq, undefined, undefined, true); } catch (e2) { /* the end is gone */ }
    }
    if (!written) dropItem(item);
  }
  // The onmessage handler of each port: { f: the function, t: native.incumbent() of the script that set it, l: whether the listener is put }.
  // It is kept here, out of the page's reach, with the token.
  var PORT_ONMESSAGE = new SAFE_WEAK_MAP();
  class MessagePort extends EventTarget {
    constructor(key) {
      if (key !== KEY) throw new TypeError('Illegal constructor');
      super();
      hidden(this, '_peer', null); hidden(this, '_open', true);
      hidden(this, '_started', false); hidden(this, '_pending', false); hidden(this, '_queue', []);
      // The number of the end this port is, once it crosses agents (0: its pair is in this heap); whether it was transferred.
      hidden(this, '_id', 0); hidden(this, '_neutered', false);
      // The number of the next message of the end to put in the queue, and the messages that arrived before it (number -> message).
      hidden(this, '_next', 1); hidden(this, '_early', null);
      hidden(this, '_onmessageerror', null);
    }
    get onmessage() { var h = WEAK_MAP_GET(PORT_ONMESSAGE, this); return h ? h.f : null; }
    set onmessage(f) {
      var self = this, h = WEAK_MAP_GET(PORT_ONMESSAGE, this);
      if (!h) { h = { f: null, t: null, l: false }; WEAK_MAP_SET(PORT_ONMESSAGE, this, h); }
      h.f = typeof f === 'function' ? f : null;
      h.t = h.f !== null ? native.incumbent() : null;
      // The handler is a listener of the message event, put in the order of the listeners when it is first set.
      if (h.f !== null && !h.l) {
        h.l = true;
        EVENT_TARGET_ADD(this, 'message', function (e) { var c = WEAK_MAP_GET(PORT_ONMESSAGE, self); if (c && typeof c.f === 'function') native.callAs(c.t, c.f, self, e); });
      }
      this.start();
    }
    get onmessageerror() { return this._onmessageerror; }
    set onmessageerror(f) { this._onmessageerror = typeof f === 'function' ? f : null; }
    postMessage(data, transfer) {
      var peer = this._peer, ports = [], i;
      if (arguments.length === 0)
        throw new TypeError("Failed to execute 'postMessage' on 'MessagePort': 1 argument required, but only 0 present.");
      // The transfer list (an array, or the options' transfer).
      if (transfer !== null && typeof transfer === 'object' && typeof transfer[Symbol.iterator] !== 'function') transfer = transfer.transfer;
      // A port that was transferred, or closed, sends nothing.
      if (this._neutered || !this._open) return;
      // An end of a pair that crosses agents sends over the embedder's registry.
      if (this._id !== 0) { native.portPost(this._id, data, transfer, this); return; }
      if (!peer) return;
      if (transfer) for (i = 0; i < transfer.length; i++) if (transfer[i] !== null && typeof transfer[i] === 'object') ports.push(transfer[i]);
      peer._queue.push({ data: data, ports: ports });
      portFlush(peer);
    }
    start() { if (this._neutered) return; this._started = true; portFlush(this); }
    close() { shut(this); }
    // The port's other end went to another agent: this port is the end the embedder keeps under that number, at home here.
    _goRemote(id) {
      var next, queue = this._queue, i;
      this._id = id; this._peer = null;
      MAP_SET(remotePorts, id, this);
      next = native.portClaim(id);
      if (!next) { this._open = false; MAP_DELETE(remotePorts, id); return; }
      // What waited here was numbered when the pair was opened: the numbers just before the one the registry hands out next.
      for (i = 0; i < queue.length; i++) queue[i].seq = next - queue.length + i;
      this._next = next;
    }
    // The port is carried in a message to another agent: its number there, and it is no more.
    _export() {
      var move = this._id, ids = null, peer = this._peer, queued = this._queue, early = this._early, next = this._next, i;
      // A pair that does not cross agents yet is opened first (nothing has changed when that throws).
      if (move === 0) ids = native.portOpen(peer !== null && peer._open ? peer._queue.length : 0);
      // The port is gone before anything below writes a message, which may run the page's code (that cannot carry it again).
      this._neutered = true; this._open = false; this._queue = []; this._early = null; this._id = 0; this._peer = null;
      if (ids === null) {
        // The next home receives the messages from the first that did not reach a handler; what waited here is sent again under its numbers.
        native.portMove(move, queued.length !== 0 ? queued[0].seq : next);
        MAP_DELETE(remotePorts, move);
        if (early !== null) early.forEach(function (item) { queued.push(item); });
        for (i = 0; i < queued.length; i++) requeue(move, queued[i]);
      } else {
        if (peer !== null && peer._open) peer._goRemote(ids[0]); else native.portClose(ids[0]);
        move = ids[1];
        // What waited in this port goes on to its new home first.
        for (i = 0; i < queued.length; i++) {
          try { native.portPost(move ^ 1, queued[i].data, queued[i].ports); } catch (e) { /* a message that cannot be sent is lost */ }
        }
      }
      return move;
    }
  }
  native.portHooks({
    kind: function (x) {
      try {
        if (Object.prototype.toString.call(x) !== '[object MessagePort]' || typeof x._export !== 'function') return 0;
        return x._neutered ? 2 : 1;
      } catch (e) { return 0; }
    },
    carry: function (p) { return p._export(); },
    adopt: function (id) {
      var p = new MessagePort(KEY), next;
      p._id = id;
      MAP_SET(remotePorts, id, p);
      next = native.portClaim(id);
      if (!next) { p._open = false; MAP_DELETE(remotePorts, id); } else p._next = next;
      return p;
    },
    // A message of the end under its number: the messages are put in the queue in the order of their numbers, whichever way they came.
    receive: function (id, seq, data, ports, failed) {
      var port = MAP_GET(remotePorts, id), item = { seq: seq, data: data, ports: ports || [], failed: failed === true, own: true };
      if (!port || !port._open || seq < port._next) { dropItem(item); return; }
      if (seq !== port._next) {
        if (port._early === null) port._early = new SAFE_MAP();
        if (MAP_HAS(port._early, seq)) dropItem(item); else MAP_SET(port._early, seq, item);
        return;
      }
      port._queue.push(item);
      port._next++;
      while (port._early !== null && MAP_HAS(port._early, port._next)) {
        port._queue.push(MAP_GET(port._early, port._next));
        MAP_DELETE(port._early, port._next);
        port._next++;
      }
      portFlush(port);
    }
  });
  class MessageChannel {
    constructor() {
      var a = new MessagePort(KEY), b = new MessagePort(KEY);
      a._peer = b; b._peer = a;
      this.port1 = a; this.port2 = b;
    }
  }
  tag(MessagePort, 'MessagePort');
  tag(MessageChannel, 'MessageChannel');
  if (!g.MessageChannel) { def(g, 'MessagePort', MessagePort); def(g, 'MessageChannel', MessageChannel); }
  if (!g.requestIdleCallback) {
    // The arguments are converted as Web IDL converts them (a Function, then an IdleRequestOptions dictionary whose timeout
    // is an unsigned long), so a call with a wrong one throws at once instead of failing later in the timer.
    def(g, 'requestIdleCallback', function requestIdleCallback(f) {
      var failed = "Failed to execute 'requestIdleCallback' on 'Window': ", options = arguments[1];
      if (arguments.length < 1) throw new TypeError(failed + '1 argument required, but only 0 present.');
      if (typeof f !== 'function') throw new TypeError(failed + "parameter 1 is not of type 'Function'.");
      if (options !== undefined && options !== null) {
        if (typeof options !== 'object' && typeof options !== 'function') throw new TypeError(failed + "The provided value is not of type 'IdleRequestOptions'.");
        var timeout = options.timeout;
        if (timeout !== undefined) +timeout;
      }
      var t = native.incumbent();
      return SET_TIMEOUT(function () { native.callAs(t, f, undefined, { didTimeout: false, timeRemaining: function () { return 10; } }); }, 1);
    });
    def(g, 'cancelIdleCallback', function cancelIdleCallback(id) {
      if (arguments.length < 1) throw new TypeError("Failed to execute 'cancelIdleCallback' on 'Window': 1 argument required, but only 0 present.");
      CLEAR_TIMEOUT(id);
    });
  }
