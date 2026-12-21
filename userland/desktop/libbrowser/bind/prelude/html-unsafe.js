// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Document.parseHTMLUnsafe() (the fragment parser without a sanitizer)
  (function () {
    if (typeof g.Document === 'function' && typeof native.parseDocument === 'function' && !g.Document.parseHTMLUnsafe) {
      def(g.Document, 'parseHTMLUnsafe', function parseHTMLUnsafe(html) {
        if (arguments.length < 1) throw new TypeError("Failed to execute 'parseHTMLUnsafe' on 'Document': 1 argument required, but only 0 present.");
        return native.parseDocument(String(html), 'text/html', true);
      });
    }
    })();
