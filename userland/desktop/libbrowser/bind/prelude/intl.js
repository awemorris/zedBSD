// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Intl (the formats of the page's locale, without locale data)
  if (!g.Intl) {
    var Intl_ = {};
    var defaultLocale = native.language();
    var locales = function (l) { return Array.isArray(l) ? (l[0] || defaultLocale) : (l || defaultLocale); };
    var systemZone;
    // The zone Date follows: the system's IANA identifier, else one made from the offset (Etc/GMT-9 is UTC+9).
    function localZone() {
      if (systemZone === undefined) {
        var off = new Date().getTimezoneOffset();
        systemZone = native.timeZone() || (off === 0 ? 'UTC' : off % 60 === 0 ? 'Etc/GMT' + (off > 0 ? '+' : '-') + Math.abs(off / 60) : 'UTC');
      }
      return systemZone;
    }
    function intlType(name, init, methods) {
      var C = function (l, o) {
        if (!(this instanceof C)) return new C(l, o);
        hidden(this, '_l', locales(l));
        hidden(this, '_o', o || {});
        if (init) REFLECT_APPLY(init, this, []);
      };
      OBJECT_DEFINE_PROPERTY(C, 'name', { __proto__: null, value: name });
      Object.keys(methods).forEach(function (k) { hidden(C.prototype, k, methods[k]); });
      hidden(C, 'supportedLocalesOf', function (l) { return Array.isArray(l) ? l : [l]; });
      return C;
    }
    var DateTimeFormat = intlType('DateTimeFormat', null, {
      format: function (d) { d = d === undefined ? new Date() : new Date(d); return this._o.timeStyle || this._o.hour ? d.toLocaleString() : d.toLocaleDateString(); },
      formatToParts: function (d) { return [{ type: 'literal', value: this.format(d) }]; },
      resolvedOptions: function () { return { locale: this._l, calendar: 'gregory', numberingSystem: 'latn', timeZone: this._o.timeZone !== undefined ? String(this._o.timeZone) : localZone() }; }
    });
    var NumberFormat = intlType('NumberFormat', null, {
      format: function (n) { return Number(n).toLocaleString(this._l, this._o); },
      formatToParts: function (n) { return [{ type: 'integer', value: this.format(n) }]; },
      resolvedOptions: function () { return { locale: this._l, numberingSystem: 'latn', style: this._o.style || 'decimal' }; }
    });
    var Collator = intlType('Collator', null, {
      compare: function (a, b) { return String(a).localeCompare(String(b)); },
      resolvedOptions: function () { return { locale: this._l, usage: 'sort', sensitivity: 'variant' }; }
    });
    var PluralRules = intlType('PluralRules', null, {
      select: function (n) { return n === 1 ? 'one' : 'other'; },
      resolvedOptions: function () { return { locale: this._l }; }
    });
    var RelativeTimeFormat = intlType('RelativeTimeFormat', null, { format: function (v, unit) { return v + ' ' + unit; } });
    var ListFormat = intlType('ListFormat', null, { format: function (list) { return Array.from(list).join(', '); } });
    var Segmenter = intlType('Segmenter', null, {
      segment: function (s) { s = String(s); return Array.from(s).map(function (c, i) { return { segment: c, index: i, input: s }; }); }
    });
    [['DateTimeFormat', DateTimeFormat], ['NumberFormat', NumberFormat], ['Collator', Collator], ['PluralRules', PluralRules],
      ['RelativeTimeFormat', RelativeTimeFormat], ['ListFormat', ListFormat], ['Segmenter', Segmenter]].forEach(function (p) {
      hidden(Intl_, p[0], p[1]);
    });
    hidden(Intl_, 'getCanonicalLocales', function (l) { return l === undefined ? [] : Array.isArray(l) ? l : [l]; });
    hidden(Intl_, 'supportedValuesOf', function () { return []; });
    Object.defineProperty(Intl_, Symbol.toStringTag, { value: 'Intl', configurable: true });
    hidden(g, 'Intl', Intl_);
  }

