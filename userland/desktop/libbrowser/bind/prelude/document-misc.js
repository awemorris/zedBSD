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
  // ---- document.open(url, name, features): window.open's steps, for a document that is shown (the shorter calls open a stream)
  if (typeof g.Document === 'function' && typeof g.open === 'function') (function () {
    var STREAM = g.Document.prototype.open, OPEN = g.open, VIEW = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Document.prototype, 'defaultView').get;
    def(g.Document.prototype, 'open', { open() {
      var view;
      if (arguments.length < 3) return REFLECT_APPLY(STREAM, this, arguments);
      view = REFLECT_APPLY(VIEW, this, []);
      if (view === null)
        throw new SAFE_DOM_EXCEPTION("Failed to execute 'open' on 'Document': The document has no window associated.", 'InvalidAccessError');
      return REFLECT_APPLY(view === g ? OPEN : view.open, view, [arguments[0], arguments[1], arguments[2]]);
    } }.open);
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
  // ---- document.fragmentDirective: the member-less FragmentDirective, one per document (Scroll To Text Fragment)
  if (typeof g.Document === 'function' && !('fragmentDirective' in g.Document.prototype)) {
    (function () {
      var PROTO = g.Document.prototype, URL_OF = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(PROTO, 'URL').get), made = new SAFE_WEAK_MAP();
      class FragmentDirective {
        constructor(key = undefined) {
          if (key !== KEY) throw illegalConstructor('FragmentDirective', new.target);
          BRAND_PLATFORM(this, 'FragmentDirective');
        }
      }
      tag(FragmentDirective, 'FragmentDirective');
      def(g, 'FragmentDirective', FragmentDirective);
      var holder = {
        get fragmentDirective() {
          var one;
          // Reading the URL throws what a getter throws on an object that is no document.
          URL_OF(this);
          one = WEAK_MAP_GET(made, this);
          if (one === undefined) {
            one = new FragmentDirective(KEY);
            WEAK_MAP_SET(made, this, one);
          }
          return one;
        }
      };
      OBJECT_DEFINE_PROPERTY(PROTO, 'fragmentDirective', {
        __proto__: null, get: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(holder, 'fragmentDirective').get, enumerable: true, configurable: true
      });
    })();
  }
