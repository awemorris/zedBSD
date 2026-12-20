// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Element.setHTMLUnsafe(), ShadowRoot.setHTMLUnsafe() and Document.parseHTMLUnsafe() (the fragment parser without a sanitizer)
  (function () {
    function setUnsafe(html) {
      if (arguments.length < 1) throw new TypeError("Failed to execute 'setHTMLUnsafe': 1 argument required, but only 0 present.");
      this.innerHTML = html === null ? '' : String(html);
    }
    if (typeof g.Element === 'function' && !g.Element.prototype.setHTMLUnsafe) def(g.Element.prototype, 'setHTMLUnsafe', function setHTMLUnsafe(html) { return setUnsafe.apply(this, arguments); });
    if (typeof g.ShadowRoot === 'function' && !g.ShadowRoot.prototype.setHTMLUnsafe) def(g.ShadowRoot.prototype, 'setHTMLUnsafe', function setHTMLUnsafe(html) { return setUnsafe.apply(this, arguments); });
    if (typeof g.Document === 'function' && typeof native.parseDocument === 'function' && !g.Document.parseHTMLUnsafe) {
      def(g.Document, 'parseHTMLUnsafe', function parseHTMLUnsafe(html) {
        if (arguments.length < 1) throw new TypeError("Failed to execute 'parseHTMLUnsafe' on 'Document': 1 argument required, but only 0 present.");
        return native.parseDocument(String(html), 'text/html', true);
      });
    }
    })();
