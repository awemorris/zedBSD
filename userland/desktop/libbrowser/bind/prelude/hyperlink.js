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
      Object.defineProperty(P, prop, {
        get: function () { var v = this.getAttribute(attr); return v === null ? '' : v; },
        set: function (v) { this.setAttribute(attr, String(v)); },
        configurable: true, enumerable: true
      });
    }
    function install(C, extra) {
      var P, name;
      if (typeof C !== 'function') return;
      P = C.prototype;
      Object.defineProperty(P, 'href', {
        get: function () {
          var v = this.getAttribute('href'), u;
          if (v === null) return '';
          u = parsedHref(this);
          return u ? u.href : v;
        },
        set: function (v) { this.setAttribute('href', String(v)); },
        configurable: true, enumerable: true
      });
      Object.defineProperty(P, 'origin', {
        get: function () { var u = parsedHref(this); return u ? u.origin : ''; },
        configurable: true, enumerable: true
      });
      PARTS.forEach(function (part) {
        Object.defineProperty(P, part, {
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
      ['type', 'type'], ['referrerPolicy', 'referrerpolicy']]);
    install(g.HTMLAreaElement, [['alt', 'alt'], ['coords', 'coords'], ['shape', 'shape'], ['target', 'target'], ['download', 'download'], ['ping', 'ping'],
      ['rel', 'rel'], ['referrerPolicy', 'referrerpolicy']]);
    if (g.HTMLAnchorElement) {
      Object.defineProperty(g.HTMLAnchorElement.prototype, 'text', {
        get: function () { return this.textContent; },
        set: function (v) { this.textContent = String(v); },
        configurable: true, enumerable: true
      });
    }
  })();
