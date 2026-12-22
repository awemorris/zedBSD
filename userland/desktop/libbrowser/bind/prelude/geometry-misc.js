// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  if (!g.DOMPointReadOnly) {
    class DOMPointReadOnly {
      constructor(x = undefined, y, z, w) {
        hidden(this, '_x', Number(x) || 0); hidden(this, '_y', Number(y) || 0);
        hidden(this, '_z', Number(z) || 0); hidden(this, '_w', w === undefined ? 1 : Number(w) || 0);
      }
      get x() { return this._x; }
      get y() { return this._y; }
      get z() { return this._z; }
      get w() { return this._w; }
      static fromPoint(p = undefined) { p = p || {}; return new this(p.x, p.y, p.z, p.w); }
      toJSON() { return { x: this.x, y: this.y, z: this.z, w: this.w }; }
    }
    class DOMPoint extends DOMPointReadOnly {
      get x() { return this._x; } set x(v) { this._x = Number(v) || 0; }
      get y() { return this._y; } set y(v) { this._y = Number(v) || 0; }
      get z() { return this._z; } set z(v) { this._z = Number(v) || 0; }
      get w() { return this._w; } set w(v) { this._w = Number(v) || 0; }
    }
    tag(DOMPointReadOnly, 'DOMPointReadOnly');
    tag(DOMPoint, 'DOMPoint');
    def(g, 'DOMPointReadOnly', DOMPointReadOnly);
    def(g, 'DOMPoint', DOMPoint);
  }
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
