// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Constraint validation: ValidityState, willValidate, validationMessage, checkValidity, reportValidity and setCustomValidity on
  // the listed form controls, checkValidity and reportValidity on forms, and the reflected constraint attributes.
  (function () {
    var STATE = new SAFE_WEAK_MAP(), OWNER = new SAFE_WEAK_MAP(), CUSTOM = new SAFE_WEAK_MAP(), EDITED = new SAFE_WEAK_MAP(), PATTERNS = new SAFE_MAP();
    var TOKEN = {};
    var CONTROLS = ['HTMLInputElement', 'HTMLTextAreaElement', 'HTMLSelectElement', 'HTMLButtonElement', 'HTMLFieldSetElement',
      'HTMLOutputElement', 'HTMLObjectElement'];
    var TEXT_TYPES = /^(text|search|url|tel|email|password)$/;
    var DATE_TYPES = /^(date|month|week|time|datetime-local)$/;
    var READONLY_TYPES = /^(text|search|url|tel|email|password|date|month|week|time|datetime-local|number)$/;
    var REQUIRED_TYPES = /^(text|search|url|tel|email|password|date|month|week|time|datetime-local|number|checkbox|radio|file)$/;
    var EMAIL = /^[a-zA-Z0-9.!#$%&'*+\/=?^_`{|}~-]+@[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?(?:\.[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?)*$/;
    var NUMBER = /^-?(?:[0-9]+(?:\.[0-9]+)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?$/;
    // The default step, the step scale and the default step base of each type that has a step.
    var STEPS = { number: [1, 1, 0], range: [1, 1, 0], date: [1, 86400000, 0], month: [1, 1, 0], week: [1, 604800000, -259200000],
      time: [60, 1000, 0], 'datetime-local': [60, 1000, 0] };

    function local(el) { return el.localName; }
    function attr(el, name) { return el.getAttribute(name); }
    function nonNegative(v) {
      var m = v === null ? null : /^[ \t\n\f\r]*\+?([0-9]+)/.exec(v);
      return m === null ? -1 : Number(m[1]);
    }
    function daysIn(y, m) { return new Date(Date.UTC(y, m, 0)).getUTCDate(); }
    function dateParts(v) {
      var m = /^([0-9]{4,})-([0-9]{2})-([0-9]{2})$/.exec(v);
      if (m === null) return null;
      var y = Number(m[1]), mo = Number(m[2]), d = Number(m[3]);
      if (y < 1 || mo < 1 || mo > 12 || d < 1 || d > daysIn(y, mo)) return null;
      return [y, mo, d];
    }
    function timeMs(v) {
      var m = /^([0-9]{2}):([0-9]{2})(?::([0-9]{2})(?:\.([0-9]{1,3}))?)?$/.exec(v);
      if (m === null || Number(m[1]) > 23 || Number(m[2]) > 59 || (m[3] !== undefined && Number(m[3]) > 59)) return null;
      return ((Number(m[1]) * 60 + Number(m[2])) * 60 + Number(m[3] || 0)) * 1000 + (m[4] === undefined ? 0 : Number((m[4] + '00').slice(0, 3)));
    }
    function utc(y, mo, d) { var t = new Date(0); t.setUTCFullYear(y, mo - 1, d); return t.getTime(); }
    // A value or an attribute of an input of a type with a number view, as that number (NaN when it does not parse).
    function parse(type, v) {
      var p, m, t, i;
      if (v === null || v === '') return NaN;
      switch (type) {
      case 'number': case 'range':
        return NUMBER.test(v) && isFinite(Number(v)) ? Number(v) : NaN;
      case 'date':
        p = dateParts(v);
        return p === null ? NaN : utc(p[0], p[1], p[2]);
      case 'month':
        m = /^([0-9]{4,})-([0-9]{2})$/.exec(v);
        return m === null || Number(m[1]) < 1 || Number(m[2]) < 1 || Number(m[2]) > 12 ? NaN : (Number(m[1]) - 1970) * 12 + Number(m[2]) - 1;
      case 'week':
        m = /^([0-9]{4,})-W([0-9]{2})$/.exec(v);
        if (m === null) return NaN;
        t = utc(Number(m[1]), 1, 1);
        i = new Date(t).getUTCDay();
        p = i === 4 || (i === 3 && daysIn(Number(m[1]), 2) === 29) ? 53 : 52;
        if (Number(m[1]) < 1 || Number(m[2]) < 1 || Number(m[2]) > p) return NaN;
        // The Monday of week 1 is the one of the week that holds January 4.
        return t - (((i + 6) % 7) - (i >= 1 && i <= 4 ? 0 : 7)) * 86400000 + (Number(m[2]) - 1) * 604800000;
      case 'time':
        t = timeMs(v);
        return t === null ? NaN : t;
      case 'datetime-local':
        m = /^([0-9]{4,}-[0-9]{2}-[0-9]{2})[T ](.*)$/.exec(v);
        if (m === null) return NaN;
        p = dateParts(m[1]);
        t = timeMs(m[2]);
        return p === null || t === null ? NaN : utc(p[0], p[1], p[2]) + t;
      }
      return NaN;
    }
    function pattern(source) {
      var re = MAP_GET(PATTERNS, source);
      if (re === undefined) {
        try { re = new RegExp('^(?:' + source + ')$', 'v'); } catch (e) { re = null; }
        MAP_SET(PATTERNS, source, re);
      }
      return re;
    }
    function inDatalist(el) { return el.closest('datalist') !== null; }
    function inputType(el) { return local(el) === 'input' ? el.type : ''; }
    // Whether an element is a candidate for constraint validation.
    function candidate(el) {
      var name = local(el), type;
      if (name === 'fieldset' || name === 'output' || name === 'object') return false;
      if (native.controlDisabled(el) || inDatalist(el)) return false;
      if (name === 'input') {
        type = el.type;
        if (type === 'hidden' || type === 'reset' || type === 'button') return false;
        if (READONLY_TYPES.test(type) && el.hasAttribute('readonly')) return false;
      }
      if (name === 'textarea' && el.hasAttribute('readonly')) return false;
      if (name === 'button' && el.type !== 'submit') return false;
      return true;
    }
    function mutable(el) {
      return !native.controlDisabled(el) && !((local(el) === 'textarea' || READONLY_TYPES.test(inputType(el))) && el.hasAttribute('readonly'));
    }
    function radioGroupMissing(el) {
      var name = el.name, root, list, i, r, required = false;
      if (name === '') return el.hasAttribute('required') && !el.checked;
      root = el.getRootNode();
      list = typeof root.querySelectorAll === 'function' ? Array.from(root.querySelectorAll('input')) : [];
      if (root !== el && root.nodeType === 1 && local(root) === 'input') list.unshift(root);
      if (list.indexOf(el) < 0) list.push(el);
      for (i = 0; i < list.length; i++) {
        r = list[i];
        if (r.type !== 'radio' || r.name !== name || r.form !== el.form) continue;
        if (r.checked) return false;
        if (r.hasAttribute('required')) required = true;
      }
      return required;
    }
    function selectMissing(el) {
      var opts = el.options, i, chosen = [], first;
      if (!el.hasAttribute('required')) return false;
      for (i = 0; i < opts.length; i++) if (opts[i].selected) chosen.push(opts[i]);
      if (chosen.length === 0) return true;
      if (el.hasAttribute('multiple') || nonNegative(attr(el, 'size')) > 1) return false;
      first = opts[0];
      return chosen.length === 1 && chosen[0] === first && first.value === '' && first.parentNode === el;
    }
    // The values of an input that are checked one by one (an email input with multiple holds a list).
    function values(el, v) {
      return el.type === 'email' && el.hasAttribute('multiple') ? v.split(',').map(function (s) { return s.replace(/^[ \t\n\f\r]+|[ \t\n\f\r]+$/g, ''); }) : [v];
    }
    // The flags of an element, as an object of the ten flags (valid is that none of them is set).
    function flags(el) {
      var f = { valueMissing: false, typeMismatch: false, patternMismatch: false, tooLong: false, tooShort: false, rangeUnderflow: false,
        rangeOverflow: false, stepMismatch: false, badInput: false, customError: false };
      var name = local(el), type = inputType(el), v, n, lo, hi, max, min, step, s, base, r, re;
      var custom = WEAK_MAP_GET(CUSTOM, el);
      f.customError = custom !== undefined && custom !== '';
      if (name === 'select') {
        f.valueMissing = mutable(el) && selectMissing(el);
        return f;
      }
      if (name !== 'input' && name !== 'textarea') return f;
      v = el.value;
      if (name === 'input' && type === 'email') v = v.replace(/[\n\r]/g, '').replace(/^[ \t\n\f\r]+|[ \t\n\f\r]+$/g, '');
      // A radio button is missing when any button of its group is required and none is checked.
      if (type === 'radio') f.valueMissing = mutable(el) && radioGroupMissing(el);
      else if (el.hasAttribute('required') && mutable(el)) {
        if (name === 'textarea') f.valueMissing = v === '';
        else if (type === 'checkbox') f.valueMissing = !el.checked;
        else if (REQUIRED_TYPES.test(type)) f.valueMissing = v === '';
      }
      if (name === 'textarea' || TEXT_TYPES.test(type)) {
        if (WEAK_MAP_GET(EDITED, el) === true && v !== '') {
          max = nonNegative(attr(el, 'maxlength'));
          min = nonNegative(attr(el, 'minlength'));
          f.tooLong = max >= 0 && v.length > max;
          f.tooShort = min > 0 && v.length < min;
        }
        if (name === 'textarea' || v === '') return f;
        if (type === 'email') f.typeMismatch = values(el, v).some(function (s) { return !EMAIL.test(s); });
        if (type === 'url') { try { new URL(v); } catch (e) { f.typeMismatch = true; } }
        if (el.hasAttribute('pattern')) {
          re = pattern(attr(el, 'pattern'));
          if (re !== null) f.patternMismatch = values(el, v).some(function (s) { return !re.test(s); });
        }
        return f;
      }
      if (type !== 'number' && !DATE_TYPES.test(type)) return f;
      // A number field whose typed text is not a number has the empty value and bad input.
      if (v === '') { f.badInput = type === 'number' && native.controlText(el) !== ''; return f; }
      n = parse(type, v);
      if (n !== n) { f.badInput = true; return f; }
      lo = parse(type, attr(el, 'min'));
      hi = parse(type, attr(el, 'max'));
      if (type === 'time' && lo === lo && hi === hi && lo > hi) {
        f.rangeUnderflow = f.rangeOverflow = n < lo && n > hi;
      } else {
        f.rangeUnderflow = lo === lo && n < lo;
        f.rangeOverflow = hi === hi && n > hi;
      }
      s = STEPS[type];
      step = attr(el, 'step');
      if (step !== null && step.toLowerCase() === 'any') return f;
      step = parse('number', step);
      step = step === step && step > 0 ? step : s[0];
      if (type === 'month' || type === 'date' || type === 'week') step = Math.max(1, Math.round(step));
      step *= s[1];
      base = lo === lo ? lo : parse(type, attr(el, 'value'));
      if (base !== base) base = s[2];
      r = (n - base) / step;
      f.stepMismatch = Math.abs(r - Math.round(r)) > 1e-9 * Math.max(1, Math.abs(r));
      return f;
    }
    function valid(el) {
      var f = flags(el), k;
      for (k in f) if (f[k]) return false;
      return true;
    }
    function message(el) {
      var f, type = inputType(el), v;
      if (!candidate(el)) return '';
      f = flags(el);
      if (f.customError) return WEAK_MAP_GET(CUSTOM, el);
      if (f.badInput) return type === 'number' ? 'Please enter a number.' : 'Please enter a valid value. The field is incomplete or has an invalid date.';
      if (f.valueMissing) {
        if (local(el) === 'select') return 'Please select an item in the list.';
        if (type === 'checkbox') return 'Please check this box if you want to proceed.';
        if (type === 'radio') return 'Please select one of these options.';
        if (type === 'file') return 'Please select a file.';
        return 'Please fill out this field.';
      }
      if (f.typeMismatch) return type === 'email' ? 'Please enter an email address.' : 'Please enter a URL.';
      if (f.patternMismatch) return 'Please match the requested format.';
      v = el.value;
      if (f.tooLong) return 'Please shorten this text to ' + nonNegative(attr(el, 'maxlength')) + ' characters or less (you are currently using ' + v.length + ' characters).';
      if (f.tooShort) return 'Please lengthen this text to ' + nonNegative(attr(el, 'minlength')) + ' characters or more (you are currently using ' + v.length + ' characters).';
      if (f.rangeUnderflow) return type === 'number' ? 'Value must be greater than or equal to ' + attr(el, 'min') + '.' : 'Value must be ' + attr(el, 'min') + ' or later.';
      if (f.rangeOverflow) return type === 'number' ? 'Value must be less than or equal to ' + attr(el, 'max') + '.' : 'Value must be ' + attr(el, 'max') + ' or earlier.';
      if (f.stepMismatch) return 'Please enter a valid value.';
      return '';
    }
    function control(el, op) {
      var C = g[{ input: 'HTMLInputElement', textarea: 'HTMLTextAreaElement', select: 'HTMLSelectElement', button: 'HTMLButtonElement',
        fieldset: 'HTMLFieldSetElement', output: 'HTMLOutputElement', object: 'HTMLObjectElement' }[el && el.localName]];
      if (!C || !(el instanceof C)) throw new TypeError("Failed to execute '" + op + "': Illegal invocation");
      return el;
    }
    // Checks an element: fires a cancelable invalid at it when it is a candidate that is not valid; whether it was valid, and whether invalid
    // was not canceled.
    function check(el) {
      if (!candidate(el) || valid(el)) return [true, false];
      return [false, native.fire(el, new SAFE_EVENT('invalid', { __proto__: null, cancelable: true }), 'invalid')];
    }
    class ValidityState {
      constructor(token = undefined, el) {
        if (token !== TOKEN) throw new TypeError("Failed to construct 'ValidityState': Illegal constructor");
        WEAK_MAP_SET(OWNER, this, el);
      }
    }
    ['valueMissing', 'typeMismatch', 'patternMismatch', 'tooLong', 'tooShort', 'rangeUnderflow', 'rangeOverflow', 'stepMismatch', 'badInput',
      'customError', 'valid'].forEach(function (k) {
      OBJECT_DEFINE_PROPERTY(ValidityState.prototype, k, {
        get: function () {
          var el = WEAK_MAP_GET(OWNER, this);
          if (el === undefined) throw new TypeError('Illegal invocation');
          return k === 'valid' ? valid(el) : flags(el)[k];
        },
        configurable: true, enumerable: true
      });
    });
    tag(ValidityState, 'ValidityState');
    def(g, 'ValidityState', ValidityState);
    CONTROLS.forEach(function (name) {
      var P = g[name] && g[name].prototype;
      if (!P || 'validity' in P) return;
      OBJECT_DEFINE_PROPERTY(P, 'validity', {
        get: function () {
          var s = WEAK_MAP_GET(STATE, control(this, 'validity'));
          if (s === undefined) { s = new ValidityState(TOKEN, this); WEAK_MAP_SET(STATE, this, s); }
          return s;
        },
        configurable: true, enumerable: true
      });
      OBJECT_DEFINE_PROPERTY(P, 'willValidate', { get: function () { return candidate(control(this, 'willValidate')); }, configurable: true, enumerable: true });
      OBJECT_DEFINE_PROPERTY(P, 'validationMessage', { get: function () { return message(control(this, 'validationMessage')); }, configurable: true, enumerable: true });
      def(P, 'checkValidity', function checkValidity() { return check(control(this, 'checkValidity'))[0]; });
      def(P, 'reportValidity', function reportValidity() {
        var r = check(control(this, 'reportValidity'));
        if (r[1]) { try { this.focus(); } catch (e) { /* An element that cannot take the focus is only reported. */ } }
        return r[0];
      });
      def(P, 'setCustomValidity', function setCustomValidity(error) {
        control(this, 'setCustomValidity');
        if (arguments.length < 1)
          throw new TypeError("Failed to execute 'setCustomValidity' on '" + name + "': 1 argument required, but only 0 present.");
        var text = String(error);
        native.controlSetCustomError(this, text !== '');
        WEAK_MAP_SET(CUSTOM, this, text);
      });
    });
    // A form checks each of its submittable elements in tree order; reportValidity focuses the first whose invalid was not canceled.
    if (g.HTMLFormElement && !('checkValidity' in g.HTMLFormElement.prototype)) {
      var formCheck = function (form, report) {
        var list = Array.from(form.elements), ok = true, first = null, i, r;
        for (i = 0; i < list.length; i++) {
          if (/^(fieldset|output|object)$/.test(local(list[i]))) continue;
          r = check(list[i]);
          if (!r[0]) { ok = false; if (r[1] && first === null) first = list[i]; }
        }
        if (report && first !== null) { try { first.focus(); } catch (e) { /* As for a control. */ } }
        return ok;
      };
      def(g.HTMLFormElement.prototype, 'checkValidity', function checkValidity() { return formCheck(this, false); });
      def(g.HTMLFormElement.prototype, 'reportValidity', function reportValidity() { return formCheck(this, true); });
    }
    // The user edits a value (the browser fires a trusted input); a script that sets it takes that back.
    g.addEventListener('input', function (e) {
      var t = e.isTrusted ? e.composedPath()[0] : null;
      if (t && (t.localName === 'input' || t.localName === 'textarea')) WEAK_MAP_SET(EDITED, t, true);
    }, true);
    ['HTMLInputElement', 'HTMLTextAreaElement'].forEach(function (name) {
      var P = g[name] && g[name].prototype, d = P && Object.getOwnPropertyDescriptor(P, 'value');
      if (!d || !d.set) return;
      OBJECT_DEFINE_PROPERTY(P, 'value', { get: d.get, set: function (v) { REFLECT_APPLY(d.set, this, [v]); WEAK_MAP_SET(EDITED, this, false); },
        configurable: true, enumerable: d.enumerable });
    });
    // The reflected constraint attributes.
    function bool(P, prop, a) {
      if (prop in P) return;
      OBJECT_DEFINE_PROPERTY(P, prop, { __proto__: null,
        get: function () { return this.hasAttribute(a); },
        set: function (v) { if (v) this.setAttribute(a, ''); else this.removeAttribute(a); },
        configurable: true, enumerable: true
      });
    }
    function str(P, prop, a) {
      if (prop in P) return;
      OBJECT_DEFINE_PROPERTY(P, prop, { __proto__: null,
        get: function () { var v = this.getAttribute(a); return v === null ? '' : v; },
        set: function (v) { this.setAttribute(a, String(v)); },
        configurable: true, enumerable: true
      });
    }
    function len(P, prop, a, label) {
      if (prop in P) return;
      OBJECT_DEFINE_PROPERTY(P, prop, { __proto__: null,
        get: function () { var n = nonNegative(this.getAttribute(a)); return n >= 0 && n <= 2147483647 ? n : -1; },
        set: function (v) {
          v = Number(v) | 0;
          if (v < 0) throw new SAFE_DOM_EXCEPTION("Failed to set the '" + prop + "' property on '" + label + "': The value provided (" + v + ') is negative.', 'IndexSizeError');
          this.setAttribute(a, String(v));
        },
        configurable: true, enumerable: true
      });
    }
    if (g.HTMLInputElement) {
      var I = g.HTMLInputElement.prototype;
      bool(I, 'required', 'required'); bool(I, 'readOnly', 'readonly'); bool(I, 'multiple', 'multiple');
      str(I, 'pattern', 'pattern'); str(I, 'min', 'min'); str(I, 'max', 'max'); str(I, 'step', 'step');
      len(I, 'maxLength', 'maxlength', 'HTMLInputElement'); len(I, 'minLength', 'minlength', 'HTMLInputElement');
    }
    if (g.HTMLTextAreaElement) {
      var T = g.HTMLTextAreaElement.prototype;
      bool(T, 'required', 'required'); bool(T, 'readOnly', 'readonly');
      len(T, 'maxLength', 'maxlength', 'HTMLTextAreaElement'); len(T, 'minLength', 'minlength', 'HTMLTextAreaElement');
    }
    if (g.HTMLSelectElement) bool(g.HTMLSelectElement.prototype, 'required', 'required');
  })();
