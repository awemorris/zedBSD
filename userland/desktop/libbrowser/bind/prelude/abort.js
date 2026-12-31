// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- AbortSignal and AbortController
  // A signal's state (whether it is aborted, its reason, the listeners added with it, the signals that follow it) is kept natively
  // (bind/abort.c), so a signal of another window works here and a page cannot forge one.
  var SIGNAL_INIT = native.signalInit, SIGNAL_ABORTED = native.signalAborted, SIGNAL_REASON = native.signalReason, IS_SIGNAL = native.isSignal,
      SIGNAL_ABORT = native.signalAbort, SIGNAL_DETACH = native.signalDetach, SIGNAL_FOLLOW = native.signalFollow, SIGNAL_FIRE = native.fire;
  native.shared.isSignal = IS_SIGNAL;
  // Aborts a signal and the signals that follow it: all are marked aborted first; then, for each in turn, the listeners added with it
  // are taken away before its abort event is fired.
  function abort(signal, reason) {
    var list, i;
    if (SIGNAL_ABORTED(signal)) return;
    list = SIGNAL_ABORT(signal, reason === undefined ? new SAFE_DOM_EXCEPTION('signal is aborted without reason', 'AbortError') : reason);
    if (list === null) return;
    for (i = 0; i < list.length; i++) {
      SIGNAL_DETACH(list[i]);
      SIGNAL_FIRE(list[i], new SAFE_EVENT('abort'), 'abort');
    }
  }
  class AbortSignal extends EventTarget {
    constructor(key = undefined) {
      if (key !== KEY) throw new TypeError('Illegal constructor');
      super();
      SIGNAL_INIT(this);
    }
    get aborted() { return SIGNAL_ABORTED(this); }
    get reason() { return SIGNAL_REASON(this); }
    throwIfAborted() { if (SIGNAL_ABORTED(this)) throw SIGNAL_REASON(this); }
    static abort(reason = undefined) { var s = new AbortSignal(KEY); abort(s, reason); return s; }
    static timeout(ms) {
      var s = new AbortSignal(KEY);
      SET_PAGE_TIMEOUT(function () { abort(s, new DOMException('signal timed out', 'TimeoutError')); }, ms);
      return s;
    }
    static any(signals) {
      var s = new AbortSignal(KEY), i, list = Array.from(signals);
      // Every member is checked before any is looked at.
      for (i = 0; i < list.length; i++) {
        if (!IS_SIGNAL(list[i])) throw new SAFE_TYPE_ERROR("Failed to execute 'any' on 'AbortSignal': Failed to convert value to 'AbortSignal'.");
      }
      for (i = 0; i < list.length; i++) {
        if (SIGNAL_ABORTED(list[i])) { abort(s, SIGNAL_REASON(list[i])); return s; }
      }
      for (i = 0; i < list.length; i++) SIGNAL_FOLLOW(s, list[i]);
      return s;
    }
  }
  tag(AbortSignal, 'AbortSignal');
  ownHandler(AbortSignal.prototype, 'abort');
  // The state of a controller (an AbortController or a TaskController) is { signal }.
  var CONTROLLER_SLOT = PRIVATE_SLOT('AbortController');
  function controllerOf(self) {
    var controller = CONTROLLER_SLOT.get(self);
    if (controller === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return controller;
  }
  class AbortController {
    constructor() { BRAND_PLATFORM(this, 'AbortController'); CONTROLLER_SLOT.put(this, { __proto__: null, signal: new AbortSignal(KEY) }); }
    get signal() { return controllerOf(this).signal; }
    abort(reason = undefined) { abort(controllerOf(this).signal, reason); }
  }
  tag(AbortController, 'AbortController');
  def(g, 'AbortSignal', AbortSignal);
  def(g, 'AbortController', AbortController);

