// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // queueMicrotask is the global object's own property (a library that decides how to queue a microtask reads it there),
  // and PromiseRejectionEvent exists (core-js keeps the engine's Promise when it does; its own is the fallback).
  if (typeof g.queueMicrotask === 'function' && !Object.prototype.hasOwnProperty.call(g, 'queueMicrotask')) def(g, 'queueMicrotask', g.queueMicrotask);
  if (!g.PromiseRejectionEvent) {
    class PromiseRejectionEvent extends Event {
      constructor(type, init) {
        super(type, init);
        init = init || {};
        hidden(this, '_promise', init.promise); hidden(this, '_reason', init.reason);
      }
      get promise() { return this._promise; }
      get reason() { return this._reason; }
    }
    tag(PromiseRejectionEvent, 'PromiseRejectionEvent');
    def(g, 'PromiseRejectionEvent', PromiseRejectionEvent);
  }
