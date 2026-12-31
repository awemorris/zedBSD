// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The parsing of CSS Typed OM's numeric values (CSSNumericValue.parse).  It builds on the functions the group
  // "typed-om" keeps in internals, which make the values and hold their records; this group keeps no state.  Like
  // that group, it names no global and calls no method of a built-in prototype.
  var core = host.internals('typed-om');
  var units = core.units;
  var typeOfUnit = core.typeOfUnit;
  var addTypes = core.addTypes;
  var multiplyTypes = core.multiplyTypes;
  var invertType = core.invertType;
  var choose = core.choose;
  var clamp = core.clamp;
  var append = core.append;
  var joined = core.joined;
  var unitValue = core.unitValue;
  var mathValue = core.mathValue;
  var prefix = core.prefix;
  var refuse = core.refuse;
  var count = core.count;
  var PI = 3.141592653589793;

  // The kinds of records it builds, with the values the group "typed-om" gives them.
  var UNIT = 1;
  var SUM = 2;
  var PRODUCT = 4;
  var NEGATE = 8;
  var INVERT = 16;
  var MIN = 32;
  var MAX = 64;
  var CLAMP = 128;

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

  // The unit of the number, percentage or dimension token at i, or null.
  function unitAt(t, i) {
    var k = t[i], name;
    if (k === NUMBER) return 'number';
    if (k === PERCENTAGE) return 'percent';
    if (k !== DIMENSION) return null;
    name = host.lower(t[i + 3]);
    return units[name] === undefined || name === 'number' || name === 'percent' ? null : name;
  }

  // The value a text spells, or null.  One number or dimension is read without the math parser, whose functions are
  // made anew at each call.
  function parse(source) {
    var t = host.tokens(source), at = 0, end = t.length, name;
    while (at < end && t[at] === WHITESPACE) at += 4;
    while (end > at && t[end - 4] === WHITESPACE) end -= 4;
    if (at === end) return null;
    if (t[at] === FUNCTION) return math(t, at, end);
    name = unitAt(t, at);
    return end - at === 4 && name !== null ? unitValue(t[at + 2], name) : null;
  }

  // The value of a math function, whose first token is at t[at], or null.
  function math(t, at, end) {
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
      var name = at < end ? unitAt(t, at) : null, value;
      if (name === null) throw null;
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
      var name = host.lower(t[at + 3]), tree = func();
      if (at < end) return null;
      if (name === 'calc' && tree.kind === UNIT) tree = node(SUM, [tree], tree.type);
      return build(tree);
    } catch (e) {
      if (e !== null) throw e;
      return null;
    }
  }

  return {
    __proto__: null,
    internals: { __proto__: null, parse: parse },
    CSSNumericValue: {
      __proto__: null,
      static_parse: function (source) {
        if (arguments.length === 0) refuse('parse', 'CSSNumericValue', count(1, 0));
        var value = parse(`${source}`);
        if (value === null) throw host.domException('SyntaxError', `${prefix('parse', 'CSSNumericValue')}Invalid math expression`);
        return value;
      }
    }
  };
})
