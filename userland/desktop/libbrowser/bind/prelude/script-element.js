// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- HTMLScriptElement's reflected attributes that keep no state of their own: defer and noModule (booleans), crossOrigin, referrerPolicy and
  // fetchPriority (enumerated), integrity and the obsolete charset, event and htmlFor; and supports().
  if (typeof g.HTMLScriptElement === 'function') (function () {
    var C = g.HTMLScriptElement, P = C.prototype;
    var REFERRER = ['', 'no-referrer', 'no-referrer-when-downgrade', 'same-origin', 'origin', 'strict-origin',
      'origin-when-cross-origin', 'strict-origin-when-cross-origin', 'unsafe-url'];
    function lower(v) { return v.replace(/[A-Z]/g, function (c) { return String.fromCharCode(c.charCodeAt(0) + 32); }); }
    function accessor(name, get, set) {
      if (name in P) return;
      OBJECT_DEFINE_PROPERTY(P, name, { __proto__: null, get: get, set: set, configurable: true, enumerable: true });
    }
    // The setter passes the value itself to setAttribute, whose conversion is the DOMString one (a Symbol throws).
    function string(name, attr) {
      accessor(name, function () { var v = this.getAttribute(attr); return v === null ? '' : v; },
        function (v) { this.setAttribute(attr, v); });
    }
    function bool(name, attr) {
      accessor(name, function () { return this.hasAttribute(attr); },
        function (v) { if (v) this.setAttribute(attr, ''); else this.removeAttribute(attr); });
    }
    function enumerated(name, attr, values, missing, invalid) {
      accessor(name, function () {
        var v = this.getAttribute(attr), i;
        if (v === null) return missing;
        i = values.indexOf(lower(v));
        return i >= 0 ? values[i] : invalid;
      }, function (v) { this.setAttribute(attr, v); });
    }
    bool('defer', 'defer');
    bool('noModule', 'nomodule');
    string('integrity', 'integrity');
    string('charset', 'charset');
    string('event', 'event');
    string('htmlFor', 'for');
    enumerated('referrerPolicy', 'referrerpolicy', REFERRER, '', '');
    enumerated('fetchPriority', 'fetchpriority', ['high', 'low', 'auto'], 'auto', 'auto');
    accessor('crossOrigin', function () {
      var v = this.getAttribute('crossorigin');
      if (v === null) return null;
      return lower(v) === 'use-credentials' ? 'use-credentials' : 'anonymous';
    }, function (v) { if (v === null) this.removeAttribute('crossorigin'); else this.setAttribute('crossorigin', v); });
    // Classic scripts, modules and import maps run when a script is inserted by a script.
    if (!('supports' in C)) OBJECT_DEFINE_PROPERTY(C, 'supports', {
      value: function supports(type) {
        if (arguments.length < 1) throw new TypeError("Failed to execute 'supports' on 'HTMLScriptElement': 1 argument required, but only 0 present.");
        if (typeof type === 'symbol') throw new TypeError("Failed to execute 'supports' on 'HTMLScriptElement': Cannot convert a Symbol value to a string");
        type = String(type);
        return type === 'classic' || type === 'module' || type === 'importmap';
      },
      writable: true, configurable: true, enumerable: true
    });
  })();

  // ---- The referrerPolicy of img, link and iframe, reflected as the enumerated attribute (an unknown value reads as "").
  (function () {
    var REFERRER = ['', 'no-referrer', 'no-referrer-when-downgrade', 'same-origin', 'origin', 'strict-origin',
      'origin-when-cross-origin', 'strict-origin-when-cross-origin', 'unsafe-url'];
    [g.HTMLImageElement, g.HTMLLinkElement, g.HTMLIFrameElement].forEach(function (C) {
      if (typeof C !== 'function' || 'referrerPolicy' in C.prototype) return;
      OBJECT_DEFINE_PROPERTY(C.prototype, 'referrerPolicy', {
        get: function () {
          var v = this.getAttribute('referrerpolicy'), i;
          if (v === null) return '';
          i = REFERRER.indexOf(v.replace(/[A-Z]/g, function (c) { return String.fromCharCode(c.charCodeAt(0) + 32); }));
          return i >= 0 ? REFERRER[i] : '';
        },
        set: function (v) { this.setAttribute('referrerpolicy', v); },
        configurable: true, enumerable: true
      });
    });
  })();
