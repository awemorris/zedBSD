// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // Event interfaces a page constructs for events of its own; the pointer's is native, and an interface whose events the engine never fires (touch, input) is left out, since a page that finds it waits for those events alone.
  [['ErrorEvent', 'error'], ['ProgressEvent', 'progress'], ['HashChangeEvent', 'hashchange'], ['PopStateEvent', 'popstate'],
    ['StorageEvent', 'storage']].forEach(function (p) {
    if (g[p[0]]) { EVENT_INTERFACES[p[0]] = g[p[0]]; return; }
    var C = class extends Event {
      constructor(type, init) {
        super(type, init);
        if (init) Object.keys(init).forEach(function (k) { if (!(k in this)) hidden(this, k, init[k]); }, this);
      }
    };
    Object.defineProperty(C, 'name', { value: p[0] });
    tag(C, p[0]);
    def(g, p[0], C);
    EVENT_INTERFACES[p[0]] = C;
  });
