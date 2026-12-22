// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- document.scrollingElement: the root element (this engine has no quirks-mode body scrolling)
  if (typeof g.Document === 'function' && !('scrollingElement' in g.Document.prototype)) {
    OBJECT_DEFINE_PROPERTY(g.Document.prototype, 'scrollingElement', {
      get: function () { return this.documentElement; }, configurable: true, enumerable: true
    });
  }
  // ---- document.designMode: 'on' or 'off' (an assignment of another value does nothing)
  if (typeof g.Document === 'function' && !('designMode' in g.Document.prototype)) (function () {
    var designModes = new SAFE_WEAK_MAP();
    OBJECT_DEFINE_PROPERTY(g.Document.prototype, 'designMode', { __proto__: null, enumerable: true, configurable: true,
      get: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get designMode() { return WEAK_MAP_GET(designModes, this) === true ? 'on' : 'off'; } }, 'designMode').get,
      set: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ set designMode(v) {
        var mode = String(v).toLowerCase();
        if (mode === 'on') WEAK_MAP_SET(designModes, this, true);
        else if (mode === 'off') WEAK_MAP_DELETE(designModes, this);
      } }, 'designMode').set });
  })();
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
