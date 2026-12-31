// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Constraint validation: ValidityState, willValidate, validationMessage, checkValidity, reportValidity and setCustomValidity on
  // the listed form controls, checkValidity and reportValidity on forms, and the reflected constraint attributes.
  (function () {
    var STATE = new SAFE_WEAK_MAP(), OWNER = new SAFE_WEAK_MAP(), PATTERNS = new SAFE_MAP();
    // The message setCustomValidity gave a control ('' for none), kept in a record of the map the preludes of the frames share.
    function customOf(el) {
      var s = WEAK_MAP_GET(REGISTRY, el);
      return s === undefined ? '' : s.customValidity;
    }
    var TOKEN = {};
    var CONTROLS = { __proto__: null, input: 'HTMLInputElement', textarea: 'HTMLTextAreaElement', select: 'HTMLSelectElement',
      button: 'HTMLButtonElement', fieldset: 'HTMLFieldSetElement', output: 'HTMLOutputElement', object: 'HTMLObjectElement' };
    var TEXT_TYPES = /^(text|search|url|tel|email|password)$/;
    var DATE_TYPES = /^(date|month|week|time|datetime-local)$/;
    var READONLY_TYPES = /^(text|search|url|tel|email|password|date|month|week|time|datetime-local|number)$/;
    var REQUIRED_TYPES = /^(text|search|url|tel|email|password|date|month|week|time|datetime-local|number|checkbox|radio|file)$/;
    var EMAIL = /^[a-zA-Z0-9.!#$%&'*+\/=?^_`{|}~-]+@[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?(?:\.[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?)*$/;
    var NUMBER = /^-?(?:[0-9]+(?:\.[0-9]+)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?$/;

    function local(el) { return el.localName; }
    function attr(el, name) { return el.getAttribute(name); }
    function nonNegative(v) {
      var m = v === null ? null : /^[ \t\n\f\r]*(?:\+?|-(?=0+(?:[^0-9]|$)))([0-9]+)/.exec(v);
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
        // A pattern that is no expression by itself is passed over, also when it would be one inside the group.
        try { new RegExp(source, 'v'); re = new RegExp('^(?:' + source + ')$', 'v'); } catch (e) { re = null; }
        MAP_SET(PATTERNS, source, re);
      }
      return re;
    }
    function inDatalist(el) { return el.closest('datalist') !== null; }
    function inputType(el) { return local(el) === 'input' ? el.type : ''; }
    // The flags a form-associated custom element gave itself, as bits in ValidityState's order; -1 for another element.
    function internalBits(el) { return native.internalsFlags(el); }
    // Whether an element is a candidate for constraint validation.
    function candidate(el) {
      var name = local(el), type;
      if (internalBits(el) >= 0) return !(native.controlDisabled(el) || inDatalist(el) || el.hasAttribute('readonly'));
      if (name === 'fieldset' || name === 'output' || name === 'object') return false;
      if (native.controlDisabled(el) || inDatalist(el)) return false;
      if (name === 'input') {
        type = el.type;
        if (type === 'hidden' || type === 'reset' || type === 'button' || type === 'image') return false;
        if (el.hasAttribute('readonly')) return false;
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
      if (name === '') return false;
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
      var name = local(el), type = inputType(el), v, n, lo, hi, max, min, re, bits = internalBits(el), k, bit = 1;
      // A form-associated custom element's flags are the ones it gave.
      if (bits >= 0) {
        for (k in f) { f[k] = (bits & bit) !== 0; bit <<= 1; }
        return f;
      }
      f.customError = customOf(el) !== '';
      if (name === 'select') {
        f.valueMissing = selectMissing(el);
        return f;
      }
      if (name !== 'input' && name !== 'textarea') return f;
      v = el.value;
      if (name === 'input' && type === 'email') v = v.replace(/[\n\r]/g, '').replace(/^[ \t\n\f\r]+|[ \t\n\f\r]+$/g, '');
      // A radio button is missing when any button of its group is required and none is checked.
      if (type === 'radio') f.valueMissing = radioGroupMissing(el);
      else if (el.hasAttribute('required')) {
        if (type === 'checkbox') f.valueMissing = !el.checked;
        else if (type === 'file') f.valueMissing = v === '';
        else if (name === 'textarea' || REQUIRED_TYPES.test(type)) f.valueMissing = v === '' && mutable(el);
      }
      if (name === 'textarea' || TEXT_TYPES.test(type)) {
        if (v !== '' && native.controlUserEdited(el)) {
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
      // A number field whose typed text is not a number has the empty value and bad input, and so has a date input filled in part.
      if (v === '') { f.badInput = type === 'number' ? native.controlText(el) !== '' : native.controlDatetimePartial(el); return f; }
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
      // Whether the value is between steps is decided where stepUp() decides it.
      f.stepMismatch = native.controlStepMismatch(el);
      return f;
    }
    function valid(el) {
      var f = flags(el), k;
      for (k in f) if (f[k]) return false;
      return true;
    }
    function message(el) {
      var f, type = inputType(el), v, custom;
      // A form-associated custom element keeps its message whether or not it is validated.
      if (internalBits(el) >= 0) {
        custom = native.shared.customValidity(el);
        return custom === undefined ? '' : custom.message;
      }
      if (!candidate(el)) return '';
      f = flags(el);
      if (f.customError) return customOf(el);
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
    // Checks that a member's receiver is a listed control, of whichever window.
    function control(el, op) {
      var name = null;
      try { if (ELEMENT_NAMESPACE(el) === EDIT_NS_HTML) name = ELEMENT_LOCAL_NAME(el); } catch (e) { /* no element */ }
      if (CONTROLS[name] === undefined) throw new TypeError("Failed to execute '" + op + "': Illegal invocation");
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
    Object.keys(CONTROLS).forEach(function (key) {
      var name = CONTROLS[key];
      var P = g[name] && g[name].prototype;
      if (!P || 'validity' in P) return;
      OBJECT_DEFINE_PROPERTY(P, 'validity', {
        get: function () { return stateOf(control(this, 'validity')); },
        configurable: true, enumerable: true
      });
      OBJECT_DEFINE_PROPERTY(P, 'willValidate', { get: function () { return candidate(control(this, 'willValidate')); }, configurable: true, enumerable: true });
      OBJECT_DEFINE_PROPERTY(P, 'validationMessage', { get: function () { return message(control(this, 'validationMessage')); }, configurable: true, enumerable: true });
      def(P, 'checkValidity', function checkValidity() { return check(control(this, 'checkValidity'))[0]; });
      def(P, 'reportValidity', function reportValidity() {
        var r = check(control(this, 'reportValidity'));
        if (r[1]) report([this]);
        return r[0];
      });
      def(P, 'setCustomValidity', function setCustomValidity(error) {
        control(this, 'setCustomValidity');
        if (arguments.length < 1)
          throw new TypeError("Failed to execute 'setCustomValidity' on '" + name + "': 1 argument required, but only 0 present.");
        var text = String(error);
        native.controlSetCustomError(this, text !== '');
        WEAK_MAP_SET(REGISTRY, this, { __proto__: null, customValidity: text });
      });
    });
    // A form's controls that do not satisfy their constraints are all found, in tree order, before any invalid is fired at them; whether there
    // were none, and those whose invalid was not canceled.
    function formInvalid(form) {
      var list = FORM_ELEMENTS(form), bad = [], unhandled = [], i, el;
      for (i = 0; i < list.length; i++) {
        el = list[i];
        if (/^(fieldset|output|object)$/.test(local(el))) continue;
        if (candidate(el) && !valid(el)) bad[bad.length] = el;
      }
      for (i = 0; i < bad.length; i++)
        if (native.fire(bad[i], new SAFE_EVENT('invalid', { __proto__: null, cancelable: true }), 'invalid')) unhandled[unhandled.length] = bad[i];
      return { __proto__: null, ok: bad.length === 0, unhandled: unhandled };
    }
    // Reports the first of the controls that takes the focus: brings it into view and shows its message by it (one that is not drawn takes none).
    function report(list) {
      var i, at, to, custom;
      for (i = 0; i < list.length; i++) {
        // A form-associated custom element reports at the anchor it gave, when it gave one.
        to = list[i];
        if (internalBits(to) >= 0) {
          custom = native.shared.customValidity(to);
          if (custom !== undefined && custom.anchor !== null) to = custom.anchor;
        }
        try { to.focus(); } catch (e) { /* An element that cannot take the focus is passed over. */ }
        at = native.focused();
        if (at === undefined || at === list[i] || at === to) {
          try { to.scrollIntoView({ __proto__: null, block: 'nearest', inline: 'nearest' }); } catch (e) { /* Nothing to scroll. */ }
          // The message is shown by the control.
          native.showValidation(to, message(list[i]));
          return;
        }
      }
    }
    // What ElementInternals asks of the validation of its element.
    function stateOf(el) {
      var s = WEAK_MAP_GET(STATE, el);
      if (s === undefined) { s = new ValidityState(TOKEN, el); WEAK_MAP_SET(STATE, el, s); }
      return s;
    }
    native.shared.validation = { __proto__: null, state: stateOf, willValidate: candidate, message: message,
      check: function (el) { return check(el)[0]; },
      report: function (el) {
        var r = check(el);
        if (r[1]) report([el]);
        return r[0];
      } };
    if (g.HTMLFormElement && !('checkValidity' in g.HTMLFormElement.prototype)) {
      var FORM_ELEMENTS = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.HTMLFormElement.prototype, 'elements').get);
      def(g.HTMLFormElement.prototype, 'checkValidity', function checkValidity() { return formInvalid(this).ok; });
      def(g.HTMLFormElement.prototype, 'reportValidity', function reportValidity() {
        var r = formInvalid(this);
        report(r.unhandled);
        return r.ok;
      });
      // A submission the user or requestSubmit() asked for checks the form before its submit event and reports the first invalid control.
      native.setFormValidator(function (form) {
        var r = formInvalid(form);
        if (r.ok) return true;
        report(r.unhandled);
        return false;
      });
    }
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
      bool(I, 'webkitdirectory', 'webkitdirectory');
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
