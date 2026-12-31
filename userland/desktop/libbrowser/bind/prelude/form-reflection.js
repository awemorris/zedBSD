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
  // ---- textarea's rows, cols, wrap, dirName, placeholder and textLength, option's and optgroup's disabled and label, the
  // autocomplete of textarea and select (the IDL-exposed autofill value), and select's namedItem() and showPicker().
  (function () {
    var T = g.HTMLTextAreaElement && g.HTMLTextAreaElement.prototype, O = g.HTMLOptionElement && g.HTMLOptionElement.prototype;
    var G = g.HTMLOptGroupElement && g.HTMLOptGroupElement.prototype, S = g.HTMLSelectElement && g.HTMLSelectElement.prototype;
    var OPTIONS = S && REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(S, 'options');
    var NORMAL = ('name honorific-prefix given-name additional-name family-name honorific-suffix nickname username new-password current-password ' +
      'one-time-code organization-title organization street-address address-line1 address-line2 address-line3 address-level4 address-level3 ' +
      'address-level2 address-level1 country country-name postal-code cc-name cc-given-name cc-additional-name cc-family-name cc-number cc-exp ' +
      'cc-exp-month cc-exp-year cc-csc cc-type transaction-currency transaction-amount language bday bday-day bday-month bday-year sex url photo').split(' ');
    var CONTACT = 'tel tel-country-code tel-national tel-area-code tel-local tel-local-prefix tel-local-suffix tel-extension email impp'.split(' ');
    function accessor(P, prop, get, set) { if (P && !(prop in P)) OBJECT_DEFINE_PROPERTY(P, prop, { get: get, set: set, configurable: true, enumerable: true }); }
    function str(P, prop, a) { accessor(P, prop, function () { var v = this.getAttribute(a); return v === null ? '' : v; }, function (v) { this.setAttribute(a, String(v)); }); }
    function bool(P, prop, a) { accessor(P, prop, function () { return this.hasAttribute(a); }, function (v) { if (v) this.setAttribute(a, ''); else this.removeAttribute(a); }); }
    // An unsigned long limited to only positive numbers with fallback: 0, a value that does not parse and one above 2147483647 read and
    // write as the default.
    function positive(P, prop, a, fallback) {
      accessor(P, prop, function () {
        var m = /^[ \t\n\f\r]*\+?([0-9]+)/.exec(this.getAttribute(a)), n = m === null ? 0 : Number(m[1]);
        return n >= 1 && n <= 2147483647 ? n : fallback;
      }, function (v) { v = v >>> 0; this.setAttribute(a, String(v >= 1 && v <= 2147483647 ? v : fallback)); });
    }
    // The IDL-exposed autofill value: the attribute's tokens (ASCII lowercase) when they are [section-*] [shipping|billing] [home|work|mobile|fax|pager
    // before a contact field] field [webauthn], or on, off or webauthn alone; else the empty string.
    function autofill() {
      var v = this.getAttribute('autocomplete'), t, i, out = [], contact;
      t = v === null ? null : v.replace(/[A-Z]+/g, function (c) { return c.toLowerCase(); }).match(/[^ \t\n\f\r]+/g);
      if (t === null) return '';
      if (t.length === 1 && /^(on|off|webauthn)$/.test(t[0])) return t[0];
      i = t.length - 1;
      if (t[i] === 'webauthn' && i > 0 && t.length <= 5) out[0] = t[i--];
      contact = CONTACT.indexOf(t[i]) >= 0;
      if ((!contact && NORMAL.indexOf(t[i]) < 0) || (out.length === 0 && t.length > (contact ? 4 : 3))) return '';
      out.unshift(t[i--]);
      if (contact && i >= 0 && /^(home|work|mobile|fax|pager)$/.test(t[i])) out.unshift(t[i--]);
      if (i >= 0 && /^(shipping|billing)$/.test(t[i])) out.unshift(t[i--]);
      if (i === 0 && t[0].slice(0, 8) === 'section-') out.unshift(t[i--]);
      return i < 0 ? out.join(' ') : '';
    }
    positive(T, 'rows', 'rows', 2); positive(T, 'cols', 'cols', 20);
    str(T, 'wrap', 'wrap'); str(T, 'dirName', 'dirname'); str(T, 'placeholder', 'placeholder');
    accessor(T, 'autocomplete', autofill, function (v) { this.setAttribute('autocomplete', String(v)); });
    accessor(S, 'autocomplete', autofill, function (v) { this.setAttribute('autocomplete', String(v)); });
    // An input's too; a hidden one's on and off alone read as ''.
    accessor(g.HTMLInputElement && g.HTMLInputElement.prototype, 'autocomplete', function () {
      var v = autofill.call(this);
      return (v === 'on' || v === 'off') && /^hidden$/i.test(this.getAttribute('type')) ? '' : v;
    }, function (v) { this.setAttribute('autocomplete', String(v)); });
    bool(O, 'disabled', 'disabled'); bool(G, 'disabled', 'disabled'); str(G, 'label', 'label');
    accessor(O, 'label', function () { var v = this.getAttribute('label'); return v === null ? this.text : v; }, function (v) { this.setAttribute('label', String(v)); });
    // progress's value, max and position: the numbers its attributes begin with (the value from 0 to max, 0 when there is none; max
    // positive, 1 when there is none), the position -1 without a value.  A value below 0 is set as 0, a max of 0 or less is not set.
    var R = g.HTMLProgressElement && g.HTMLProgressElement.prototype, M = g.HTMLMeterElement && g.HTMLMeterElement.prototype;
    // The number an attribute begins with, or the fallback without one (an attribute that is not there reads as "null", which is none).
    function number(el, a, fallback) {
      var m = /^[ \t\n\f\r]*([+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?)/.exec(el.getAttribute(a)), n = m === null ? fallback : Number(m[1]);
      return n > -1 / 0 && n < 1 / 0 ? n : fallback;
    }
    function finite(name, prop, v) {
      v = +v;
      if (!(v > -1 / 0 && v < 1 / 0)) throw new SAFE_TYPE_ERROR("Failed to set the '" + prop + "' property on '" + name + "': The provided double value is non-finite.");
      return v;
    }
    function clamp(n, least, most) { return n > most ? most : n > least ? n : least; }
    function maximum(el) { var n = number(el, 'max', 1); return n > 0 ? n : 1; }
    function current(el) { return clamp(number(el, 'value', 0), 0, maximum(el)); }
    accessor(R, 'value', function () { return current(this); }, function (v) { v = finite('HTMLProgressElement', 'value', v); this.setAttribute('value', String(v > 0 ? v : 0)); });
    accessor(R, 'max', function () { return maximum(this); }, function (v) { v = finite('HTMLProgressElement', 'max', v); if (v > 0) this.setAttribute('max', String(v)); });
    accessor(R, 'position', function () { return this.hasAttribute('value') ? current(this) / maximum(this) : -1; });
    // meter's numbers, each kept between the ones before it: min (0 without one), max (1), value (0), low (min), high (max) and optimum
    // (the middle).  Each is set as it is given.
    function least(el) { return number(el, 'min', 0); }
    function most(el) { var n = least(el), m = number(el, 'max', 1); return m > n ? m : n; }
    function low(el) { var n = least(el); return clamp(number(el, 'low', n), n, most(el)); }
    function gauge(prop, get) {
      accessor(M, prop, get, function (v) { this.setAttribute(prop, String(finite('HTMLMeterElement', prop, v))); });
    }
    gauge('value', function () { return clamp(number(this, 'value', 0), least(this), most(this)); });
    gauge('min', function () { return least(this); });
    gauge('max', function () { return most(this); });
    gauge('low', function () { return low(this); });
    gauge('high', function () { var m = most(this); return clamp(number(this, 'high', m), low(this), m); });
    gauge('optimum', function () { var n = least(this), m = most(this); return clamp(number(this, 'optimum', (n + m) / 2), n, m); });
    if (!S || !OPTIONS) return;
    if (!('namedItem' in S)) def(S, 'namedItem', function namedItem(name) {
      var o = REFLECT_APPLY(OPTIONS.get, this, []);
      if (arguments.length < 1) throw new SAFE_TYPE_ERROR("Failed to execute 'namedItem' on 'HTMLSelectElement': 1 argument required, but only 0 present.");
      return o.namedItem(name);
    });
    // showPicker() checks the select, uses up the user's activation and opens the picker the engine draws.
    if (!('showPicker' in S)) def(S, 'showPicker', function showPicker() {
      var fail = "Failed to execute 'showPicker' on 'HTMLSelectElement': showPicker() ";
      REFLECT_APPLY(OPTIONS.get, this, []);
      if (native.crossOriginFrame()) throw new SAFE_DOM_EXCEPTION(fail + 'called from cross-origin iframe.', 'SecurityError');
      if (native.controlDisabled(this)) throw new SAFE_DOM_EXCEPTION(fail + 'cannot be used on immutable controls.', 'InvalidStateError');
      if (native.takeActivation(false) !== true) throw new SAFE_DOM_EXCEPTION(fail + 'requires user activation.', 'NotAllowedError');
      if (this.getClientRects().length === 0) throw new SAFE_DOM_EXCEPTION(fail + 'requires the select is rendered.', 'NotSupportedError');
      if (native.takeActivation(true) !== true) throw new SAFE_DOM_EXCEPTION(fail + 'requires user activation.', 'NotAllowedError');
      native.openPicker(this);
    });
    // An input's showPicker() uses up the user's activation too; the date and time types open the calendar the engine draws.
    // The types without a text to edit have no readonly state.
    var UNEDITED = { __proto__: null, button: 1, checkbox: 1, color: 1, file: 1, hidden: 1, image: 1, radio: 1, range: 1, reset: 1, submit: 1 };
    var I = g.HTMLInputElement && g.HTMLInputElement.prototype;
    var TYPE = I && REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(I, 'type');
    if (I && !('showPicker' in I)) def(I, 'showPicker', function showPicker() {
      var fail = "Failed to execute 'showPicker' on 'HTMLInputElement': HTMLInputElement::showPicker() ";
      var type = REFLECT_APPLY(TYPE.get, this, []);
      if (native.controlDisabled(this) || (UNEDITED[type] !== 1 && this.hasAttribute('readonly'))) {
        throw new SAFE_DOM_EXCEPTION(fail + 'cannot be used on immutable controls.', 'InvalidStateError');
      }
      if (type !== 'file' && type !== 'color' && native.crossOriginFrame()) {
        throw new SAFE_DOM_EXCEPTION(fail + 'cannot be used in a cross-origin iframe.', 'SecurityError');
      }
      if (native.takeActivation(false) !== true) throw new SAFE_DOM_EXCEPTION(fail + 'requires user activation.', 'NotAllowedError');
      // A file input's picker uses it up itself.
      if (type !== 'file' && native.takeActivation(true) !== true) {
        throw new SAFE_DOM_EXCEPTION(fail + 'requires user activation.', 'NotAllowedError');
      }
      native.openPicker(this);
    });
  })();
