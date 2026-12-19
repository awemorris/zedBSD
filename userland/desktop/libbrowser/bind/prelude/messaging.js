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
        if (typeof port._onmessage === 'function') port._onmessage.call(port, ev);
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
    }
    get onmessage() { return this._onmessage; }
    set onmessage(f) { this._onmessage = typeof f === 'function' ? f : null; this.start(); }
    postMessage(data, transfer) {
      var peer = this._peer, ports = [], i;
      if (!peer || !this._open) return;
      // The transfer list (an array, or the options' transfer) becomes the event's ports.
      if (transfer && !Array.isArray(transfer)) transfer = transfer.transfer;
      if (transfer) for (i = 0; i < transfer.length; i++) if (transfer[i] !== null && typeof transfer[i] === 'object') ports.push(transfer[i]);
      peer._queue.push({ data: data, ports: ports });
      portFlush(peer);
    }
    start() { this._started = true; portFlush(this); }
    close() { this._open = false; }
  }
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
