// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Prioritized task scheduling: window.scheduler
  // The interfaces are the script group "scheduler"'s (bind/surface-js/scheduler.js); this part gives the group the
  // built-ins it needs, taken before a page can change them.  window.scheduler itself is put on the global by
  // bind/scheduler.c.
  var SCHEDULER_PROMISE = g.Promise;
  var SCHEDULER_THEN = UNCURRY(SCHEDULER_PROMISE.prototype.then);
  var SCHEDULER_LISTEN = UNCURRY(EventTarget.prototype.addEventListener);
  var SCHEDULER_UNLISTEN = UNCURRY(EventTarget.prototype.removeEventListener);
  native.schedulerSupport({
    __proto__: null,
    Promise: SCHEDULER_PROMISE,
    then: function (promise, fulfilled, rejected) { return SCHEDULER_THEN(promise, fulfilled, rejected); },
    isSignal: IS_SIGNAL,
    aborted: SIGNAL_ABORTED,
    reason: SIGNAL_REASON,
    addAbort: function (signal, listener) { SCHEDULER_LISTEN(signal, 'abort', listener); },
    removeAbort: function (signal, listener) { SCHEDULER_UNLISTEN(signal, 'abort', listener); },
    incumbent: native.incumbent,
    callAs: native.callAs,
    later: function (f, ms) { SET_PAGE_TIMEOUT(f, ms); },
    // Chromium's words for a task posted to a window whose frame was removed (the group may not name the window).
    detached: 'Current window is detached'
  });
