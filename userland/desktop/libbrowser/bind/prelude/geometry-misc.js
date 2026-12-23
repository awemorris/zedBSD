// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  if (!g.DOMPointReadOnly) (function () {
    // The built-ins the geometry types work with, taken before any script of the page runs.
    var MIN = Math.min, MAX = Math.max, IS_FINITE = Number.isFinite, DOM_RECT = g.DOMRect;
    function isObject(v) { return v !== null && (typeof v === 'object' || typeof v === 'function'); }
    // A dictionary argument: nothing for undefined and null, or an object.
    function dictionary(value, context, type) {
      if (value === undefined || value === null) return {};
      if (!isObject(value)) throw contextTypeError(context, "The provided value is not of type '" + type + "'.");
      return value;
    }
    // An unrestricted double argument or member, fallback when it is left out.
    function number(v, fallback) { return v === undefined ? fallback : +v; }
    // The NaN-safe minimum and maximum of the Geometry Interfaces.
    function least(a, b) { return a !== a || b !== b ? 0 / 0 : MIN(a, b); }
    function greatest(a, b) { return a !== a || b !== b ? 0 / 0 : MAX(a, b); }

    class DOMPointReadOnly {
      constructor(x = undefined, y = undefined, z = undefined, w = undefined) {
        hidden(this, '_x', number(x, 0)); hidden(this, '_y', number(y, 0));
        hidden(this, '_z', number(z, 0)); hidden(this, '_w', number(w, 1));
      }
      get x() { return this._x; }
      get y() { return this._y; }
      get z() { return this._z; }
      get w() { return this._w; }
      static fromPoint(other = undefined) { return pointFrom(DOMPointReadOnly, other); }
      toJSON() { return { x: this.x, y: this.y, z: this.z, w: this.w }; }
    }
    class DOMPoint extends DOMPointReadOnly {
      get x() { return this._x; } set x(v) { this._x = +v; }
      get y() { return this._y; } set y(v) { this._y = +v; }
      get z() { return this._z; } set z(v) { this._z = +v; }
      get w() { return this._w; } set w(v) { this._w = +v; }
      static fromPoint(other = undefined) { return pointFrom(DOMPoint, other); }
    }
    // A DOMPointInit (its members read in the order WebIDL reads them: w, x, y, z) as a point of the class C.
    function pointFrom(C, other) {
      var init = dictionary(other, "Failed to execute 'fromPoint': ", 'DOMPointInit'), w, x, y, z;
      w = number(init.w, 1); x = number(init.x, 0); y = number(init.y, 0); z = number(init.z, 0);
      return new C(x, y, z, w);
    }
    tag(DOMPointReadOnly, 'DOMPointReadOnly');
    tag(DOMPoint, 'DOMPoint');
    def(g, 'DOMPointReadOnly', DOMPointReadOnly);
    def(g, 'DOMPoint', DOMPoint);

    // DOMQuad: the four points are DOMPoints of its own, which the getters give again and again.
    function quadOf(value) {
      var state = WEAK_MAP_GET(REGISTRY, value);
      if (state === undefined || !OBJECT_HAS_OWN(state, 'quad')) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return state.quad;
    }
    function quadMake(q, p1, p2, p3, p4) { WEAK_MAP_SET(REGISTRY, q, { __proto__: null, quad: { p1: p1, p2: p2, p3: p3, p4: p4 } }); return q; }
    class DOMQuad {
      constructor(p1 = undefined, p2 = undefined, p3 = undefined, p4 = undefined) {
        quadMake(this, pointFrom(DOMPoint, p1), pointFrom(DOMPoint, p2), pointFrom(DOMPoint, p3), pointFrom(DOMPoint, p4));
      }
      get p1() { return quadOf(this).p1; }
      get p2() { return quadOf(this).p2; }
      get p3() { return quadOf(this).p3; }
      get p4() { return quadOf(this).p4; }
      getBounds() {
        var q = quadOf(this);
        var left = least(least(q.p1.x, q.p2.x), least(q.p3.x, q.p4.x)), top = least(least(q.p1.y, q.p2.y), least(q.p3.y, q.p4.y));
        var right = greatest(greatest(q.p1.x, q.p2.x), greatest(q.p3.x, q.p4.x)), bottom = greatest(greatest(q.p1.y, q.p2.y), greatest(q.p3.y, q.p4.y));
        return new DOM_RECT(left, top, right - left, bottom - top);
      }
      toJSON() { var q = quadOf(this); return { p1: q.p1, p2: q.p2, p3: q.p3, p4: q.p4 }; }
      static fromRect(other = undefined) {
        var init = dictionary(other, "Failed to execute 'fromRect' on 'DOMQuad': ", 'DOMRectInit'), height, width, x, y;
        height = number(init.height, 0); width = number(init.width, 0); x = number(init.x, 0); y = number(init.y, 0);
        return new DOMQuad({ x: x, y: y }, { x: x + width, y: y }, { x: x + width, y: y + height }, { x: x, y: y + height });
      }
      static fromQuad(other = undefined) {
        var init = dictionary(other, "Failed to execute 'fromQuad' on 'DOMQuad': ", 'DOMQuadInit');
        return new DOMQuad(init.p1, init.p2, init.p3, init.p4);
      }
    }
    tag(DOMQuad, 'DOMQuad');
    def(g, 'DOMQuad', DOMQuad);

    // DOMError (of retired APIs, which pages still test for) and QuotaExceededError, the DOMException a full quota gives.
    class DOMError {
      constructor(name, message = '') {
        if (arguments.length === 0) throw contextTypeError("Failed to construct 'DOMError': ", '1 argument required, but only 0 present.');
        if (typeof name === 'symbol' || typeof message === 'symbol') throw new SAFE_TYPE_ERROR('Cannot convert a Symbol value to a string');
        hidden(this, '_name', SAFE_STRING(name)); hidden(this, '_message', SAFE_STRING(message));
      }
      get name() { return this._name; }
      get message() { return this._message; }
    }
    tag(DOMError, 'DOMError');
    def(g, 'DOMError', DOMError);
    function quotaOf(value) {
      var state = WEAK_MAP_GET(REGISTRY, value);
      if (state === undefined || !OBJECT_HAS_OWN(state, 'quota')) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return state;
    }
    // A double member of QuotaExceededErrorOptions, which may not be NaN or an infinity; null when it is left out.
    function quotaNumber(value) {
      if (value === undefined) return null;
      var n = +value;
      if (!IS_FINITE(n)) throw new SAFE_TYPE_ERROR("Failed to construct 'QuotaExceededError': The provided double value is non-finite.");
      return n;
    }
    class QuotaExceededError extends SAFE_DOM_EXCEPTION {
      constructor(message = '', options = undefined) {
        super(message, 'QuotaExceededError');
        var init = dictionary(options, "Failed to construct 'QuotaExceededError': ", 'QuotaExceededErrorOptions');
        var quota = quotaNumber(init.quota), requested = quotaNumber(init.requested), why = null;
        if (quota !== null && quota < 0) why = 'The quota must not be negative.';
        else if (requested !== null && requested < 0) why = 'The requested value must not be negative.';
        else if (quota !== null && requested !== null && requested < quota) why = 'The requested value must not be less than the quota.';
        if (why !== null) throw new RangeError("Failed to construct 'QuotaExceededError': " + why);
        WEAK_MAP_SET(REGISTRY, this, { __proto__: null, quota: quota, requested: requested });
      }
      get quota() { return quotaOf(this).quota; }
      get requested() { return quotaOf(this).requested; }
    }
    tag(QuotaExceededError, 'QuotaExceededError');
    def(g, 'QuotaExceededError', QuotaExceededError);
  })();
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
