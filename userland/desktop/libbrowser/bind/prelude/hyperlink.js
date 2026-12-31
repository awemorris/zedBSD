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

  // ---- SVGAnimatedString: SVGElement.className, the target of an SVG link and the href of the SVG elements that refer to another, live
  // views of one content attribute (no SVG animation changes an attribute here, so animVal is baseVal).  The other string attributes of
  // SVG links and images are here too.
  if (typeof g.SVGElement === 'function') (function () {
    var XLINK = 'http://www.w3.org/1999/xlink', SVG = 'http://www.w3.org/2000/svg', TOKEN = {};
    var GET_NS = UNCURRY(g.Element.prototype.getAttributeNS), SET_NS = UNCURRY(g.Element.prototype.setAttributeNS);
    var NAMESPACE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'namespaceURI').get);
    var LOCAL_NAME = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'localName').get);
    var REMOVE = UNCURRY(g.Element.prototype.removeAttribute);
    var STR_LOWER = UNCURRY(String.prototype.toLowerCase);
    var OWNER = new SAFE_WEAK_MAP();
    // The handles given out, one map for each kind of string.
    var HANDLES = { __proto__: null, 'class': new SAFE_WEAK_MAP(), href: new SAFE_WEAK_MAP(), target: new SAFE_WEAK_MAP() };
    function SVGAnimatedString() {
      if (arguments[0] !== TOKEN) throw new TypeError('Illegal constructor');
      WEAK_MAP_SET(OWNER, this, [arguments[1], arguments[2]]);
    }
    function owner(o) {
      var r = typeof o === 'object' && o !== null ? WEAK_MAP_GET(OWNER, o) : undefined;
      if (!r) throw new TypeError('Illegal invocation');
      return r;
    }
    // A record is the element and the kind: the attribute's name, "href" also standing for the older xlink:href (which href wins over).
    // A missing attribute reads as the empty string.
    function read(r) {
      var v = GET_NS(r[0], null, r[1]);
      if (v === null && r[1] === 'href') v = GET_NS(r[0], XLINK, 'href');
      return v === null ? '' : v;
    }
    OBJECT_DEFINE_PROPERTY(SVGAnimatedString.prototype, 'baseVal', {
      get: function () { return read(owner(this)); },
      // A write goes to xlink:href only when that is the attribute the element has.
      set: function (v) {
        var r = owner(this);
        if (r[1] === 'href' && GET_NS(r[0], null, 'href') === null && GET_NS(r[0], XLINK, 'href') !== null)
          SET_NS(r[0], XLINK, 'xlink:href', SAFE_STRING(v));
        else SET_NS(r[0], null, r[1], SAFE_STRING(v));
      },
      configurable: true, enumerable: true
    });
    OBJECT_DEFINE_PROPERTY(SVGAnimatedString.prototype, 'animVal', { get: function () { return read(owner(this)); }, configurable: true, enumerable: true });
    tag(SVGAnimatedString, 'SVGAnimatedString');
    def(g, 'SVGAnimatedString', SVGAnimatedString);
    // One handle per element and attribute, so that el.className === el.className.
    function handle(element, kind) {
      var map = HANDLES[kind], h;
      if (NAMESPACE(element) !== SVG) throw new TypeError('Illegal invocation');
      h = WEAK_MAP_GET(map, element);
      if (!h) {
        h = new SVGAnimatedString(TOKEN, element, kind);
        WEAK_MAP_SET(map, element, h);
      }
      return h;
    }
    OBJECT_DEFINE_PROPERTY(g.SVGElement.prototype, 'className', { get: function () { return handle(this, 'class'); }, configurable: true, enumerable: true });
    [g.SVGAElement, g.SVGUseElement, g.SVGImageElement, g.SVGTextPathElement].forEach(function (C) {
      if (typeof C === 'function')
        OBJECT_DEFINE_PROPERTY(C.prototype, 'href', { get: function () { return handle(this, 'href'); }, configurable: true, enumerable: true });
    });
    // The href of the elements whose interfaces are only made when a page asks for them asks the handle here.
    native.setSvgStringHook(function (element) { return handle(element, 'href'); });

    // The element, when it is an SVG element of the local name.
    function svgOf(element, name) {
      if (NAMESPACE(element) !== SVG || LOCAL_NAME(element) !== name) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return element;
    }
    function member(C, name, get, set) {
      var d = { __proto__: null, get: get, configurable: true, enumerable: true };
      if (set) d.set = set;
      OBJECT_DEFINE_PROPERTY(C.prototype, name, d);
    }
    // The value of a missing attribute is the empty string.
    function text(element, attribute) {
      var v = GET_NS(element, null, attribute);
      return v === null ? '' : v;
    }
    // A member of an element of the local name that reads and writes the attribute as it is.
    function stringMember(C, element, name, attribute) {
      member(C, name, function () { return text(svgOf(this, element), attribute); },
        function (v) { SET_NS(svgOf(this, element), null, attribute, v); });
    }
    if (typeof g.SVGAElement === 'function') (function () {
      var C = g.SVGAElement;
      var REFERRER = ['', 'no-referrer', 'no-referrer-when-downgrade', 'same-origin', 'origin', 'strict-origin',
        'origin-when-cross-origin', 'strict-origin-when-cross-origin', 'unsafe-url'];
      // The list of HTML's links serves the SVG a element too (the engine checks which element it is).
      var list = g.HTMLAnchorElement ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.HTMLAnchorElement.prototype, 'relList') : null;
      member(C, 'target', function () { return handle(svgOf(this, 'a'), 'target'); });
      stringMember(C, 'a', 'download', 'download');
      stringMember(C, 'a', 'ping', 'ping');
      stringMember(C, 'a', 'rel', 'rel');
      if (list) {
        member(C, 'relList', function () { return REFLECT_APPLY(list.get, svgOf(this, 'a'), []); },
          function (v) { REFLECT_APPLY(list.set, svgOf(this, 'a'), [v]); });
      }
      stringMember(C, 'a', 'hreflang', 'hreflang');
      stringMember(C, 'a', 'type', 'type');
      member(C, 'referrerPolicy', function () {
        var v = GET_NS(svgOf(this, 'a'), null, 'referrerpolicy'), low, i;
        if (v === null) return '';
        low = STR_LOWER(v);
        for (i = 0; i < REFERRER.length; i++) if (REFERRER[i] === low) return low;
        return '';
      }, function (v) { SET_NS(svgOf(this, 'a'), null, 'referrerpolicy', v); });
    })();
    if (typeof g.SVGImageElement === 'function') (function () {
      var C = g.SVGImageElement;
      member(C, 'decoding', function () {
        var v = STR_LOWER(text(svgOf(this, 'image'), 'decoding'));
        return v === 'sync' || v === 'async' ? v : 'auto';
      }, function (v) { SET_NS(svgOf(this, 'image'), null, 'decoding', v); });
      member(C, 'crossOrigin', function () {
        var v = GET_NS(svgOf(this, 'image'), null, 'crossorigin');
        if (v === null) return null;
        return STR_LOWER(v) === 'use-credentials' ? 'use-credentials' : 'anonymous';
      }, function (v) {
        var element = svgOf(this, 'image');
        if (v === null || v === undefined) REMOVE(element, 'crossorigin');
        else SET_NS(element, null, 'crossorigin', v);
      });
    })();
  })();
