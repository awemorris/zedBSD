// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Event Timing: the interface and the entry types (no entry is produced; the engine measures no event latency).
  (function () {
    var Native = g.PerformanceObserver, Entry = g.PerformanceEntry, KEY2 = {};
    if (typeof Native !== 'function' || g.PerformanceEventTiming) return;
    class PerformanceEventTiming {
      constructor(key = undefined) { if (key !== KEY2) throw new TypeError('Illegal constructor'); }
      get entryType() { return 'event'; }
      get processingStart() { return this.startTime; }
      get processingEnd() { return this.startTime; }
      get cancelable() { return false; }
      get target() { return null; }
      get interactionId() { return 0; }
    }
    if (Entry) Object.setPrototypeOf(PerformanceEventTiming.prototype, Entry.prototype);
    tag(PerformanceEventTiming, 'PerformanceEventTiming');
    def(g, 'PerformanceEventTiming', PerformanceEventTiming);
    var Wrapped = g.PerformanceObserver, previous = Object.getOwnPropertyDescriptor(Wrapped, 'supportedEntryTypes');
    // The same frozen array at every read.
    var supported = Object.freeze(REFLECT_APPLY(previous.get, Wrapped, []).concat(['event', 'first-input']).sort());
    OBJECT_DEFINE_PROPERTY(Wrapped, 'supportedEntryTypes', {
      get: function () { return supported; },
      configurable: true, enumerable: true
    });
  })();
