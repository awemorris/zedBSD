// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- HTMLFormElement's reflected attributes: the action (resolved, the document's URL when empty), the enumerated method and enctype, and the
  // plain strings.
  (function () {
    var P;
    function reflect(prop, attr, fallback) {
      OBJECT_DEFINE_PROPERTY(P, prop, { __proto__: null,
        get: function () { var v = this.getAttribute(attr); return v === null ? fallback : v; },
        set: function (v) { this.setAttribute(attr, String(v)); },
        configurable: true, enumerable: true
      });
    }
    function enumerated(prop, attr, values, fallback) {
      OBJECT_DEFINE_PROPERTY(P, prop, { __proto__: null,
        get: function () {
          var v = this.getAttribute(attr);
          v = v === null ? '' : v.toLowerCase();
          return values.indexOf(v) >= 0 ? v : fallback;
        },
        set: function (v) { this.setAttribute(attr, String(v)); },
        configurable: true, enumerable: true
      });
    }
    if (!g.HTMLFormElement) return;
    P = g.HTMLFormElement.prototype;
    if (!('action' in P)) {
      OBJECT_DEFINE_PROPERTY(P, 'action', {
        get: function () {
          var v = this.getAttribute('action');
          if (v === null || v === '') return this.ownerDocument.URL;
          try { return new URL(v, this.baseURI).href; } catch (e) { return v; }
        },
        set: function (v) { this.setAttribute('action', String(v)); },
        configurable: true, enumerable: true
      });
    }
    if (!('method' in P)) enumerated('method', 'method', ['get', 'post', 'dialog'], 'get');
    if (!('enctype' in P)) enumerated('enctype', 'enctype', ['application/x-www-form-urlencoded', 'multipart/form-data', 'text/plain'], 'application/x-www-form-urlencoded');
    // encoding reflects the same attribute with accessors of its own (named after encoding).
    if (!('encoding' in P)) enumerated('encoding', 'enctype', ['application/x-www-form-urlencoded', 'multipart/form-data', 'text/plain'], 'application/x-www-form-urlencoded');
    if (!('target' in P)) reflect('target', 'target', '');
    if (!('name' in P)) reflect('name', 'name', '');
    if (!('acceptCharset' in P)) reflect('acceptCharset', 'accept-charset', '');
    if (!('autocomplete' in P)) enumerated('autocomplete', 'autocomplete', ['on', 'off'], 'on');
    if (!('noValidate' in P)) {
      OBJECT_DEFINE_PROPERTY(P, 'noValidate', {
        get: function () { return this.hasAttribute('novalidate'); },
        set: function (v) { if (v) this.setAttribute('novalidate', ''); else this.removeAttribute('novalidate'); },
        configurable: true, enumerable: true
      });
    }
  })();
  // ---- The other listed form controls' reflected name and disabled, textarea's and select's type, and select's value
  // (the selected option's value, or the empty string; setting it selects the first option with that value).
  (function () {
    ['HTMLTextAreaElement', 'HTMLSelectElement', 'HTMLButtonElement', 'HTMLFieldSetElement', 'HTMLOutputElement'].forEach(function (name) {
      var P = g[name] && g[name].prototype;
      if (!P) return;
      if (!('name' in P)) {
        OBJECT_DEFINE_PROPERTY(P, 'name', {
          get: function () { var v = this.getAttribute('name'); return v === null ? '' : v; },
          set: function (v) { this.setAttribute('name', String(v)); },
          configurable: true, enumerable: true
        });
      }
      if (!('disabled' in P) && name !== 'HTMLOutputElement') {
        OBJECT_DEFINE_PROPERTY(P, 'disabled', {
          get: function () { return this.hasAttribute('disabled'); },
          set: function (v) { if (v) this.setAttribute('disabled', ''); else this.removeAttribute('disabled'); },
          configurable: true, enumerable: true
        });
      }
    });
    // Elements that are not form controls reflect name too, with no disabled: details (its exclusive accordion's group), map (what an
    // image's usemap names), and param, embed, img and frame.
    ['HTMLDetailsElement', 'HTMLMapElement', 'HTMLParamElement', 'HTMLEmbedElement', 'HTMLImageElement', 'HTMLFrameElement'].forEach(function (name) {
      var P = g[name] && g[name].prototype;
      if (!P || 'name' in P) return;
      OBJECT_DEFINE_PROPERTY(P, 'name', {
        get: function () { var v = this.getAttribute('name'); return v === null ? '' : v; },
        set: function (v) { this.setAttribute('name', String(v)); },
        configurable: true, enumerable: true
      });
    });
    if (g.HTMLTextAreaElement && !('type' in g.HTMLTextAreaElement.prototype))
      OBJECT_DEFINE_PROPERTY(g.HTMLTextAreaElement.prototype, 'type', { get: function () { return 'textarea'; }, configurable: true, enumerable: true });
    if (!g.HTMLSelectElement) return;
    var S = g.HTMLSelectElement.prototype;
    if (!('multiple' in S)) {
      OBJECT_DEFINE_PROPERTY(S, 'multiple', {
        get: function () { return this.hasAttribute('multiple'); },
        set: function (v) { if (v) this.setAttribute('multiple', ''); else this.removeAttribute('multiple'); },
        configurable: true, enumerable: true
      });
    }
    // size reflects the attribute as an unsigned long whose default is 0: a value that is not a non-negative integer, or is above
    // 2147483647, reads as 0, and setting one above that range writes 0.
    if (!('size' in S)) {
      OBJECT_DEFINE_PROPERTY(S, 'size', {
        get: function () {
          var m = /^[ \t\n\f\r]*([+-]?)([0-9]+)/.exec(this.getAttribute('size')), n;
          if (m === null) return 0;
          n = Number(m[2]);
          return (m[1] === '-' && n !== 0) || n > 2147483647 ? 0 : n;
        },
        set: function (v) { v = v >>> 0; this.setAttribute('size', String(v <= 2147483647 ? v : 0)); },
        configurable: true, enumerable: true
      });
    }
    if (!('type' in S))
      OBJECT_DEFINE_PROPERTY(S, 'type', { get: function () { return this.multiple ? 'select-multiple' : 'select-one'; }, configurable: true, enumerable: true });
    if (g.HTMLOptionElement) {
      var O = g.HTMLOptionElement.prototype;
      var optionText = function (o) { return String(o.textContent).replace(/[ \t\n\f\r]+/g, ' ').replace(/^ | $/g, ''); };
      if (!Object.getOwnPropertyDescriptor(O, 'text'))
        OBJECT_DEFINE_PROPERTY(O, 'text', { get: function () { return optionText(this); }, set: function (v) { this.textContent = String(v); }, configurable: true, enumerable: true });
      if (!Object.getOwnPropertyDescriptor(O, 'value')) {
        OBJECT_DEFINE_PROPERTY(O, 'value', {
          get: function () { var v = this.getAttribute('value'); return v === null ? optionText(this) : v; },
          set: function (v) { this.setAttribute('value', String(v)); },
          configurable: true, enumerable: true
        });
      }
    }
    if (!Object.getOwnPropertyDescriptor(S, 'value')) {
      OBJECT_DEFINE_PROPERTY(S, 'value', {
        get: function () { var i = this.selectedIndex, o = this.options; return i >= 0 && i < o.length ? o[i].value : ''; },
        set: function (v) {
          var o = this.options, i;
          v = String(v);
          for (i = 0; i < o.length; i++) if (o[i].value === v) { this.selectedIndex = i; return; }
          this.selectedIndex = -1;
        },
        configurable: true, enumerable: true
      });
    }
  })();
