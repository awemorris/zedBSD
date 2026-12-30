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
  // ---- document.body's setter: a body or a frameset takes the place of the document's, or is added to a root without one
  if (typeof g.Document === 'function' && typeof g.HTMLElement === 'function') {
    (function () {
      var PROTO = g.Document.prototype, FAIL = "Failed to set the 'body' property on 'Document': ";
      var READ = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(PROTO, 'body');
      var ROOT = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(PROTO, 'documentElement').get);
      var TAG = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'tagName').get);
      var ADD = UNCURRY(g.Node.prototype.appendChild), REPLACE = UNCURRY(g.Node.prototype.replaceChild);
      var NAME = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'localName').get);
      var SPACE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'namespaceURI').get);
      // Whether a value is an HTML element, of any window.
      var isHtml = function (value) { try { return SPACE(value) === 'http://www.w3.org/1999/xhtml'; } catch (e) { return false; } };
      var refuse = function (why) { throw new SAFE_DOM_EXCEPTION(FAIL + why, 'HierarchyRequestError'); };
      var holder = {
        set body(value) {
          var old = REFLECT_APPLY(READ.get, this, []), root, name;
          if (value === null || value === undefined) refuse('The 1st argument provided is either null, or an invalid HTMLElement object.');
          if (!isHtml(value)) throw new SAFE_TYPE_ERROR(FAIL + "Failed to convert value to 'HTMLElement'.");
          name = NAME(value);
          if (name !== 'body' && name !== 'frameset') refuse("The new body element is of type '" + TAG(value) + "'. It must be either a 'BODY' or 'FRAMESET' element.");
          if (value === old) return;
          root = ROOT(this);
          if (root === null) refuse('No document element exists.');
          if (old !== null) REPLACE(root, value, old); else ADD(root, value);
        }
      };
      OBJECT_DEFINE_PROPERTY(PROTO, 'body', {
        __proto__: null, get: READ.get, set: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(holder, 'body').set, enumerable: true, configurable: true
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
