// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Document.parseHTMLUnsafe() (the fragment parser without a sanitizer)
  (function () {
    if (typeof g.Document === 'function' && typeof native.parseDocument === 'function' && !g.Document.parseHTMLUnsafe) {
      def(g.Document, 'parseHTMLUnsafe', function parseHTMLUnsafe(html) {
        if (arguments.length < 1) throw new TypeError("Failed to execute 'parseHTMLUnsafe' on 'Document': 1 argument required, but only 0 present.");
        return native.parseDocument(native.trustedString(html, String(html), 'Document parseHTMLUnsafe'), 'text/html', true);
      });
    }
    })();

  // ---- getHTML() of Element and ShadowRoot: their children's markup, with the shadow trees asked for as declarative shadow roots
  (function () {
    if (typeof native.getHTML !== 'function') return;
    function serialize(node, name, options) {
      var list = [node, false], given, root;
      if (options !== undefined && options !== null) {
        if (typeof options !== 'object' && typeof options !== 'function') throw new TypeError("Failed to execute 'getHTML' on '" + name + "': The provided value is not of type 'GetHTMLOptions'.");
        list[1] = !!options.serializableShadowRoots;
        given = options.shadowRoots;
        if (given !== undefined) {
          if (given === null || (typeof given !== 'object' && typeof given !== 'function')) throw new TypeError("Failed to execute 'getHTML' on '" + name + "': Failed to read the 'shadowRoots' property from 'GetHTMLOptions': The provided value cannot be converted to a sequence.");
          for (root of given) list[list.length] = root;
        }
      }
      return REFLECT_APPLY(native.getHTML, undefined, list);
    }
    if (typeof g.Element === 'function') def(g.Element.prototype, 'getHTML', function getHTML() { return serialize(this, 'Element', arguments[0]); });
    if (typeof g.ShadowRoot === 'function') def(g.ShadowRoot.prototype, 'getHTML', function getHTML() { return serialize(this, 'ShadowRoot', arguments[0]); });
  })();
