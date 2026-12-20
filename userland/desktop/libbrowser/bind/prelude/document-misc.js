// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- document.scrollingElement: the root element (this engine has no quirks-mode body scrolling)
  if (typeof g.Document === 'function' && !('scrollingElement' in g.Document.prototype)) {
    Object.defineProperty(g.Document.prototype, 'scrollingElement', {
      get: function () { return this.documentElement; }, configurable: true, enumerable: true
    });
  }
  // ---- document.getElementsByName: the elements whose name attribute is the value, in tree order (a NodeList that is not live)
  if (typeof g.Document === 'function' && !g.Document.prototype.getElementsByName) {
    def(g.Document.prototype, 'getElementsByName', function getElementsByName(name) {
      var quoted = String(name).replace(/[\\"]/g, '\\$&').replace(/\n/g, '\\a ').replace(/\0/g, '�');
      return this.querySelectorAll('[name="' + quoted + '"]');
    });
  }
  // ---- Symbol.unscopables of the DOM interfaces: the names a with statement or an event handler attribute does not take from the object
  (function () {
    var u = function (C, names) {
      if (typeof C !== 'function') return;
      var o = Object.create(null);
      for (var i = 0; i < names.length; i++) o[names[i]] = true;
      Object.defineProperty(C.prototype, Symbol.unscopables, { value: o, writable: false, enumerable: false, configurable: true });
    };
    u(g.Element, ['after', 'append', 'before', 'prepend', 'remove', 'replaceChildren', 'replaceWith', 'slot']);
    u(g.Document, ['append', 'fullscreen', 'prepend', 'replaceChildren']);
    u(g.DocumentFragment, ['append', 'prepend', 'replaceChildren']);
    u(g.CharacterData, ['after', 'before', 'remove', 'replaceWith']);
    u(g.DocumentType, ['after', 'before', 'remove', 'replaceWith']);
  })();
