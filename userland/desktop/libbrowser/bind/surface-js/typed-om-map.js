// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // StylePropertyMap and StylePropertyMapReadOnly of CSS Typed OM: the declarations of an element's style attribute
  // or of a style rule, read and written as values, and an element's computed values, only read.  A map is a record of the group "typed-om" that keeps its source,
  // the functions that read and write the declarations; the values it reads are made by the group "typed-om-reify"
  // from the declarations' text.  The maps of elements and rules, and the iterators, are kept in this group's own
  // WeakMap, which the frames that share a heap share.  Like the other groups, it names no global and calls no method
  // of a built-in prototype.
  var core = host.internals('typed-om');
  var reading = host.internals('typed-om-reify');
  var rec = core.rec;
  var make = core.make;
  var prefix = core.prefix;
  var refuse = core.refuse;
  var count = core.count;
  var call = host.call;
  var create = host.create;
  var defineProperty = host.defineProperty;
  var getOwn = host.getOwnPropertyDescriptor;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var lower = host.lower;
  var inlineGet = host.inlineGet;
  var inlineSet = host.inlineSet;
  var inlineRemove = host.inlineRemove;
  var inlineNames = host.inlineNames;
  var computedGet = host.computedGet;
  var computedNames = host.computedNames;
  var reify = reading.reify;
  var parseProperty = reading.parseProperty;
  var takesNumber = reading.takesNumber;
  var kept = host.registry(new host.WeakMap());

  // The groups asked for when first used.
  var styles = null;
  var transforms = null;

  // The kinds of records it looks at, with the values the group "typed-om" gives them.
  var UNIT = 1;
  var NUMERIC = 255;
  var KEYWORD = 512;
  var UNPARSED = 2048;
  var IMAGE = 4096;
  var OPAQUE = 8192;
  var POSITION = 16384;
  var TRANSFORM = 65536;
  var MAP = 131072;

  // The keywords every property takes.
  var wide = { __proto__: null, inherit: true, initial: true, unset: true, revert: true, 'revert-layer': true };

  // ---- The sources.

  // The source of an element's style attribute.
  function inlineSource(element) {
    return {
      __proto__: null,
      get: function (name) { return inlineGet(element, name); },
      set: function (name, text) { inlineSet(element, name, text); },
      remove: function (name) { inlineRemove(element, name); },
      names: function () { return inlineNames(element); },
      done: function () { }
    };
  }
  // The source of a style rule's declarations: the element that holds them, asked for each time, and the rule that
  // writes them back to its sheet after a write.
  function ruleSource(rule, scratchOf) {
    return {
      __proto__: null,
      get: function (name) { return inlineGet(scratchOf(rule), name); },
      set: function (name, text) { inlineSet(scratchOf(rule), name, text); },
      remove: function (name) { inlineRemove(scratchOf(rule), name); },
      names: function () { return inlineNames(scratchOf(rule)); },
      done: function () { rule._commit(); }
    };
  }
  // The source of an element's computed values, which is only read.
  function computedSource(element) {
    return {
      __proto__: null,
      get: function (name) { return computedGet(element, name); },
      names: function () { return known(computedNames(element)); }
    };
  }
  // The names a map takes: the computed style lists a few names (of the old mask positions) that no map reads.
  function known(names) {
    var out = [], i;
    for (i = 0; i < names.length; i++)
      if (typeof parseProperty(names[i], 'initial') === 'object') out[out.length] = names[i];
    return out;
  }
  // A new map with the source.
  function newMap(interfaceName, source, writable) {
    return make(interfaceName, { __proto__: null, kind: MAP, source: source, writable: writable });
  }
  // The maps kept for an element: the one of its style attribute and the one of its computed values.
  function mapsOf(element) {
    var maps = call(weakMapGet, kept, element);
    if (maps === undefined) {
      maps = { __proto__: null, inline: undefined, computed: undefined };
      call(weakMapSet, kept, element, maps);
    }
    return maps;
  }

  // ---- The receivers and the names.

  function need(receiver) {
    var record = rec(receiver);
    if (record === undefined || record.kind !== MAP) throw new TypeError('Illegal invocation');
    return record;
  }
  function needWritable(receiver) {
    var record = need(receiver);
    if (!record.writable) throw new TypeError('Illegal invocation');
    return record;
  }
  // What the engine says of a property's name (its spelling, and whether it is custom, a list or a shorthand), with
  // the refusal of a name that is no property's.  "initial" is a value every property takes.
  function property(given, member, owner, why) {
    var name = `${given}`, info = parseProperty(name, 'initial');
    if (typeof info !== 'object') refuse(member, owner, `${why}: ${name}`);
    return info;
  }

  // ---- Reading.

  // The declared text of a property, or undefined when it is not declared.
  function declaredText(source, info) {
    var text = source.get(info.name);
    return info.shorthand && text === '' ? undefined : text;
  }
  // The values of a property's declaration, or an empty array.
  function valuesOf(source, info) {
    var text = declaredText(source, info), values;
    if (text === undefined) return [];
    values = reify(info.name, text);
    // A declaration that the values' reader does not take keeps its text.
    if (typeof values !== 'object')
      values = [make('CSSStyleValue', { __proto__: null, kind: OPAQUE, property: info.name, text: text })];
    return values;
  }
  // The values of a declared property by its name, as the iterators give them.
  function entry(source, name) {
    return valuesOf(source, parseProperty(name, 'initial'));
  }

  // ---- The iterators.

  var iteratorPrototype = null;

  function iterator(source, what) {
    var object;
    if (iteratorPrototype === null) {
      iteratorPrototype = create(host.iteratorPrototype);
      defineProperty(iteratorPrototype, 'next', { __proto__: null, value: ({ next() { return step(this); } }).next,
        writable: true, enumerable: true, configurable: true });
      defineProperty(iteratorPrototype, host.symbolToStringTag,
        { __proto__: null, value: 'StylePropertyMapReadOnly Iterator', configurable: true });
    }
    object = create(iteratorPrototype);
    // The names are those at this call; a later write does not change what is walked.
    call(weakMapSet, kept, object, { __proto__: null, source: source, what: what, names: source.names(), next: 0 });
    return object;
  }
  function step(receiver) {
    var state = call(weakMapGet, kept, receiver), name, value;
    if (state === undefined || state.names === undefined) throw new TypeError('Illegal invocation');
    if (state.next >= state.names.length) return { value: undefined, done: true };
    name = state.names[state.next++];
    if (state.what === 'keys') value = name;
    else if (state.what === 'values') value = entry(state.source, name);
    else value = [name, entry(state.source, name)];
    return { value: value, done: false };
  }

  // ---- Writing.

  // The text a value is written with, whatever property it goes to.
  function exactText(value, record) {
    var kind = record.kind;
    if (kind & NUMERIC) return core.text(value, 0, true);
    if (kind === IMAGE || kind === OPAQUE) return record.text;
    if (kind === KEYWORD || kind === UNPARSED) {
      if (styles === null) styles = host.internals('typed-om-style');
      return styles.text(value, true);
    }
    if (transforms === null) transforms = host.internals('typed-om-transform');
    return transforms.text(value, true);
  }
  // The groups of the values that a property's text reads as: every numeric value is one.
  function groupOf(kind) {
    return kind & NUMERIC ? NUMERIC : kind;
  }
  // The text of one value for a property, or null when the property does not take it.  "alone" says that it is the
  // only value written.
  function written(info, value, alone) {
    var record = rec(value), text, taken, parsed, kind;
    if (record === undefined || !(record.kind & (NUMERIC | KEYWORD | UNPARSED | IMAGE | OPAQUE | POSITION | TRANSFORM))) {
      // Any other value is a string.
      parsed = parseProperty(info.name, `${value}`);
      return typeof parsed === 'object' ? parsed.text : null;
    }
    kind = record.kind;
    if (kind === UNPARSED) {
      if (!alone || info.shorthand) return null;
      parsed = parseProperty(info.name, exactText(value, record));
      return typeof parsed === 'object' ? parsed.text : null;
    }
    if (info.custom) return null;
    if (kind === OPAQUE) return record.property === info.name ? record.text : null;
    if (info.shorthand) return kind === KEYWORD && wide[lower(record.value)] ? lower(record.value) : null;
    if (kind === UNIT && record.unit === 'number' && record.value === 0 && !takesNumber(info.name)) return null;
    text = exactText(value, record);
    // A keyword is written in lower case unless it is a name read with its spelling.
    if (kind === KEYWORD && record.exactName !== true) text = lower(text);
    taken = reify(info.name, text);
    // A number outside the property's range goes into calc(), which the property takes.
    if (typeof taken !== 'object' && kind === UNIT) {
      text = `calc(${text})`;
      taken = reify(info.name, text);
    }
    if (typeof taken !== 'object' || taken.length !== 1 || groupOf(rec(taken[0]).kind) !== groupOf(kind)) return null;
    return text;
  }
  // The text of the values from args[from] on, all checked before anything is written.
  function joinedText(info, args, from, member) {
    var out = '', i, text;
    if (args.length <= from || (!info.list && args.length > from + 1))
      refuse(member, 'StylePropertyMap', 'Invalid type for property');
    for (i = from; i < args.length; i++) {
      text = written(info, args[i], args.length === from + 1);
      if (text === null) refuse(member, 'StylePropertyMap', 'Invalid type for property');
      out = i === from ? text : `${out}, ${text}`;
    }
    return out;
  }

  return {
    __proto__: null,
    // The map of an element's style attribute, which the accessor attributeStyleMap gives.
    attributeMap: function (element) {
      var maps = mapsOf(element);
      if (maps.inline === undefined) maps.inline = newMap('StylePropertyMap', inlineSource(element), true);
      return maps.inline;
    },
    // The map of an element's computed values, which computedStyleMap() gives.
    computedMap: function (element) {
      var maps = mapsOf(element);
      if (maps.computed === undefined)
        maps.computed = newMap('StylePropertyMapReadOnly', computedSource(element), false);
      return maps.computed;
    },
    // The map of a style rule, which its attribute styleMap gives.  Only a rule that writes back to its sheet has
    // one, which is seen before anything is asked of the rule.
    ruleMap: function (rule, scratchOf) {
      if (getOwn(rule, '_commit') === undefined) throw new TypeError('Illegal invocation');
      var map = call(weakMapGet, kept, rule);
      if (map === undefined) {
        map = newMap('StylePropertyMap', ruleSource(rule, scratchOf), true);
        call(weakMapSet, kept, rule, map);
      }
      return map;
    },
    StylePropertyMapReadOnly: {
      __proto__: null,
      get_size: function (receiver) {
        return need(receiver).source.names().length;
      },
      get: function (receiver, given) {
        var record = need(receiver);
        if (arguments.length < 2) refuse('get', 'StylePropertyMapReadOnly', count(1, 0));
        var values = valuesOf(record.source, property(given, 'get', 'StylePropertyMapReadOnly', 'Invalid propertyName'));
        return values.length === 0 ? undefined : values[0];
      },
      getAll: function (receiver, given) {
        var record = need(receiver);
        if (arguments.length < 2) refuse('getAll', 'StylePropertyMapReadOnly', count(1, 0));
        return valuesOf(record.source, property(given, 'getAll', 'StylePropertyMapReadOnly', 'Invalid propertyName'));
      },
      has: function (receiver, given) {
        var record = need(receiver);
        if (arguments.length < 2) refuse('has', 'StylePropertyMapReadOnly', count(1, 0));
        var info = property(given, 'has', 'StylePropertyMapReadOnly', 'Invalid propertyName');
        return declaredText(record.source, info) !== undefined;
      },
      entries: function (receiver) {
        return iterator(need(receiver).source, 'entries');
      },
      keys: function (receiver) {
        return iterator(need(receiver).source, 'keys');
      },
      values: function (receiver) {
        return iterator(need(receiver).source, 'values');
      },
      forEach: function (receiver, callback, thisArg) {
        var source = need(receiver).source, names, i;
        if (arguments.length < 2) refuse('forEach', 'StylePropertyMapReadOnly', count(1, 0));
        if (typeof callback !== 'function')
          throw new TypeError(`${prefix('forEach', 'StylePropertyMapReadOnly')}parameter 1 is not of type 'Function'.`);
        names = source.names();
        for (i = 0; i < names.length; i++) call(callback, thisArg, entry(source, names[i]), names[i], receiver);
      }
    },
    StylePropertyMap: {
      __proto__: null,
      set: function (receiver, given) {
        var record = needWritable(receiver);
        if (arguments.length < 2) refuse('set', 'StylePropertyMap', count(1, 0));
        var info = property(given, 'set', 'StylePropertyMap', 'Invalid propertyName');
        var text = joinedText(info, arguments, 2, 'set');
        record.source.set(info.name, text);
        record.source.done();
      },
      append: function (receiver, given) {
        var record = needWritable(receiver);
        if (arguments.length < 2) refuse('append', 'StylePropertyMap', count(1, 0));
        var info = property(given, 'append', 'StylePropertyMap', 'Invalid propertyName');
        if (info.custom || !info.list) refuse('append', 'StylePropertyMap', 'Property does not support multiple values');
        var text = joinedText(info, arguments, 2, 'append'), old = declaredText(record.source, info);
        record.source.set(info.name, old === undefined || old === '' ? text : `${old}, ${text}`);
        record.source.done();
      },
      delete: function (receiver, given) {
        var record = needWritable(receiver);
        if (arguments.length < 2) refuse('delete', 'StylePropertyMap', count(1, 0));
        var info = property(given, 'delete', 'StylePropertyMap', 'Invalid property name');
        record.source.remove(info.name);
        record.source.done();
      },
      clear: function (receiver) {
        var record = needWritable(receiver), names = record.source.names(), i;
        for (i = 0; i < names.length; i++) record.source.remove(names[i]);
        record.source.done();
      }
    }
  };
})
