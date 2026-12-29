// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Web Locks: navigator.locks
  // The interfaces LockManager and Lock are the script group "locks"'s (bind/surface-js/locks.js); this part gives the
  // group the built-ins it needs, taken before a page can change them, and navigator.locks, which is undefined where
  // the program has no registry of locks (native.locksAvailable(); an insecure context has it removed).
  if (g.Navigator && g.navigator) {
    var LOCKS_PROMISE = g.Promise;
    var LOCKS_THEN = UNCURRY(LOCKS_PROMISE.prototype.then);
    var LOCKS_LISTEN = UNCURRY(EventTarget.prototype.addEventListener);
    var LOCKS_UNLISTEN = UNCURRY(EventTarget.prototype.removeEventListener);
    native.locksSupport({
      __proto__: null,
      Promise: LOCKS_PROMISE,
      then: function (promise, fulfilled, rejected) { return LOCKS_THEN(promise, fulfilled, rejected); },
      isSignal: IS_SIGNAL,
      aborted: SIGNAL_ABORTED,
      reason: SIGNAL_REASON,
      addAbort: function (signal, listener) { LOCKS_LISTEN(signal, 'abort', listener); },
      removeAbort: function (signal, listener) { LOCKS_UNLISTEN(signal, 'abort', listener); },
      incumbent: native.incumbent,
      callAs: native.callAs
    });
    OBJECT_DEFINE_PROPERTY(g.Navigator.prototype, 'locks', {
      get: Object.getOwnPropertyDescriptor({ get locks() {
        NAVIGATOR_CHECK(this);
        return native.locksAvailable() ? native.locksManager() : undefined;
      } }, 'locks').get,
      enumerable: true, configurable: true
    });
  }
