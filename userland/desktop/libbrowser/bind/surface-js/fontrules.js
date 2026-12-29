// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The members of CSSFontPaletteValuesRule and CSSFontFeatureValuesRule, and the maps of the feature values.  The prelude's
  // CSSOM code reads a sheet's text into a rule object of the interface's prototype and keeps what the rule shows in it: a
  // palette rule's descriptors in _palette, a feature rule's families in _prelude and its six blocks, lists of [name,
  // numbers], in _features.  A change of a feature rule writes the rule back to its sheet with _commit.  The source names no
  // global and calls no method of a built-in prototype (the page may have changed them).
  var call = host.call;
  var maps = host.registry(new host.WeakMap());
  var records = host.registry(new host.WeakMap());

  // The rule a member of an interface runs on; anything else is refused.
  function need(receiver, kind) {
    if (receiver === null || typeof receiver !== 'object' || receiver._kind !== kind) throw new host.TypeError('Illegal invocation');
    return receiver;
  }

  function palette(receiver) {
    return need(receiver, 'font-palette-values');
  }

  function features(receiver) {
    return need(receiver, 'font-feature-values');
  }

  function recordOf(map) {
    var record = call(host.weakMapGet, records, map);
    if (record === undefined) throw new host.TypeError('Illegal invocation');
    return record;
  }

  function indexOf(list, name) {
    var i;
    for (i = 0; i < list.length; i++) if (list[i][0] === name) return i;
    return -1;
  }

  function copy(values) {
    var out = [], i;
    for (i = 0; i < values.length; i++) out[i] = values[i];
    return out;
  }

  // An iterator over a map's entries as they are when each is asked for; pick makes the value of one entry.
  function iterate(map, pick) {
    var list = recordOf(map).list, at = 0, done = false, iterator;
    iterator = {
      next: function () {
        if (done || at >= list.length) {
          done = true;
          return { value: undefined, done: true };
        }
        return { value: pick(list[at++]), done: false };
      }
    };
    iterator[host.symbolIterator] = function () { return this; };
    return iterator;
  }

  function pickEntry(entry) { return [entry[0], copy(entry[1])]; }
  function pickKey(entry) { return entry[0]; }
  function pickValue(entry) { return copy(entry[1]); }

  // The prototype of the maps, which are no name of the global object.
  var mapPrototype = {
    get size() { return recordOf(this).list.length; },
    get(name) {
      var list = recordOf(this).list, i = indexOf(list, '' + name);
      return i < 0 ? undefined : copy(list[i][1]);
    },
    has(name) {
      return indexOf(recordOf(this).list, '' + name) >= 0;
    },
    set(name, value) {
      var record = recordOf(this), list = record.list, values = [], v, i;
      var prefix = "Failed to execute 'set' on 'CSSFontFeatureValuesMap': ";
      if (arguments.length < 2) throw new host.TypeError(prefix + '2 arguments required, but only ' + arguments.length + ' present.');
      name = '' + name;
      if (value !== null && (typeof value === 'object' || typeof value === 'function') && typeof value[host.symbolIterator] === 'function') {
        for (v of value) values[values.length] = v >>> 0;
      } else {
        values[0] = value >>> 0;
      }
      if (values.length === 0) throw new host.TypeError(prefix + 'The sequence must not be empty.');
      i = indexOf(list, name);
      list[i < 0 ? list.length : i] = [name, values];
      record.rule._commit();
    },
    delete(name) {
      var record = recordOf(this), list = record.list, i = indexOf(list, '' + name);
      if (i < 0) return false;
      for (; i < list.length - 1; i++) list[i] = list[i + 1];
      list.length = list.length - 1;
      record.rule._commit();
      return true;
    },
    clear() {
      var record = recordOf(this);
      record.list.length = 0;
      record.rule._commit();
    },
    entries() { return iterate(this, pickEntry); },
    keys() { return iterate(this, pickKey); },
    values() { return iterate(this, pickValue); },
    forEach(callback) {
      var list = recordOf(this).list, thisArg = arguments[1], i;
      if (typeof callback !== 'function') throw new host.TypeError("Failed to execute 'forEach' on 'CSSFontFeatureValuesMap': The callback provided as parameter 1 is not a function.");
      for (i = 0; i < list.length; i++) call(callback, thisArg, copy(list[i][1]), list[i][0], this);
    }
  };
  host.defineProperty(mapPrototype, host.symbolIterator, { value: mapPrototype.entries, writable: true, configurable: true });
  host.defineProperty(mapPrototype, host.symbolToStringTag, { value: 'CSSFontFeatureValuesMap', configurable: true });

  // The map of one block of a rule, the same object every time.
  function mapOf(receiver, block) {
    var rule = features(receiver), made = call(host.weakMapGet, maps, rule), map;
    if (made === undefined) {
      made = [];
      call(host.weakMapSet, maps, rule, made);
    }
    map = made[block];
    if (map === undefined) {
      map = made[block] = host.create(mapPrototype);
      call(host.weakMapSet, records, map, { rule: rule, list: rule._features[block] });
    }
    return map;
  }

  // Whether a text can be a rule's families: it must not end the prelude or take the rule's block into itself.
  function preludeText(text) {
    var i, c, quote = '', empty = true;
    for (i = 0; i < text.length; i++) {
      c = text[i];
      if (c === '\\') { i++; empty = false; continue; }
      if (quote !== '') {
        if (c === quote) quote = '';
        continue;
      }
      if (c === '"' || c === "'") quote = c;
      else if (c === '{' || c === '}' || c === ';') return false;
      if (c !== ' ' && c !== '\t' && c !== '\n' && c !== '\r' && c !== '\f') empty = false;
    }
    return quote === '' && !empty;
  }

  return {
    CSSFontPaletteValuesRule: {
      get_name(receiver) { return palette(receiver)._prelude; },
      get_fontFamily(receiver) { return palette(receiver)._palette['font-family']; },
      get_basePalette(receiver) { return palette(receiver)._palette['base-palette']; },
      get_overrideColors(receiver) { return palette(receiver)._palette['override-colors']; }
    },
    CSSFontFeatureValuesRule: {
      get_fontFamily(receiver) { return features(receiver)._prelude; },
      set_fontFamily(receiver, value) {
        var rule = features(receiver), old = rule._prelude;
        value = '' + value;
        if (!preludeText(value)) return;
        rule._prelude = value;
        if (!rule._commit()) rule._prelude = old;
      },
      get_annotation(receiver) { return mapOf(receiver, 0); },
      get_ornaments(receiver) { return mapOf(receiver, 1); },
      get_stylistic(receiver) { return mapOf(receiver, 2); },
      get_swash(receiver) { return mapOf(receiver, 3); },
      get_characterVariant(receiver) { return mapOf(receiver, 4); },
      get_styleset(receiver) { return mapOf(receiver, 5); }
    }
  };
})
