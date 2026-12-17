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
