// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- HTMLAnchorElement and HTMLAreaElement: the hyperlink members (href and its parts, which a script reads and writes through the href
  // attribute) and the reflected attributes.
  (function () {
    var PARTS = ['protocol', 'username', 'password', 'host', 'hostname', 'port', 'pathname', 'search', 'hash'];
    function parsedHref(element) {
      var v = element.getAttribute('href');
      if (v === null) return null;
      try { return new URL(v, element.baseURI); } catch (e) { return null; }
    }
    function reflect(P, prop, attr) {
      OBJECT_DEFINE_PROPERTY(P, prop, { __proto__: null,
        get: function () { var v = this.getAttribute(attr); return v === null ? '' : v; },
        set: function (v) { this.setAttribute(attr, String(v)); },
        configurable: true, enumerable: true
      });
    }
    function install(C, extra) {
      var P, name;
      if (typeof C !== 'function') return;
      P = C.prototype;
      OBJECT_DEFINE_PROPERTY(P, 'href', { __proto__: null,
        get: function () {
          var v = this.getAttribute('href'), u;
          if (v === null) return '';
          u = parsedHref(this);
          return u ? u.href : v;
        },
        set: function (v) { this.setAttribute('href', String(v)); },
        configurable: true, enumerable: true
      });
      OBJECT_DEFINE_PROPERTY(P, 'origin', { __proto__: null,
        get: function () { var u = parsedHref(this); return u ? u.origin : ''; },
        configurable: true, enumerable: true
      });
      PARTS.forEach(function (part) {
        OBJECT_DEFINE_PROPERTY(P, part, { __proto__: null,
          get: function () { var u = parsedHref(this); return u ? u[part] : ''; },
          set: function (v) {
            var u = parsedHref(this);
            if (!u) return;
            try { u[part] = String(v); } catch (e) { return; }
            this.setAttribute('href', u.href);
          },
          configurable: true, enumerable: true
        });
      });
      def(P, 'toString', function toString() { return this.href; });
      extra.forEach(function (pair) { reflect(P, pair[0], pair[1]); });
    }
    install(g.HTMLAnchorElement, [['target', 'target'], ['download', 'download'], ['ping', 'ping'], ['rel', 'rel'], ['hreflang', 'hreflang'],
      ['type', 'type'], ['referrerPolicy', 'referrerpolicy'], ['name', 'name']]);
    install(g.HTMLAreaElement, [['alt', 'alt'], ['coords', 'coords'], ['shape', 'shape'], ['target', 'target'], ['download', 'download'], ['ping', 'ping'],
      ['rel', 'rel'], ['referrerPolicy', 'referrerpolicy']]);
    if (g.HTMLAnchorElement) {
      OBJECT_DEFINE_PROPERTY(g.HTMLAnchorElement.prototype, 'text', {
        get: function () { return this.textContent; },
        set: function (v) { this.textContent = String(v); },
        configurable: true, enumerable: true
      });
    }
  })();

  // ---- SVGAnimatedString: SVGElement.className and the href of the SVG elements that refer to a URL, live views of one content attribute
  // (no SVG animation changes an attribute here, so animVal is baseVal).
  if (typeof g.SVGElement === 'function') (function () {
    var XLINK = 'http://www.w3.org/1999/xlink', SVG = 'http://www.w3.org/2000/svg', TOKEN = {};
    var GET_NS = UNCURRY(g.Element.prototype.getAttributeNS), SET_NS = UNCURRY(g.Element.prototype.setAttributeNS);
    var NAMESPACE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'namespaceURI').get);
    var OWNER = new SAFE_WEAK_MAP(), CLASSES = new SAFE_WEAK_MAP(), HREFS = new SAFE_WEAK_MAP();
    function SVGAnimatedString() {
      if (arguments[0] !== TOKEN) throw new TypeError('Illegal constructor');
      WEAK_MAP_SET(OWNER, this, [arguments[1], arguments[2]]);
    }
    function owner(o) {
      var r = typeof o === 'object' && o !== null ? WEAK_MAP_GET(OWNER, o) : undefined;
      if (!r) throw new TypeError('Illegal invocation');
      return r;
    }
    // The href attribute wins over the older xlink:href; a missing attribute reads as the empty string.
    function read(r) {
      var v;
      if (r[1]) {
        v = GET_NS(r[0], null, 'href');
        if (v === null) v = GET_NS(r[0], XLINK, 'href');
      } else {
        v = GET_NS(r[0], null, 'class');
      }
      return v === null ? '' : v;
    }
    OBJECT_DEFINE_PROPERTY(SVGAnimatedString.prototype, 'baseVal', {
      get: function () { return read(owner(this)); },
      // A write goes to xlink:href only when that is the attribute the element has.
      set: function (v) {
        var r = owner(this);
        if (r[1] && GET_NS(r[0], null, 'href') === null && GET_NS(r[0], XLINK, 'href') !== null) SET_NS(r[0], XLINK, 'xlink:href', String(v));
        else SET_NS(r[0], null, r[1] ? 'href' : 'class', String(v));
      },
      configurable: true, enumerable: true
    });
    OBJECT_DEFINE_PROPERTY(SVGAnimatedString.prototype, 'animVal', { get: function () { return read(owner(this)); }, configurable: true, enumerable: true });
    tag(SVGAnimatedString, 'SVGAnimatedString');
    def(g, 'SVGAnimatedString', SVGAnimatedString);
    // One handle per element and attribute, so that el.className === el.className.
    function handle(element, href) {
      var map = href ? HREFS : CLASSES, h;
      if (NAMESPACE(element) !== SVG) throw new TypeError('Illegal invocation');
      h = WEAK_MAP_GET(map, element);
      if (!h) {
        h = new SVGAnimatedString(TOKEN, element, href);
        WEAK_MAP_SET(map, element, h);
      }
      return h;
    }
    OBJECT_DEFINE_PROPERTY(g.SVGElement.prototype, 'className', { get: function () { return handle(this, false); }, configurable: true, enumerable: true });
    [g.SVGAElement, g.SVGUseElement, g.SVGImageElement, g.SVGTextPathElement].forEach(function (C) {
      if (typeof C === 'function')
        OBJECT_DEFINE_PROPERTY(C.prototype, 'href', { get: function () { return handle(this, true); }, configurable: true, enumerable: true });
    });
  })();
