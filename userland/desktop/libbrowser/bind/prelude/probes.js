// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  if (!g.getSelection) {
    def(g, 'getSelection', function getSelection() {
      return { rangeCount: 0, isCollapsed: true, type: 'None', anchorNode: null, focusNode: null,
        toString: function () { return ''; }, removeAllRanges: function () {}, addRange: function () {}, getRangeAt: function () { return null; } };
    });
  }
  if (!g.PerformanceObserver) {
    class PerformanceObserver {
      constructor(f) { hidden(this, '_f', f); }
      observe() {}
      disconnect() {}
      takeRecords() { return []; }
    }
    PerformanceObserver.supportedEntryTypes = [];
    def(g, 'PerformanceObserver', PerformanceObserver);
  }
