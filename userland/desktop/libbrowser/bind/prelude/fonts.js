// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- document.fonts: load() and check() (the faces the page names are loaded or not by its stylesheets alone)
  (function () {
    var desc = typeof g.Document === 'function' ? Object.getOwnPropertyDescriptor(g.Document.prototype, 'fonts') : null;
    if (!desc || !desc.get) return;
    Object.defineProperty(g.Document.prototype, 'fonts', {
      get: function () {
        var set = REFLECT_APPLY(desc.get, this, []);
        if (set && typeof set.load !== 'function') {
          def(set, 'load', function load() { return PROMISE_RESOLVE([]); });
          def(set, 'check', function check() { return true; });
          hidden(set, 'status', 'loaded');
        }
        return set;
      },
      configurable: true, enumerable: true
    });
  })();
