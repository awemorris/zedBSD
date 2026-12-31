// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The implementation of the numeric values of CSS Typed OM Level 1 (CSSStyleValue, CSSNumericValue, CSSUnitValue,
  // the CSSMath values and CSSNumericArray): one object of functions by interface and member, each taking the receiver
  // first (a static one takes the arguments only, and construct takes the new object).  Parsing is in the group
  // "typed-om-parse", which builds on the functions this one keeps in internals.  A value's state is a record of
  // plain data in a WeakMap, which the page never sees; the frames that share a heap share it, so a record holds no
  // function.  The source names no global (the page may have replaced them) and calls no method of a built-in prototype
  // (the page may have changed them): the engine's functions come in with host.  A list is grown with append, so that
  // no setter a page put on Array.prototype is reached.
  var call = host.call;
  var append = host.append;
  var create = host.create;
  var defineProperty = host.defineProperty;
  var getOwn = host.getOwnPropertyDescriptor;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var RangeError = host.RangeError;
  var Proxy = host.Proxy;
  var reflectGet = host.reflectGet;
  var reflectSet = host.reflectSet;
  var reflectHas = host.reflectHas;
  var ownKeys = host.reflectOwnKeys;
  var reflectDefineProperty = host.reflectDefineProperty;
  var reflectDeleteProperty = host.reflectDeleteProperty;
  var symbolIterator = host.symbolIterator;
  var records = host.registry(new host.WeakMap());
  var prototypes = { __proto__: null };
  var PI = 3.141592653589793;

  // The kinds of records, one bit each, so that a member names the ones it takes.  The other groups write the same
  // values for the kinds they build or take; each names only the ones it uses.  All of them:
  //   1 unit, 2 sum, 4 product, 8 negate, 16 invert, 32 min, 64 max, 128 clamp, 256 numeric array, 512 keyword,
  //   1024 variable reference, 2048 unparsed, 4096 image, 8192 opaque (a value only its text stands for),
  //   16384 position, 32768 transform component, 65536 transform value, 131072 style property map.
  var UNIT = 1;
  var SUM = 2;
  var PRODUCT = 4;
  var NEGATE = 8;
  var INVERT = 16;
  var MIN = 32;
  var MAX = 64;
  var CLAMP = 128;
  var ARRAY = 256;
  var KEYWORD = 512;
  var UNPARSED = 2048;
  var IMAGE = 4096;
  var OPAQUE = 8192;
  var POSITION = 16384;
  var TRANSFORM = 65536;
  var NUMERIC = 255;
  var MATH = 254;
  // The kinds that are CSSStyleValue (a variable reference and a transform component are not).
  var STYLE = NUMERIC | KEYWORD | UNPARSED | IMAGE | OPAQUE | POSITION | TRANSFORM;

  // The groups toString hands other values to, each asked for when a value of its kind is first written.
  var styles = null;
  var transforms = null;

  var names = { __proto__: null, 2: 'CSSMathSum', 4: 'CSSMathProduct', 8: 'CSSMathNegate', 16: 'CSSMathInvert',
    32: 'CSSMathMin', 64: 'CSSMathMax', 128: 'CSSMathClamp' };
  var operators = { __proto__: null, 2: 'sum', 4: 'product', 8: 'negate', 16: 'invert', 32: 'min', 64: 'max', 128: 'clamp' };

  // Where a math value's text stands: by itself, inside another one, or as an argument of min, max and clamp.
  var TOP = 0;
  var NESTED = 1;
  var ARGUMENT = 2;

  // The units: the base type (null for a number), the canonical unit and the factor to it.
  var units = { __proto__: null };
  function unit(name, type, to, factor) {
    units[name] = { __proto__: null, type: type, to: to, factor: factor };
  }
  function relative(name) {
    unit(name, 'length', name, 1);
  }
  unit('number', null, 'number', 1);
  unit('percent', 'percent', 'percent', 1);
  unit('fr', 'flex', 'fr', 1);
  unit('px', 'length', 'px', 1);
  unit('cm', 'length', 'px', 96 / 2.54);
  unit('mm', 'length', 'px', 96 / 2.54 / 10);
  unit('q', 'length', 'px', 96 / 2.54 / 40);
  unit('in', 'length', 'px', 96);
  unit('pc', 'length', 'px', 16);
  unit('pt', 'length', 'px', 96 / 72);
  unit('deg', 'angle', 'deg', 1);
  unit('grad', 'angle', 'deg', 0.9);
  unit('rad', 'angle', 'deg', 180 / PI);
  unit('turn', 'angle', 'deg', 360);
  unit('s', 'time', 's', 1);
  unit('ms', 'time', 's', 0.001);
  unit('hz', 'frequency', 'hz', 1);
  unit('khz', 'frequency', 'hz', 1000);
  unit('dppx', 'resolution', 'dppx', 1);
  unit('x', 'resolution', 'dppx', 1);
  unit('dpi', 'resolution', 'dppx', 1 / 96);
  unit('dpcm', 'resolution', 'dppx', 2.54 / 96);
  (function () {
    var fonts = ['em', 'ex', 'ch', 'cap', 'ic', 'lh'];
    var views = ['vw', 'vh', 'vi', 'vb', 'vmin', 'vmax'];
    var prefixes = ['', 's', 'l', 'd'];
    var containers = ['cqw', 'cqh', 'cqi', 'cqb', 'cqmin', 'cqmax'];
    var i, j;
    for (i = 0; i < 6; i++) {
      relative(fonts[i]);
      relative(`r${fonts[i]}`);
      relative(containers[i]);
      for (j = 0; j < 4; j++) relative(`${prefixes[j]}${views[i]}`);
    }
  })();

  // The unit a string names ("%" and any case are taken), or null.
  function unitName(text) {
    var name = host.lower(text);
    if (name === '%') name = 'percent';
    return units[name] === undefined ? null : name;
  }

  function define(object, key, value) {
    defineProperty(object, key, { __proto__: null, value: value, writable: true, enumerable: true, configurable: true });
  }
  function joined(a, b) {
    var list = [], i;
    for (i = 0; i < a.length; i++) append(list, a[i]);
    for (i = 0; i < b.length; i++) append(list, b[i]);
    return list;
  }

  function prefix(method, name) {
    return method === null ? `Failed to construct '${name}': ` : `Failed to execute '${method}' on '${name}': `;
  }
  function refuse(method, name, why) {
    throw new TypeError(`${prefix(method, name)}${why}`);
  }
  function count(wanted, given) {
    return `${wanted} argument${wanted === 1 ? '' : 's'} required, but only ${given} present.`;
  }

  // Records and objects.
  function rec(object) {
    return call(weakMapGet, records, object);
  }
  function need(receiver, kinds) {
    var record = rec(receiver);
    if (record === undefined || !(record.kind & kinds)) throw new TypeError('Illegal invocation');
    return record;
  }
  function attach(object, record) {
    call(weakMapSet, records, object, record);
    return object;
  }
  // An object with the interface's prototype and no record.
  function blank(name) {
    var prototype = prototypes[name];
    if (prototype === undefined) prototype = prototypes[name] = host.prototype(name);
    return create(prototype);
  }
  function make(name, record) {
    return attach(blank(name), record);
  }
  function unitValue(value, name) {
    return make('CSSUnitValue', { __proto__: null, kind: UNIT, value: value, unit: name });
  }
  function mathRecord(kind, values, type) {
    return { __proto__: null, kind: kind, values: values, list: null, type: type };
  }
  function mathValue(kind, values, type) {
    return make(names[kind], mathRecord(kind, values, type));
  }

  // The numeric types of values: the power of each base type, and the base type percentages stand for.
  var BASES = ['length', 'angle', 'time', 'frequency', 'resolution', 'flex', 'percent'];
  // The members of type()'s result, in the order a dictionary gives them: by name.
  var ORDER = ['angle', 'flex', 'frequency', 'length', 'percent', 'percentHint', 'resolution', 'time'];
  function newType(from) {
    return from === null ?
      { __proto__: null, hint: null, length: 0, angle: 0, time: 0, frequency: 0, resolution: 0, flex: 0, percent: 0 } :
      { __proto__: null, hint: from.hint, length: from.length, angle: from.angle, time: from.time, frequency: from.frequency,
        resolution: from.resolution, flex: from.flex, percent: from.percent };
  }
  function typeOfUnit(name) {
    var type = newType(null), base = units[name].type;
    if (base !== null) type[base] = 1;
    return type;
  }
  function applyHint(type, hint) {
    if (hint === null) return;
    type[hint] += type.percent;
    type.percent = 0;
    type.hint = hint;
  }
  function sameType(a, b) {
    return a.length === b.length && a.angle === b.angle && a.time === b.time && a.frequency === b.frequency &&
      a.resolution === b.resolution && a.flex === b.flex && a.percent === b.percent;
  }
  // The hint both types take, or undefined when they have two different ones.
  function commonHint(a, b) {
    if (a.hint === null) return b.hint;
    return b.hint === null || b.hint === a.hint ? a.hint : undefined;
  }
  function addTypes(a, b) {
    var hint = commonHint(a, b), x = newType(a), y = newType(b), i, other = false;
    if (hint === undefined) return null;
    applyHint(x, hint);
    applyHint(y, hint);
    if (sameType(x, y)) return x;
    if (x.percent === 0 && y.percent === 0) return null;
    for (i = 0; i < 6; i++) if (x[BASES[i]] !== 0 || y[BASES[i]] !== 0) other = true;
    for (i = 0; other && i < 6; i++) {
      x = newType(a);
      y = newType(b);
      applyHint(x, BASES[i]);
      applyHint(y, BASES[i]);
      if (sameType(x, y)) return x;
    }
    return null;
  }
  function multiplyTypes(a, b) {
    var hint = commonHint(a, b), x = newType(a), y = newType(b), i;
    if (hint === undefined) return null;
    applyHint(x, hint);
    applyHint(y, hint);
    for (i = 0; i < 7; i++) x[BASES[i]] += y[BASES[i]];
    return x;
  }
  function invertType(a) {
    var type = newType(a), i;
    for (i = 0; i < 7; i++) type[BASES[i]] = -type[BASES[i]];
    return type;
  }
  function typeOf(object) {
    var record = rec(object);
    return record.kind === UNIT ? typeOfUnit(record.unit) : record.type;
  }

  // The text of a value.  A shown text writes numbers with six digits; an exact one, which the style engine reads,
  // writes all of them.
  function literal(value, name, exact) {
    var suffix = name === 'number' ? '' : name === 'percent' ? '%' : name;
    if (value - value === 0) return `${exact ? value : host.number(value)}${suffix}`;
    var word = value > 0 ? 'infinity' : value < 0 ? '-infinity' : 'NaN';
    return suffix === '' ? word : `${word} * 1${suffix}`;
  }
  // A term of a sum or product.  An infinity with a unit is itself a product, so the engine reads it in parentheses.
  function operand(object, kind, exact) {
    var record = rec(object), written = text(object, NESTED, exact);
    return exact && kind !== SUM && record.kind === UNIT && record.unit !== 'number' && record.value - record.value !== 0 ?
      `(${written})` : written;
  }
  function text(object, place, exact) {
    var record = rec(object), kind = record.kind, values = record.values, body, item, i;
    if (kind === UNIT) {
      body = literal(record.value, record.unit, exact);
      return exact && place === TOP && record.value - record.value !== 0 ? `calc(${body})` : body;
    }
    if (kind === SUM || kind === PRODUCT) {
      body = operand(values[0], kind, exact);
      for (i = 1; i < values.length; i++) {
        item = rec(values[i]);
        body = item.kind === (kind === SUM ? NEGATE : INVERT) ?
          `${body}${kind === SUM ? ' - ' : ' / '}${operand(item.values[0], kind, exact)}` :
          `${body}${kind === SUM ? ' + ' : ' * '}${operand(values[i], kind, exact)}`;
      }
    } else if (kind === NEGATE) {
      body = `${exact ? '-1 * ' : '-'}${text(values[0], NESTED, exact)}`;
    } else if (kind === INVERT) {
      body = `1 / ${operand(values[0], kind, exact)}`;
    } else {
      body = text(values[0], ARGUMENT, exact);
      for (i = 1; i < values.length; i++) body = `${body}, ${text(values[i], ARGUMENT, exact)}`;
      return `${operators[kind]}(${body})`;
    }
    return place === TOP ? `calc(${body})` : place === NESTED ? `(${body})` : body;
  }

  // A CSSNumberish argument as a value.
  function toNumeric(value, method, name) {
    var record = rec(value);
    if (record !== undefined && record.kind & NUMERIC) return value;
    var number = +value;
    if (number - number !== 0) refuse(method, name, 'The provided double value is non-finite.');
    return unitValue(number, 'number');
  }
  // The arguments after the receiver, as values.
  function numerics(args, method, name) {
    var list = [], i;
    for (i = 1; i < args.length; i++) append(list, toNumeric(args[i], method, name));
    return list;
  }

  // The record of a math value of the values, or a TypeError when their types do not go together.
  function checked(kind, values, method, name) {
    var type = typeOf(values[0]), i;
    for (i = 1; i < values.length && type !== null; i++)
      type = (kind === PRODUCT ? multiplyTypes : addTypes)(type, typeOf(values[i]));
    if (type === null) refuse(method, name, 'Incompatible types');
    return mathRecord(kind, values, kind === INVERT ? invertType(type) : type);
  }
  // The smaller (MIN) or larger of the numbers; NaN wins.
  function choose(kind, list) {
    var value = list[0], x, i;
    for (i = 1; i < list.length; i++) {
      x = list[i];
      if (x !== x || (kind === MIN ? x < value : x > value)) value = x;
    }
    return value;
  }
  function clamp(list) {
    return choose(MAX, [list[0], choose(MIN, [list[1], list[2]])]);
  }

  // add, min and max: a receiver of the same kind gives its values, unit values of one unit fold into one.
  function combine(receiver, kind, args, method) {
    var record = rec(receiver), list, first, numbers = [], value, item, i;
    if (args.length === 1 && record.kind === UNIT && (item = rec(args[0])).kind === UNIT && item.unit === record.unit)
      return unitValue(kind === SUM ? record.value + item.value : choose(kind, [record.value, item.value]), record.unit);
    list = joined(record.kind === kind ? record.values : [receiver], args);
    first = rec(list[0]);
    for (i = 0; i < list.length; i++) {
      item = rec(list[i]);
      if (item.kind !== UNIT || item.unit !== first.unit)
        return make(names[kind], checked(kind, list, method, 'CSSNumericValue'));
      append(numbers, item.value);
    }
    if (kind === SUM) {
      value = numbers[0];
      for (i = 1; i < numbers.length; i++) value += numbers[i];
    } else {
      value = choose(kind, numbers);
    }
    return unitValue(value, first.unit);
  }
  // mul and div: unit values fold while at most one of them is not a number.
  function times(receiver, args, method) {
    var record = rec(receiver), list = joined(record.kind === PRODUCT ? record.values : [receiver], args);
    var value = 1, name = 'number', item, i;
    for (i = 0; i < list.length; i++) {
      item = rec(list[i]);
      if (item.kind !== UNIT || (item.unit !== 'number' && name !== 'number'))
        return make('CSSMathProduct', checked(PRODUCT, list, method, 'CSSNumericValue'));
      value *= item.value;
      if (item.unit !== 'number') name = item.unit;
    }
    return unitValue(value, name);
  }
  function equal(a, b) {
    var x = rec(a), y = rec(b), i;
    if (x.kind !== y.kind) return false;
    if (x.kind === UNIT) return x.value === y.value && x.unit === y.unit;
    if (x.values.length !== y.values.length) return false;
    for (i = 0; i < x.values.length; i++) if (!equal(x.values[i], y.values[i])) return false;
    return true;
  }

  // The proxies of the interfaces with indexes (CSSNumericArray and others): the indexes are a record's items.
  function index(key) {
    if (typeof key !== 'string') return -1;
    var number = key >>> 0;
    return `${number}` === key && number !== 4294967295 ? number : -1;
  }
  function items(target) {
    return rec(target).items;
  }
  // A descriptor with no prototype, so that no member a page put on Object.prototype is read with it.
  function bare(descriptor) {
    if (descriptor === undefined) return descriptor;
    var made = { __proto__: null }, fields = ['value', 'writable', 'get', 'set', 'enumerable', 'configurable'], field, i;
    for (i = 0; i < 6; i++) {
      field = getOwn(descriptor, fields[i]);
      if (field !== undefined) made[fields[i]] = field.value;
    }
    return made;
  }
  // The values a sequence argument of a constructor gives (of the interface name), each made by convert.
  function sequence(value, name, convert) {
    var list = [], method, iterator, next, step;
    if (value === null || (typeof value !== 'object' && typeof value !== 'function'))
      refuse(null, name, 'The provided value cannot be converted to a sequence.');
    method = value[symbolIterator];
    if (typeof method !== 'function') refuse(null, name, 'The object must have a callable @@iterator property.');
    iterator = call(method, value);
    if (iterator === null || (typeof iterator !== 'object' && typeof iterator !== 'function'))
      refuse(null, name, 'The iterator is not an object.');
    next = iterator.next;
    for (;;) {
      step = call(next, iterator);
      if (step === null || (typeof step !== 'object' && typeof step !== 'function'))
        refuse(null, name, 'The iterator result is not an object.');
      if (step.done) return list;
      append(list, convert(step.value));
    }
  }

  // The traps of a proxy whose indexes are a record's items.  With no convert the items are read only; with it, an
  // assignment to an index converts the value (to undefined when it is not of the type) and replaces or appends.
  function handlerOf(name, convert, type) {
    function lead(i) {
      return `Failed to set an indexed property [${i}] on '${name}': `;
    }
    function store(record, i, value) {
      var item = convert(value), list = record.items;
      if (item === undefined) throw new TypeError(`${lead(i)}parameter 2 is not of type '${type}'.`);
      if (i > list.length)
        throw new RangeError(`${lead(i)}The index provided (${i}) is outside the range [0, ${list.length}].`);
      if (i === list.length) append(list, item);
      else list[i] = item;
    }
    return {
      __proto__: null,
      get: function (target, key, receiver) {
        var i = index(key);
        if (i < 0) return reflectGet(target, key, receiver);
        var list = items(target);
        return i < list.length ? list[i] : undefined;
      },
      has: function (target, key) {
        var i = index(key);
        return i < 0 ? reflectHas(target, key) : i < items(target).length;
      },
      getOwnPropertyDescriptor: function (target, key) {
        var i = index(key);
        if (i < 0) return bare(getOwn(target, key));
        var list = items(target);
        return i < list.length ?
          { __proto__: null, value: list[i], writable: convert !== null, enumerable: true, configurable: true } : undefined;
      },
      ownKeys: function (target) {
        var list = items(target), keys = [], i;
        for (i = 0; i < list.length; i++) append(keys, `${i}`);
        return joined(keys, ownKeys(target));
      },
      set: function (target, key, value, receiver) {
        var i = index(key);
        if (i < 0) return reflectSet(target, key, value, receiver);
        if (convert === null) return false;
        if (rec(receiver) !== rec(target))
          return reflectDefineProperty(receiver, key,
            { __proto__: null, value: value, writable: true, enumerable: true, configurable: true });
        store(rec(target), i, value);
        return true;
      },
      defineProperty: function (target, key, descriptor) {
        var i = index(key), field;
        if (i < 0) return reflectDefineProperty(target, key, bare(descriptor));
        if (convert === null) return false;
        if (getOwn(descriptor, 'get') !== undefined || getOwn(descriptor, 'set') !== undefined)
          throw new TypeError(`${lead(i)}Accessor properties are not allowed.`);
        field = getOwn(descriptor, 'value');
        store(rec(target), i, field === undefined ? undefined : field.value);
        return true;
      },
      deleteProperty: function (target, key) {
        var i = index(key);
        return i < 0 ? reflectDeleteProperty(target, key) : i >= items(target).length;
      },
      preventExtensions: function () {
        return false;
      }
    };
  }
  // The proxy that gives object its indexes; object and proxy both hold the record.
  function indexed(object, record, handler) {
    return attach(new Proxy(attach(object, record), handler), record);
  }
  var arrayHandler = handlerOf('CSSNumericArray', null, null);
  function numericArray(values) {
    return indexed(blank('CSSNumericArray'), { __proto__: null, kind: ARRAY, items: values }, arrayHandler);
  }

  // The constructors of the math values.
  function variadic(name, kind) {
    return function (object) {
      var list = numerics(arguments, null, name);
      if (list.length === 0) throw host.domException('SyntaxError', `${prefix(null, name)}Arguments can't be empty`);
      attach(object, checked(kind, list, null, name));
    };
  }
  function exactly(name, kind, wanted) {
    return function (object) {
      var list = [], i;
      if (arguments.length - 1 < wanted) refuse(null, name, count(wanted, arguments.length - 1));
      for (i = 1; i <= wanted; i++) append(list, toNumeric(arguments[i], null, name));
      attach(object, checked(kind, list, null, name));
    };
  }
  function valuesOf(kind) {
    return function (receiver) {
      var record = need(receiver, kind);
      if (record.list === null) record.list = numericArray(record.values);
      return record.list;
    };
  }
  function valueAt(kind, i) {
    return function (receiver) {
      return need(receiver, kind).values[i];
    };
  }

  return {
    __proto__: null,
    // What the groups built on the values use.
    internals: {
      __proto__: null,
      units: units,
      typeOfUnit: typeOfUnit,
      addTypes: addTypes,
      multiplyTypes: multiplyTypes,
      invertType: invertType,
      choose: choose,
      clamp: clamp,
      append: append,
      joined: joined,
      unitValue: unitValue,
      mathValue: mathValue,
      prefix: prefix,
      refuse: refuse,
      count: count,
      rec: rec,
      need: need,
      make: make,
      checked: checked,
      unitName: unitName,
      attach: attach,
      blank: blank,
      typeOf: typeOf,
      toNumeric: toNumeric,
      text: text,
      literal: literal,
      sequence: sequence,
      handlerOf: handlerOf,
      indexed: indexed
    },
    CSSStyleValue: {
      __proto__: null,
      toString: function (receiver) {
        var record = need(receiver, STYLE);
        if (record.kind & NUMERIC) return text(receiver, TOP, false);
        if (record.kind & (IMAGE | OPAQUE)) return record.text;
        if (record.kind & (KEYWORD | UNPARSED)) {
          if (styles === null) styles = host.internals('typed-om-style');
          return styles.text(receiver, false);
        }
        if (transforms === null) transforms = host.internals('typed-om-transform');
        return transforms.text(receiver, false);
      }
    },
    CSSNumericValue: {
      __proto__: null,
      add: function (receiver) {
        need(receiver, NUMERIC);
        return combine(receiver, SUM, numerics(arguments, 'add', 'CSSNumericValue'), 'add');
      },
      sub: function (receiver) {
        need(receiver, NUMERIC);
        var list = numerics(arguments, 'sub', 'CSSNumericValue'), item, i;
        for (i = 0; i < list.length; i++) {
          item = rec(list[i]);
          list[i] = item.kind === UNIT ? unitValue(-item.value, item.unit) :
            item.kind === NEGATE ? item.values[0] : mathValue(NEGATE, [list[i]], item.type);
        }
        return combine(receiver, SUM, list, 'sub');
      },
      mul: function (receiver) {
        need(receiver, NUMERIC);
        return times(receiver, numerics(arguments, 'mul', 'CSSNumericValue'), 'mul');
      },
      div: function (receiver) {
        need(receiver, NUMERIC);
        var list = numerics(arguments, 'div', 'CSSNumericValue'), item, i;
        for (i = 0; i < list.length; i++) {
          item = rec(list[i]);
          if (item.kind === INVERT) {
            list[i] = item.values[0];
          } else if (item.kind === UNIT && item.unit === 'number') {
            if (item.value === 0) throw new RangeError(`${prefix('div', 'CSSNumericValue')}Can't divide-by-zero`);
            list[i] = unitValue(1 / item.value, 'number');
          } else {
            list[i] = mathValue(INVERT, [list[i]], invertType(typeOf(list[i])));
          }
        }
        return times(receiver, list, 'div');
      },
      min: function (receiver) {
        need(receiver, NUMERIC);
        return combine(receiver, MIN, numerics(arguments, 'min', 'CSSNumericValue'), 'min');
      },
      max: function (receiver) {
        need(receiver, NUMERIC);
        return combine(receiver, MAX, numerics(arguments, 'max', 'CSSNumericValue'), 'max');
      },
      equals: function (receiver) {
        need(receiver, NUMERIC);
        var list = numerics(arguments, 'equals', 'CSSNumericValue'), i;
        for (i = 0; i < list.length; i++) if (!equal(receiver, list[i])) return false;
        return true;
      },
      type: function (receiver) {
        need(receiver, NUMERIC);
        var type = typeOf(receiver), out = {}, name, value, i;
        for (i = 0; i < 8; i++) {
          name = ORDER[i];
          value = name === 'percentHint' ? type.hint : type[name];
          if (value !== 0 && value !== null) define(out, name, value);
        }
        return out;
      }
    },
    // CSS.px() and the other functions of the namespace CSS: a value of the unit the function is named after.
    factory: function (name, value) {
      if (arguments.length < 2) refuse(name, 'CSS', count(1, 0));
      var number = +value;
      if (number - number !== 0) refuse(name, 'CSS', 'The provided double value is non-finite.');
      return unitValue(number, unitName(name));
    },
    // The number of a CSSUnitValue in percent, or null for anything else (a scroll timeline's times are percent).
    percentOf: function (value) {
      var record = rec(value);
      return record !== undefined && record.kind === UNIT && record.unit === 'percent' ? record.value : null;
    },
    CSSUnitValue: {
      __proto__: null,
      construct: function (object, value, wanted) {
        if (arguments.length < 3) refuse(null, 'CSSUnitValue', count(2, arguments.length - 1));
        var number = +value;
        if (number - number !== 0) refuse(null, 'CSSUnitValue', 'The provided double value is non-finite.');
        var given = `${wanted}`, name = unitName(given);
        if (name === null) refuse(null, 'CSSUnitValue', `Invalid unit: ${given}`);
        attach(object, { __proto__: null, kind: UNIT, value: number, unit: name });
      },
      get_value: function (receiver) {
        return need(receiver, UNIT).value;
      },
      set_value: function (receiver, value) {
        var record = need(receiver, UNIT), number = +value;
        if (number - number !== 0)
          throw new TypeError("Failed to set the 'value' property on 'CSSUnitValue': The provided double value is non-finite.");
        record.value = number;
      },
      get_unit: function (receiver) {
        return need(receiver, UNIT).unit;
      }
    },
    CSSMathValue: {
      __proto__: null,
      get_operator: function (receiver) {
        return operators[need(receiver, MATH).kind];
      }
    },
    CSSMathSum: { __proto__: null, construct: variadic('CSSMathSum', SUM), get_values: valuesOf(SUM) },
    CSSMathProduct: { __proto__: null, construct: variadic('CSSMathProduct', PRODUCT), get_values: valuesOf(PRODUCT) },
    CSSMathMin: { __proto__: null, construct: variadic('CSSMathMin', MIN), get_values: valuesOf(MIN) },
    CSSMathMax: { __proto__: null, construct: variadic('CSSMathMax', MAX), get_values: valuesOf(MAX) },
    CSSMathNegate: { __proto__: null, construct: exactly('CSSMathNegate', NEGATE, 1), get_value: valueAt(NEGATE, 0) },
    CSSMathInvert: { __proto__: null, construct: exactly('CSSMathInvert', INVERT, 1), get_value: valueAt(INVERT, 0) },
    CSSMathClamp: {
      __proto__: null,
      construct: exactly('CSSMathClamp', CLAMP, 3),
      get_lower: valueAt(CLAMP, 0),
      get_value: valueAt(CLAMP, 1),
      get_upper: valueAt(CLAMP, 2)
    },
    CSSNumericArray: {
      __proto__: null,
      get_length: function (receiver) {
        return need(receiver, ARRAY).items.length;
      }
    }
  };
})
