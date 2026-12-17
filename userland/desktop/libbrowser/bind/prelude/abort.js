// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- AbortSignal and AbortController
  function abort(signal, reason) {
    if (signal.aborted) return;
    signal.aborted = true;
    signal.reason = reason === undefined ? new DOMException('signal is aborted without reason', 'AbortError') : reason;
    var ev = new Event('abort');
    if (typeof signal.onabort === 'function') {
      try { signal.onabort.call(signal, ev); } catch (e) { setTimeout(function () { throw e; }, 0); }
    }
    signal.dispatchEvent(ev);
  }
  class AbortSignal extends EventTarget {
    constructor(key) {
      if (key !== KEY) throw new TypeError('Illegal constructor');
      super();
      this.aborted = false;
      this.reason = undefined;
      this.onabort = null;
    }
    throwIfAborted() { if (this.aborted) throw this.reason; }
    static abort(reason) { var s = new AbortSignal(KEY); abort(s, reason); return s; }
    static timeout(ms) {
      var s = new AbortSignal(KEY);
      setTimeout(function () { abort(s, new DOMException('signal timed out', 'TimeoutError')); }, ms);
      return s;
    }
    static any(signals) {
      var s = new AbortSignal(KEY), i, list = Array.from(signals);
      for (i = 0; i < list.length; i++) {
        if (list[i].aborted) { abort(s, list[i].reason); return s; }
      }
      list.forEach(function (x) { x.addEventListener('abort', function () { abort(s, x.reason); }); });
      return s;
    }
  }
  tag(AbortSignal, 'AbortSignal');
  class AbortController {
    constructor() { hidden(this, '_s', new AbortSignal(KEY)); }
    get signal() { return this._s; }
    abort(reason) { abort(this._s, reason); }
  }
  tag(AbortController, 'AbortController');
  def(g, 'AbortSignal', AbortSignal);
  def(g, 'AbortController', AbortController);

