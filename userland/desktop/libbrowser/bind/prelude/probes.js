// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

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
