// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The implementation of the numeric values of CSS Typed OM Level 1 (CSSStyleValue, CSSNumericValue, CSSUnitValue,
  // the CSSMath values and CSSNumericArray): one object of functions by interface and member, each taking the receiver
  // first (a static one takes the arguments only, and construct takes the new object).  A value's state is a record of
  // plain data in a WeakMap, which the page never sees; the frames that share a heap share it, so a record holds no
  // function.  The source names no global (the page may have replaced them) and calls no method of a built-in prototype
  // (the page may have changed them): the engine's functions come in with host.  A list is grown with append, so that
  // no setter a page put on Array.prototype is reached.
  var call = host.call;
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
  var ownKeys = host.ownKeys;
  var reflectDefineProperty = host.reflectDefineProperty;
  var reflectDeleteProperty = host.reflectDeleteProperty;
  var records = host.registry(new host.WeakMap());
  var prototypes = { __proto__: null };
  var PI = 3.141592653589793;

  // The kinds of records, one bit each, so that a member names the ones it takes.
  var UNIT = 1;
  var SUM = 2;
  var PRODUCT = 4;
  var NEGATE = 8;
  var INVERT = 16;
  var MIN = 32;
  var MAX = 64;
  var CLAMP = 128;
  var ARRAY = 256;
  var NUMERIC = 255;
  var MATH = 254;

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
  function append(list, value) {
    define(list, list.length, value);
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
  function make(name, record) {
    var prototype = prototypes[name];
    if (prototype === undefined) prototype = prototypes[name] = host.prototype(name);
    return attach(create(prototype), record);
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
  function newType(from) {
    var type = { __proto__: null, hint: from === null ? null : from.hint }, i;
    for (i = 0; i < 7; i++) type[BASES[i]] = from === null ? 0 : from[BASES[i]];
    return type;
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
    var i;
    for (i = 0; i < 7; i++) if (a[BASES[i]] !== b[BASES[i]]) return false;
    return true;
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
    var record = rec(receiver), list = joined(record.kind === kind ? record.values : [receiver], args);
    var first = rec(list[0]), numbers = [], value, item, i;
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

  // The sum values of to() and toSum(): a list of terms, each a number and the powers of canonical units.
  function term(value, powers) {
    return { __proto__: null, value: value, units: powers };
  }
  function power(name, exponent) {
    return { __proto__: null, unit: name, power: exponent };
  }
  function find(list, name) {
    var i;
    for (i = 0; i < list.length && list[i].unit !== name; i++) { }
    return i;
  }
  function multiplyUnits(a, b) {
    var all = joined(a, []), kept = [], i, j;
    for (i = 0; i < b.length; i++) {
      j = find(all, b[i].unit);
      if (j === all.length) append(all, b[i]);
      else all[j] = power(b[i].unit, all[j].power + b[i].power);
    }
    for (i = 0; i < all.length; i++) if (all[i].power !== 0) append(kept, all[i]);
    return kept;
  }
  function sameUnits(a, b) {
    var i, j;
    if (a.length !== b.length) return false;
    for (i = 0; i < a.length; i++) {
      j = find(b, a[i].unit);
      if (j === b.length || b[j].power !== a[i].power) return false;
    }
    return true;
  }
  function sumValue(object) {
    var record = rec(object), kind = record.kind, parts = [], out = [], next, list, i, j, k;
    if (kind === UNIT) {
      var entry = units[record.unit];
      return [term(record.value * entry.factor, entry.type === null ? [] : [power(entry.to, 1)])];
    }
    for (i = 0; i < record.values.length; i++) {
      list = sumValue(record.values[i]);
      if (list === null) return null;
      append(parts, list);
    }
    if (kind === SUM) {
      for (i = 0; i < parts.length; i++) {
        for (j = 0; j < parts[i].length; j++) {
          next = parts[i][j];
          for (k = 0; k < out.length && !sameUnits(out[k].units, next.units); k++) { }
          if (k === out.length) append(out, next);
          else out[k] = term(out[k].value + next.value, next.units);
        }
      }
      return out;
    }
    if (kind === NEGATE) {
      for (i = 0; i < parts[0].length; i++) append(out, term(-parts[0][i].value, parts[0][i].units));
      return out;
    }
    if (kind === PRODUCT) {
      out = [term(1, [])];
      for (i = 0; i < parts.length; i++) {
        list = [];
        for (j = 0; j < out.length; j++) {
          for (k = 0; k < parts[i].length; k++)
            append(list, term(out[j].value * parts[i][k].value, multiplyUnits(out[j].units, parts[i][k].units)));
        }
        out = list;
      }
      return out;
    }

    // The others take one term from each value: invert its reciprocal, min, max and clamp the same units.
    for (i = 0; i < parts.length; i++) if (parts[i].length !== 1) return null;
    next = parts[0][0];
    if (kind === INVERT) {
      for (i = 0; i < next.units.length; i++) append(out, power(next.units[i].unit, -next.units[i].power));
      return [term(1 / next.value, out)];
    }
    for (i = 0; i < parts.length; i++) {
      if (!sameUnits(parts[i][0].units, next.units)) return null;
      append(out, parts[i][0].value);
    }
    return [term(kind === CLAMP ? clamp(out) : choose(kind, out), next.units)];
  }
  // A term as a unit and a number, or null when its units are not one unit.
  function single(item) {
    var powers = item.units;
    if (powers.length === 0) return { __proto__: null, unit: 'number', value: item.value };
    if (powers.length === 1 && powers[0].power === 1) return { __proto__: null, unit: powers[0].unit, value: item.value };
    return null;
  }
  function invalidUnit(method) {
    return host.domException('SyntaxError', `${prefix(method, 'CSSNumericValue')}Invalid unit for conversion`);
  }

  // CSSNumericArray: a proxy whose indexes are the values, over an object of the interface.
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
  var arrayHandler = {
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
      return i < list.length ? { __proto__: null, value: list[i], writable: false, enumerable: true, configurable: true } : undefined;
    },
    ownKeys: function (target) {
      var list = items(target), keys = [], i;
      for (i = 0; i < list.length; i++) append(keys, `${i}`);
      return joined(keys, ownKeys(target));
    },
    set: function (target, key, value, receiver) {
      return index(key) < 0 ? reflectSet(target, key, value, receiver) : false;
    },
    defineProperty: function (target, key, descriptor) {
      return index(key) < 0 ? reflectDefineProperty(target, key, bare(descriptor)) : false;
    },
    deleteProperty: function (target, key) {
      var i = index(key);
      return i < 0 ? reflectDeleteProperty(target, key) : i >= items(target).length;
    },
    preventExtensions: function () {
      return false;
    }
  };
  function numericArray(values) {
    var record = { __proto__: null, kind: ARRAY, items: values };
    return attach(new Proxy(make('CSSNumericArray', record), arrayHandler), record);
  }

  // CSSNumericValue.parse: the tokens are read into a tree of plain nodes, simplified as it is built (absolute units
  // become their canonical unit, numbers fold, sums add the terms of one unit), then made into values.  A node has its
  // kind, its type, a value and a unit (a leaf) or values, and whether it was written in parentheses; a fault throws
  // null.  As the other browsers do, a length or other dimension in parentheses is a sum of one term.
  var IDENT = 1;
  var FUNCTION = 2;
  var NUMBER = 3;
  var PERCENTAGE = 4;
  var DIMENSION = 5;
  var WHITESPACE = 6;
  var COMMA = 7;
  var CLOSE_PAREN = 8;
  var OPEN_PAREN = 9;
  var DELIM = 10;
  var constants = { __proto__: null, e: 2.718281828459045, pi: PI, infinity: 1 / 0, '-infinity': -1 / 0, nan: 0 / 0 };

  function node(kind, values, type) {
    if (type === null) throw null;
    return { __proto__: null, kind: kind, values: values, type: type, paren: false };
  }
  function leafNode(value, name) {
    return { __proto__: null, kind: UNIT, value: value, unit: name, type: typeOfUnit(name), paren: false };
  }
  function isNumber(x) {
    return x.kind === UNIT && x.unit === 'number';
  }
  function factors(x) {
    return x.kind === PRODUCT && !x.paren ? x.values : [x];
  }
  function allLeaves(list) {
    var i;
    for (i = 0; i < list.length; i++) if (list[i].kind !== UNIT) return false;
    return true;
  }
  // x times the number n (first when the number was written before x).
  function scale(x, n, first) {
    var list, i;
    if (x.kind === UNIT) return leafNode(x.value * n, x.unit);
    if (x.kind === SUM && allLeaves(x.values)) {
      if (x.values.length === 1) return scale(x.values[0], n, first);
      list = [];
      for (i = 0; i < x.values.length; i++) append(list, scale(x.values[i], n, first));
      return node(SUM, list, x.type);
    }
    if (x.kind === PRODUCT && x.values.length === 2) {
      // A number joins the number beside min, max or clamp.
      for (i = 0; i < 2; i++) {
        if (!isNumber(x.values[i]) || !compares(x.values[1 - i], true)) continue;
        list = joined(x.values, []);
        list[i] = leafNode(list[i].value * n, 'number');
        return list[i].value === 1 ? list[1 - i] : node(PRODUCT, list, x.type);
      }
    }
    if (x.kind === PRODUCT && !x.paren) {
      list = joined(x.values, []);
      append(list, leafNode(n, 'number'));
      return node(PRODUCT, list, x.type);
    }
    if (n === 1 && x.kind !== PRODUCT) return x;
    return node(PRODUCT, first ? [leafNode(n, 'number'), x] : [x, leafNode(n, 'number')], x.type);
  }
  function multiply(a, b) {
    if (isNumber(a)) return scale(b, a.value, true);
    if (isNumber(b)) return scale(a, b.value, false);
    return node(PRODUCT, joined(factors(a), factors(b)), multiplyTypes(a.type, b.type));
  }
  // Whether a node is min, max or clamp, or a sum with such a term.
  function compares(x, inside) {
    var i;
    if (x.kind === MIN || x.kind === MAX || x.kind === CLAMP) return true;
    if (x.kind === NEGATE) return compares(x.values[0], false);
    if (inside && x.kind === SUM) for (i = 0; i < x.values.length; i++) if (compares(x.values[i], false)) return true;
    return false;
  }
  // What parentheses (or calc) hold: a dimension becomes a sum of one term.
  function grouped(x) {
    if (x.kind === UNIT && x.unit !== 'number') x = node(SUM, [x], x.type);
    x.paren = true;
    return x;
  }
  function invert(x) {
    if (isNumber(x)) return leafNode(1 / x.value, 'number');
    if (x.kind === INVERT) return x.values[0];
    return node(INVERT, [x], invertType(x.type));
  }
  function terms(x) {
    return x.kind === SUM ? x.values : [x];
  }
  function negate(x) {
    var list, i;
    if (x.kind === UNIT) return leafNode(-x.value, x.unit);
    if (x.kind === NEGATE) return x.values[0];
    if (x.kind !== SUM) return node(NEGATE, [x], x.type);
    list = [];
    for (i = 0; i < x.values.length; i++) append(list, negate(x.values[i]));
    return node(SUM, list, x.type);
  }
  function add(a, b, negative) {
    var type = addTypes(a.type, b.type), list = joined(terms(a), []), more = terms(b), item, i, j;
    if (type === null) throw null;
    for (i = 0; i < more.length; i++) {
      item = negative ? negate(more[i]) : more[i];
      j = item.kind === UNIT ? 0 : list.length;
      while (j < list.length && !(list[j].kind === UNIT && list[j].unit === item.unit)) j++;
      if (j < list.length) list[j] = leafNode(list[j].value + item.value, item.unit);
      else append(list, item);
    }
    return list.length === 1 ? list[0] : node(SUM, list, type);
  }
  // min, max and clamp: arguments of one absolute unit (or numbers) fold into a leaf.
  function inner(x) {
    return x.kind === SUM && x.values.length === 1 ? x.values[0] : x;
  }
  function extreme(kind, args) {
    var type = args[0].type, name = inner(args[0]).unit, fold = true, numbers = [], item, i;
    for (i = 0; i < args.length; i++) {
      item = inner(args[i]);
      if (i > 0 && type !== null) type = addTypes(type, args[i].type);
      if (item.kind !== UNIT || item.unit !== name) fold = false;
      append(numbers, item.value);
    }
    if (type === null) throw null;
    if (fold && (name === 'number' || name === 'px' || name === 'deg' || name === 's' || name === 'hz' || name === 'dppx'))
      return leafNode(kind === CLAMP ? clamp(numbers) : choose(kind, numbers), name);
    return node(kind, args, type);
  }
  function build(tree) {
    var values = [], item, i;
    if (tree.kind === UNIT) return unitValue(tree.value, tree.unit);
    for (i = 0; i < tree.values.length; i++) {
      item = tree.values[i];
      if (tree.kind === SUM && i > 0 && item.kind === UNIT && (item.value < 0 || 1 / item.value < 0))
        append(values, mathValue(NEGATE, [unitValue(-item.value, item.unit)], item.type));
      else
        append(values, build(item));
    }
    return mathValue(tree.kind, values, tree.type);
  }

  // The value a text spells, or null.
  function parse(source) {
    var t = host.tokens(source), at = 0, end = t.length;
    function kind() {
      return at < end ? t[at] : 0;
    }
    function spaces() {
      var found = false;
      while (kind() === WHITESPACE) {
        at += 4;
        found = true;
      }
      return found;
    }
    function delim(a, b) {
      if (kind() !== DELIM) return null;
      var c = t[at + 1];
      return c === a || c === b ? c : null;
    }
    function close() {
      spaces();
      if (at < end) {
        if (kind() !== CLOSE_PAREN) throw null;
        at += 4;
      }
    }
    // A number, percentage or dimension, in the unit written.
    function leaf() {
      var k = kind(), name, value;
      if (k === NUMBER) name = 'number';
      else if (k === PERCENTAGE) name = 'percent';
      else if (k === DIMENSION) {
        name = host.lower(t[at + 3]);
        if (units[name] === undefined || name === 'number' || name === 'percent') throw null;
      } else {
        throw null;
      }
      value = t[at + 2];
      at += 4;
      return leafNode(value, name);
    }
    function value() {
      var k = kind(), result, entry, number;
      if (k === FUNCTION) return func();
      if (k === OPEN_PAREN) {
        at += 4;
        result = sum();
        close();
        return grouped(result);
      }
      if (k === IDENT) {
        number = constants[host.lower(t[at + 3])];
        if (number === undefined) throw null;
        at += 4;
        return leafNode(number, 'number');
      }
      result = leaf();
      entry = units[result.unit];
      if (entry.type === 'flex') throw null;
      return entry.to === result.unit ? result : leafNode(result.value * entry.factor, entry.to);
    }
    function product() {
      var result = value(), mark, op;
      for (;;) {
        mark = at;
        spaces();
        op = delim('*', '/');
        if (op === null) {
          at = mark;
          // A number goes after min, max, clamp or a sum of them when it is the only other factor.
          if (result.kind === PRODUCT && !result.paren && result.values.length === 2 && isNumber(result.values[0]) &&
              compares(result.values[1], true))
            result = node(PRODUCT, [result.values[1], result.values[0]], result.type);
          return result;
        }
        at += 4;
        spaces();
        result = multiply(result, op === '/' ? invert(value()) : value());
      }
    }
    function sum() {
      spaces();
      var result = product(), mark, op;
      for (;;) {
        mark = at;
        if (!spaces() || (op = delim('+', '-')) === null) {
          at = mark;
          return result;
        }
        at += 4;
        if (!spaces()) throw null;
        result = add(result, product(), op === '-');
      }
    }
    function func() {
      var name = host.lower(t[at + 3]), args = [];
      at += 4;
      for (;;) {
        append(args, sum());
        spaces();
        if (kind() !== COMMA) break;
        at += 4;
      }
      close();
      if (name === 'calc' && args.length === 1) return grouped(args[0]);
      if (name === 'min' || name === 'max')
        return args.length === 1 ? args[0] : extreme(name === 'min' ? MIN : MAX, args);
      if (name === 'clamp' && args.length === 3) return extreme(CLAMP, args);
      throw null;
    }
    try {
      var tree, name;
      spaces();
      while (end > at && t[end - 4] === WHITESPACE) end -= 4;
      if (end - at === 4 && kind() !== FUNCTION) {
        tree = leaf();
        return unitValue(tree.value, tree.unit);
      }
      if (kind() !== FUNCTION) return null;
      name = host.lower(t[at + 3]);
      tree = func();
      if (at < end) return null;
      if (name === 'calc' && tree.kind === UNIT) tree = node(SUM, [tree], tree.type);
      return build(tree);
    } catch (e) {
      if (e !== null) throw e;
      return null;
    }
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
    CSSStyleValue: {
      __proto__: null,
      toString: function (receiver) {
        need(receiver, NUMERIC);
        return text(receiver, TOP, false);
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
      to: function (receiver, wanted) {
        need(receiver, NUMERIC);
        if (arguments.length < 2) refuse('to', 'CSSNumericValue', count(1, 0));
        var given = `${wanted}`, name = unitName(given), list, item = null;
        if (name === null) throw invalidUnit('to');
        list = sumValue(receiver);
        if (list !== null && list.length === 1) item = single(list[0]);
        if (item === null || units[name].to !== units[item.unit].to) refuse('to', 'CSSNumericValue', `Cannot convert to ${given}`);
        return unitValue(item.value / units[name].factor, name);
      },
      toSum: function (receiver) {
        need(receiver, NUMERIC);
        var wanted = [], found = [], out = [], list, item, name, total, i, j;
        for (i = 1; i < arguments.length; i++) {
          name = unitName(`${arguments[i]}`);
          if (name === null) throw invalidUnit('toSum');
          append(wanted, name);
        }
        list = sumValue(receiver);
        for (i = 0; list !== null && i < list.length; i++) {
          item = single(list[i]);
          if (item === null) list = null;
          else append(found, item);
        }
        if (list === null) refuse('toSum', 'CSSNumericValue', 'Invalid value for conversion');
        if (wanted.length === 0) {
          // The terms in the order of their units' names.
          for (i = 1; i < found.length; i++) {
            item = found[i];
            for (j = i; j > 0 && item.unit < found[j - 1].unit; j--) found[j] = found[j - 1];
            found[j] = item;
          }
          for (i = 0; i < found.length; i++) append(out, unitValue(found[i].value, found[i].unit));
        } else {
          for (i = 0; i < wanted.length; i++) {
            name = wanted[i];
            total = 0;
            for (j = 0; j < found.length; j++) {
              if (found[j] === null || units[found[j].unit].to !== units[name].to) continue;
              total += found[j].value / units[name].factor;
              found[j] = null;
            }
            append(out, unitValue(total, name));
          }
          for (j = 0; j < found.length; j++)
            if (found[j] !== null) refuse('toSum', 'CSSNumericValue', 'There were leftover terms that were not converted');
        }
        return mathValue(SUM, out, typeOf(receiver));
      },
      type: function (receiver) {
        need(receiver, NUMERIC);
        var type = typeOf(receiver), out = {}, i;
        for (i = 0; i < 7; i++) if (type[BASES[i]] !== 0) define(out, BASES[i], type[BASES[i]]);
        if (type.hint !== null) define(out, 'percentHint', type.hint);
        return out;
      },
      static_parse: function (source) {
        if (arguments.length === 0) refuse('parse', 'CSSNumericValue', count(1, 0));
        var value = parse(`${source}`);
        if (value === null) throw host.domException('SyntaxError', `${prefix('parse', 'CSSNumericValue')}Invalid math expression`);
        return value;
      }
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
