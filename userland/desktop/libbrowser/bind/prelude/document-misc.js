// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- document.scrollingElement: the root element, or in quirks mode the body, unless it scrolls by itself (then none)
  if (typeof g.Document === 'function' && !('scrollingElement' in g.Document.prototype)) {
    (function () {
      var STYLE = g.getComputedStyle;
      var own = function (value) { return value !== 'visible' && value !== 'clip' && value !== ''; };
      var scrolls = function (element) { var style = STYLE(element); return own(style.overflowX) || own(style.overflowY); };
      OBJECT_DEFINE_PROPERTY(g.Document.prototype, 'scrollingElement', {
        get: function () {
          var root = this.documentElement;
          if (this.compatMode !== 'BackCompat') return root;
          var body = this.body;
          return body === null || body.localName !== 'body' || (scrolls(body) && scrolls(root)) ? null : body;
        }, configurable: true, enumerable: true
      });
    })();
  }
  // ---- Symbol.unscopables of the DOM interfaces: the names a with statement or an event handler attribute does not take from the object
  (function () {
    var u = function (C, names) {
      if (typeof C !== 'function') return;
      var o = Object.create(null);
      for (var i = 0; i < names.length; i++) o[names[i]] = true;
      OBJECT_DEFINE_PROPERTY(C.prototype, Symbol.unscopables, { __proto__: null, value: o, writable: false, enumerable: false, configurable: true });
    };
    u(g.Element, ['after', 'append', 'before', 'prepend', 'remove', 'replaceChildren', 'replaceWith', 'slot']);
    u(g.Document, ['append', 'fullscreen', 'prepend', 'replaceChildren']);
    u(g.DocumentFragment, ['append', 'prepend', 'replaceChildren']);
    u(g.CharacterData, ['after', 'before', 'remove', 'replaceWith']);
    u(g.DocumentType, ['after', 'before', 'remove', 'replaceWith']);
  })();
