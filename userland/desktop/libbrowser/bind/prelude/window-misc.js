// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Small objects scripts probe for
  if (!('isSecureContext' in g)) def(g, 'isSecureContext', location.protocol === 'https:');
  if (!g.open) def(g, 'open', function open() { return null; });
  if (!g.close) def(g, 'close', function close() {});
  if (!g.focus) { def(g, 'focus', function focus() {}); def(g, 'blur', function blur() {}); }
  // Node.baseURI: the document's first <base href> resolved against its URL, or the URL.
  if (g.Node && !('baseURI' in g.Node.prototype)) {
    Object.defineProperty(g.Node.prototype, 'baseURI', {
      get: function () {
        var d = this.ownerDocument || this, url = d.URL || location.href;
        var base = d.querySelector ? d.querySelector('base[href]') : null;
        try { return base ? new URL(base.getAttribute('href'), url).href : url; } catch (e) { return url; }
      },
      configurable: true, enumerable: true
    });
  }
