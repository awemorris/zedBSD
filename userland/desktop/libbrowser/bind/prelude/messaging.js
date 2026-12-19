// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- matchMedia, MessageChannel
  if (!g.matchMedia) {
    def(g, 'matchMedia', function matchMedia(q) {
      q = String(q);
      var m = {
        media: q, matches: false, onchange: null,
        addListener: function () {}, removeListener: function () {},
        addEventListener: function () {}, removeEventListener: function () {}, dispatchEvent: function () { return false; }
      };
      if (/^\(\s*prefers-color-scheme\s*:\s*light\s*\)$/.test(q)) m.matches = native.colorScheme() === 'light';
      if (/^\(\s*prefers-color-scheme\s*:\s*dark\s*\)$/.test(q)) m.matches = native.colorScheme() === 'dark';
      if (/^\(\s*(any-)?hover\s*:\s*hover\s*\)$/.test(q)) m.matches = true;
      if (/^\(\s*(any-)?pointer\s*:\s*fine\s*\)$/.test(q)) m.matches = true;
      return m;
    });
  }
  // The ports of this heap that stand for an end of a pair that crosses agents (the number of the end -> the port).
  var remotePorts = new Map();
  // A port's messages wait in its queue until the port is started (start(), or an onmessage handler set), then
  // each is a task of its own.
  function portFlush(port) {
    if (port._pending || !port._started || port._queue.length === 0) return;
    port._pending = true;
    setTimeout(function () {
      var item, ev;
      port._pending = false;
      while (port._open && port._queue.length !== 0) {
        item = port._queue.shift();
        ev = new MessageEvent('message', { data: item.data, ports: item.ports });
        port.dispatchEvent(ev);
      }
    }, 0);
  }
  class MessagePort extends EventTarget {
    constructor(key) {
      if (key !== KEY) throw new TypeError('Illegal constructor');
      super();
      hidden(this, '_peer', null); hidden(this, '_open', true); hidden(this, '_onmessage', null);
      hidden(this, '_started', false); hidden(this, '_pending', false); hidden(this, '_queue', []);
      // The number of the end this port is, once it crosses agents (0: its pair is in this heap); whether it was transferred.
      hidden(this, '_id', 0); hidden(this, '_neutered', false);
      hidden(this, '_handler', null); hidden(this, '_onmessageerror', null);
    }
    get onmessage() { return this._onmessage; }
    set onmessage(f) {
      var self = this;
      this._onmessage = typeof f === 'function' ? f : null;
      // The handler is a listener of the message event, put in the order of the listeners when it is first set.
      if (this._onmessage !== null && this._handler === null) {
        hidden(this, '_handler', function (e) { var h = self._onmessage; if (typeof h === 'function') h.call(self, e); });
        this.addEventListener('message', this._handler);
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
    close() {
      if (this._neutered) return;
      this._open = false;
      if (this._id !== 0) { native.portClose(this._id); remotePorts.delete(this._id); }
    }
    // The port's other end went to another agent: this port is the end the embedder keeps under that number, at home here.
    _goRemote(id) {
      this._id = id; this._peer = null;
      remotePorts.set(id, this);
      native.portClaim(id);
    }
    // The port is carried in a message to another agent: its number there, and it is no more.
    _export() {
      var move, ids, peer, queued, i;
      if (this._id !== 0) {
        move = this._id;
        native.portMove(move);
        remotePorts.delete(move);
      } else {
        ids = native.portOpen();
        peer = this._peer;
        if (peer !== null && peer._open) peer._goRemote(ids[0]); else native.portClose(ids[0]);
        move = ids[1];
      }
      // What waited in this port goes on to its new home first.
      queued = this._queue;
      for (i = 0; i < queued.length; i++) {
        try { native.portPost(move ^ 1, queued[i].data, queued[i].ports); } catch (e) { /* a message that cannot be sent is lost */ }
      }
      this._neutered = true; this._open = false; this._queue = []; this._id = 0; this._peer = null;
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
      var p = new MessagePort(KEY);
      p._id = id;
      remotePorts.set(id, p);
      if (!native.portClaim(id)) { p._open = false; remotePorts.delete(id); }
      return p;
    },
    receive: function (id, data, ports) {
      var port = remotePorts.get(id), i;
      if (!port || !port._open) { for (i = 0; i < ports.length; i++) ports[i].close(); return; }
      port._queue.push({ data: data, ports: ports });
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
    def(g, 'requestIdleCallback', function requestIdleCallback(f) {
      return setTimeout(function () { f({ didTimeout: false, timeRemaining: function () { return 10; } }); }, 1);
    });
    def(g, 'cancelIdleCallback', function cancelIdleCallback(id) { clearTimeout(id); });
  }
