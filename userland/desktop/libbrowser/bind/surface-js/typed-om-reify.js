// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // CSSStyleValue.parse and parseAll of CSS Typed OM, and reify: the values made from a property's text.  It builds on
  // the functions the group "typed-om" keeps in internals, which make the values and hold their records; this group
  // keeps no state.  The groups of the other values (calculations, keywords, transforms, positions and matrices) are
  // asked for when a text first needs them.  Like that group, it names no global and calls no method of a built-in
  // prototype.
  var core = host.internals('typed-om');
  var units = core.units;
  var append = core.append;
  var unitValue = core.unitValue;
  var mathValue = core.mathValue;
  var make = core.make;
  var rec = core.rec;
  var typeOf = core.typeOf;
  var addTypes = core.addTypes;
  var refuse = core.refuse;
  var count = core.count;
  var tokens = host.tokens;
  var lower = host.lower;
  var parseProperty = host.parseProperty;
  var isColor = host.isColor;
  var takesNumber = host.takesNumber;
  var urlText = host.urlText;

  // The groups asked for when first used.
  var calculations = null;
  var styles = null;
  var transforms = null;
  var matrices = null;

  // The kinds of records it looks at or makes, with the values the group "typed-om" gives them.
  var UNIT = 1;
  var SUM = 2;
  var NEGATE = 8;
  var IMAGE = 4096;
  var OPAQUE = 8192;

  // The kinds of a token, as host.tokens numbers them.
  var OTHER = 0;
  var IDENT = 1;
  var FUNCTION = 2;
  var NUMBER = 3;
  var PERCENTAGE = 4;
  var DIMENSION = 5;
  var WHITESPACE = 6;
  var COMMA = 7;
  var CLOSE_PAREN = 8;
  var OPEN_PAREN = 9;

  // The keywords every property takes.
  var wide = { __proto__: null, inherit: true, initial: true, unset: true, revert: true, 'revert-layer': true };
  // The properties that take names of the page's own, whose spelling is kept: a name spelled like a color is a name.
  var named = { __proto__: null, 'animation-name': true, 'animation-timeline': true, 'anchor-name': true,
    'container-name': true, 'counter-increment': true, 'counter-reset': true, 'counter-set': true,
    'grid-column-end': true, 'grid-column-start': true, 'grid-row-end': true, 'grid-row-start': true, 'page': true,
    'position-anchor': true, 'scroll-timeline-name': true, 'view-timeline-name': true, 'view-transition-class': true,
    'view-transition-name': true };
  // The properties whose values have no type of their own, but for the CSS-wide keywords.
  var untyped = { __proto__: null, 'aspect-ratio': true, 'background-position-x': true, 'background-position-y': true,
    'content': true, 'fill': true, 'font-family': true, 'mask-image': true, 'rotate': true, 'scale': true,
    'stroke': true, 'transform-origin': true, 'translate': true };
  // The properties of which only one keyword is a CSSKeywordValue and every other value has no type.
  var single = { __proto__: null, 'transition-property': 'none', 'will-change': 'auto' };
  // The properties whose value is a position, and the places the keywords of a position stand for, in percent.
  var positions = { __proto__: null, 'object-position': true, 'offset-position': true, 'perspective-origin': true };
  var places = { __proto__: null, left: 0, top: 0, center: 50, right: 100, bottom: 100 };

  function calculation() {
    if (calculations === null) calculations = host.internals('typed-om-parse');
    return calculations;
  }
  function style() {
    if (styles === null) styles = host.internals('typed-om-style');
    return styles;
  }
  function transformed() {
    if (transforms === null) transforms = host.internals('typed-om-transform');
    return transforms;
  }
  function geometry() {
    if (matrices === null) matrices = host.internals('geometry');
    return matrices;
  }

  // ---- The tokens.

  // How the token at i changes the depth of the brackets.
  function nesting(t, i) {
    var k = t[i], source;
    if (k === FUNCTION || k === OPEN_PAREN) return 1;
    if (k === CLOSE_PAREN) return -1;
    if (k !== OTHER) return 0;
    source = t[i + 1];
    if (source === '[' || source === '{') return 1;
    return source === ']' || source === '}' ? -1 : 0;
  }
  // The place of the token that closes the bracket opened at i, or end when it is left open.
  function closing(t, i, end) {
    var depth = 0;
    for (; i < end; i += 4) {
      depth += nesting(t, i);
      if (depth === 0) return i;
    }
    return end;
  }
  // The range from "from" to "to" without the whitespace around it.
  function range(t, from, to) {
    while (from < to && t[from] === WHITESPACE) from += 4;
    while (to > from && t[to - 4] === WHITESPACE) to -= 4;
    return { __proto__: null, from: from, to: to };
  }
  // The ranges between the tokens of a kind (commas or whitespace) outside every bracket; runs of whitespace part once.
  function split(t, from, to, kind) {
    var parts = [], depth = 0, start = from, i;
    for (i = from; i < to; i += 4) {
      depth += nesting(t, i);
      if (depth !== 0 || t[i] !== kind) continue;
      if (kind !== WHITESPACE || i > start) append(parts, range(t, start, i));
      start = i + 4;
    }
    append(parts, range(t, start, to));
    return parts;
  }
  // The text of a range's tokens.
  function written(t, from, to) {
    var out = '', i;
    for (i = from; i < to; i += 4) out = `${out}${t[i + 1]}`;
    return out;
  }
  function hasVariable(t) {
    var i;
    for (i = 0; i < t.length; i += 4) if (t[i] === FUNCTION && lower(t[i + 3]) === 'var') return true;
    return false;
  }

  // ---- The values.

  // A value of a declaration that has no type of its own, which keeps its text.
  function opaque(property, text) {
    return make('CSSStyleValue', { __proto__: null, kind: OPAQUE, property: property, text: text });
  }
  // A keyword that is a name of the page's, whose spelling is kept when it is written back.
  function spelled(word) {
    var value = style().keyword(word);
    rec(value).exactName = true;
    return value;
  }
  // A value that came from a property's declaration, which remembers the property.
  function declared(property, value) {
    rec(value).property = property;
    return value;
  }

  // The fragments of an unparsed value: the strings between the var() references, and the references.
  function fragments(t, from, to) {
    var list = [], text = '', i = from, end, j, name, fallback;
    while (i < to) {
      if (t[i] === FUNCTION && lower(t[i + 3]) === 'var') {
        end = closing(t, i, to);
        j = i + 4;
        while (j < end && t[j] === WHITESPACE) j += 4;
        if (j < end && t[j] === IDENT) {
          name = t[j + 3];
          j += 4;
          while (j < end && t[j] === WHITESPACE) j += 4;
          if (j === end || t[j] === COMMA) {
            fallback = j === end ? null : style().unparsed(fragments(t, j + 4, end));
            if (text !== '') append(list, text);
            text = '';
            append(list, style().variable(name, fallback));
            i = end < to ? end + 4 : to;
            continue;
          }
        }
      }
      text = `${text}${t[i + 1]}`;
      i += 4;
    }
    if (text !== '') append(list, text);
    return list;
  }

  // The unit value of one number, percentage or dimension token, or null.
  function measured(t, i) {
    var k = t[i], name;
    if (k === NUMBER) return unitValue(t[i + 2], 'number');
    if (k === PERCENTAGE) return unitValue(t[i + 2], 'percent');
    if (k !== DIMENSION) return null;
    name = lower(t[i + 3]);
    if (units[name] === undefined || name === 'number' || name === 'percent') return null;
    return unitValue(t[i + 2], name);
  }
  // The numeric value of a range: one number, percentage or dimension, or a math function; otherwise null.
  function numeric(t, from, to) {
    var name;
    if (to - from === 4) return measured(t, from);
    if (from >= to || t[from] !== FUNCTION || closing(t, from, to) !== to - 4) return null;
    name = lower(t[from + 3]);
    if (name !== 'calc' && name !== 'min' && name !== 'max' && name !== 'clamp') return null;
    return calculation().parse(written(t, from, to));
  }
  // Whether a value is a number alone, and which.
  function isNumber(value) {
    var record = rec(value);
    return record.kind === UNIT && record.unit === 'number';
  }

  // ---- The arguments of transform functions.

  // A length or percentage of an argument, where 0 needs no unit; null when it is not read.
  function lengthOf(t, part) {
    var value = numeric(t, part.from, part.to);
    if (value !== null && isNumber(value) && rec(value).value === 0) return unitValue(0, 'px');
    return value;
  }
  function angleOf(t, part) {
    var value = numeric(t, part.from, part.to);
    if (value !== null && isNumber(value) && rec(value).value === 0) return unitValue(0, 'deg');
    return value;
  }
  // A number of an argument, where a percentage stands for its hundredth.
  function numberOf(t, part) {
    var value = numeric(t, part.from, part.to), record;
    if (value === null) return null;
    record = rec(value);
    return record.kind === UNIT && record.unit === 'percent' ? unitValue(record.value / 100, 'number') : value;
  }

  // The matrix component of the numbers of matrix() (6) or matrix3d() (16), or null.
  function matrixComponent(t, args, flat) {
    var g = geometry(), m = g.identity(), value, i, at;
    if (args.length !== (flat ? 6 : 16)) return null;
    for (i = 0; i < args.length; i++) {
      value = numeric(t, args[i].from, args[i].to);
      if (value === null || !isNumber(value)) return null;
      // The places of a, b, c, d, e and f in the 16 numbers of a matrix.
      at = !flat ? i : i < 2 ? i : i < 4 ? i + 2 : i + 8;
      m[at] = rec(value).value;
    }
    return transformed().component('matrix', flat, g.give(m, flat));
  }

  // The component of a transform function, or null when its arguments are not read.
  function component(t, name, args) {
    var make3 = transformed().component, a, b, c, d, n = args.length, zero;
    if (name === 'matrix' || name === 'matrix3d') return matrixComponent(t, args, name === 'matrix');
    if (name === 'translate' || name === 'translatex' || name === 'translatey' || name === 'translatez' ||
        name === 'translate3d') {
      zero = unitValue(0, 'px');
      a = lengthOf(t, args[0]);
      b = n > 1 ? lengthOf(t, args[1]) : zero;
      c = n > 2 ? lengthOf(t, args[2]) : zero;
      if (a === null || b === null || c === null) return null;
      if (name === 'translatey') return make3('translate', true, zero, a, zero);
      if (name === 'translatez') return make3('translate', false, zero, unitValue(0, 'px'), a);
      return make3('translate', name !== 'translate3d', a, b, c);
    }
    if (name === 'scale' || name === 'scalex' || name === 'scaley' || name === 'scalez' || name === 'scale3d') {
      a = numberOf(t, args[0]);
      b = n > 1 ? numberOf(t, args[1]) : a;
      c = n > 2 ? numberOf(t, args[2]) : unitValue(1, 'number');
      if (a === null || b === null || c === null) return null;
      if (name === 'scalex') return make3('scale', true, a, unitValue(1, 'number'), c);
      if (name === 'scaley') return make3('scale', true, unitValue(1, 'number'), a, c);
      if (name === 'scalez') return make3('scale', false, unitValue(1, 'number'), unitValue(1, 'number'), a);
      return make3('scale', name === 'scale', a, b, c);
    }
    if (name === 'rotate' || name === 'rotatex' || name === 'rotatey' || name === 'rotatez' || name === 'rotate3d') {
      if (name === 'rotate3d') {
        if (n !== 4) return null;
        a = numberOf(t, args[0]);
        b = numberOf(t, args[1]);
        c = numberOf(t, args[2]);
        d = angleOf(t, args[3]);
      } else {
        a = unitValue(name === 'rotatex' ? 1 : 0, 'number');
        b = unitValue(name === 'rotatey' ? 1 : 0, 'number');
        c = unitValue(name === 'rotate' || name === 'rotatez' ? 1 : 0, 'number');
        d = angleOf(t, args[0]);
      }
      if (a === null || b === null || c === null || d === null) return null;
      return make3('rotate', name === 'rotate', a, b, c, d);
    }
    if (name === 'skew' || name === 'skewx' || name === 'skewy') {
      a = angleOf(t, args[0]);
      b = n > 1 ? angleOf(t, args[1]) : unitValue(0, 'deg');
      if (a === null || b === null) return null;
      if (name === 'skew') return make3('skew', true, a, b);
      return make3(name === 'skewx' ? 'skewX' : 'skewY', true, a);
    }
    if (name === 'perspective') {
      if (args[0].to - args[0].from === 4 && t[args[0].from] === IDENT) a = style().keyword(lower(t[args[0].from + 3]));
      else a = lengthOf(t, args[0]);
      return a === null ? null : make3('perspective', false, a);
    }
    return null;
  }

  // The CSSTransformValue of a range of transform functions, or null when one is not read.
  function transformList(t, from, to) {
    var items = [], i = from, end, item;
    while (i < to) {
      if (t[i] === WHITESPACE) {
        i += 4;
        continue;
      }
      if (t[i] !== FUNCTION) return null;
      end = closing(t, i, to);
      item = component(t, lower(t[i + 3]), split(t, i + 4, end, COMMA));
      if (item === null) return null;
      append(items, item);
      i = end + 4;
    }
    return items.length === 0 ? null : transformed().transform(items);
  }

  // ---- The positions.

  // The keyword of a part of a position, or null.
  function placeOf(t, part) {
    var word;
    if (part.to - part.from !== 4 || t[part.from] !== IDENT) return null;
    word = lower(t[part.from + 3]);
    return places[word] === undefined ? null : word;
  }
  // The coordinate of a part: a keyword's place, or its length or percentage.
  function coordinateOf(t, part) {
    var word = placeOf(t, part);
    return word === null ? lengthOf(t, part) : unitValue(places[word], 'percent');
  }
  // The coordinate of an edge's keyword with an offset from it (or null): from the right or bottom, the rest of 100%.
  function fromEdge(word, offset) {
    var full, negated;
    if (offset === null) return unitValue(places[word], 'percent');
    if (word === 'left' || word === 'top') return offset;
    full = unitValue(100, 'percent');
    negated = mathValue(NEGATE, [offset], typeOf(offset));
    return mathValue(SUM, [full, negated], addTypes(typeOf(full), typeOf(offset)));
  }

  // The CSSPositionValue of a range (one to four parts), or null when a part is not read.
  function position(t, from, to) {
    var parts = split(t, from, to, WHITESPACE), x = null, y = null, first, second, word, offset, i;
    if (parts.length === 1) {
      word = placeOf(t, parts[0]);
      if (word === 'top' || word === 'bottom') {
        x = unitValue(50, 'percent');
        y = coordinateOf(t, parts[0]);
      } else {
        x = coordinateOf(t, parts[0]);
        y = unitValue(50, 'percent');
      }
    } else if (parts.length === 2) {
      first = parts[0];
      second = parts[1];
      word = placeOf(t, first);
      if (word === 'top' || word === 'bottom' || placeOf(t, second) === 'left' || placeOf(t, second) === 'right') {
        first = parts[1];
        second = parts[0];
      }
      x = coordinateOf(t, first);
      y = coordinateOf(t, second);
    } else {
      for (i = 0; i < parts.length; i++) {
        word = placeOf(t, parts[i]);
        if (word === null) return null;
        offset = null;
        if (i + 1 < parts.length && placeOf(t, parts[i + 1]) === null) {
          offset = lengthOf(t, parts[++i]);
          if (offset === null) return null;
        }
        if (word === 'left' || word === 'right') x = fromEdge(word, offset);
        else if (word === 'top' || word === 'bottom') y = fromEdge(word, offset);
      }
      // A part that is center leaves its coordinate to the middle.
      if (x === null) x = unitValue(50, 'percent');
      if (y === null) y = unitValue(50, 'percent');
    }
    return x === null || y === null ? null : transformed().position(x, y);
  }

  // ---- reify.

  // The value of one item of a longhand's text, the range of t from "from" to "to", whose text is given.
  function item(property, t, from, to, text) {
    var alone = to - from === 4, word = null, value, source, number;
    if (alone && t[from] === IDENT) {
      word = lower(t[from + 3]);
      if (wide[word]) return style().keyword(word);
      if (named[property]) return spelled(t[from + 3]);
    }
    if (untyped[property] || (single[property] !== undefined && word !== single[property]))
      return opaque(property, text);
    if (positions[property] && (word === null || places[word] !== undefined)) {
      value = position(t, from, to);
      return value === null ? opaque(property, text) : declared(property, value);
    }
    if (word !== null) {
      if (isColor(t[from + 1])) return opaque(property, text);
      // A dashed name keeps its spelling.
      source = t[from + 3];
      return source[0] === '-' && source[1] === '-' ? spelled(source) : style().keyword(word);
    }
    if (property === 'transform') {
      value = transformList(t, from, to);
      return value === null ? opaque(property, text) : declared(property, value);
    }
    if (alone && (t[from] === NUMBER || t[from] === PERCENTAGE || t[from] === DIMENSION)) {
      value = measured(t, from);
      if (value === null) return opaque(property, text);
      number = t[from + 2];
      // An opacity's percentage is its number, and 0 is a length for a property that takes no numbers.
      if (t[from] === PERCENTAGE && (property === 'opacity' || property === 'fill-opacity' ||
          property === 'stroke-opacity' || property === 'flood-opacity' || property === 'stop-opacity'))
        return unitValue(number / 100, 'number');
      if (t[from] === NUMBER && number === 0 && !takesNumber(property)) return unitValue(0, 'px');
      return value;
    }
    value = numeric(t, from, to);
    if (value !== null) return declared(property, value);
    source = urlText(text);
    if (source !== null) return make('CSSImageValue', { __proto__: null, kind: IMAGE, text: source });
    return opaque(property, text);
  }

  // The values of a property's text, as parseAll gives them, or parseProperty's answer when it is not read: 0 for no
  // property and 1 for a value the property does not take.
  function reify(property, text) {
    var info = parseProperty(property, text), t, parts, out = [], name, variable, i;
    if (typeof info !== 'object') return info;
    name = info.name;
    t = tokens(info.text);
    variable = hasVariable(t);
    if (info.custom || variable) {
      if (info.shorthand) return [opaque(name, info.text)];
      return [declared(name, style().unparsed(variable ? fragments(t, 0, t.length) : [info.text]))];
    }
    if (info.shorthand) return [opaque(name, info.text)];
    if (!info.list) return [item(name, t, 0, t.length, info.text)];
    parts = split(t, 0, t.length, COMMA);
    for (i = 0; i < parts.length; i++)
      append(out, item(name, t, parts[i].from, parts[i].to, written(t, parts[i].from, parts[i].to)));
    return out;
  }

  // The values parse and parseAll read, with their errors.
  function read(member, property, text) {
    var name = `${property}`, source = `${text}`, values = reify(name, source), shown;
    if (values === 0) refuse(member, 'CSSStyleValue', 'Invalid property name');
    if (values === 1) {
      shown = name[0] === '-' && name[1] === '-' ? name : lower(name);
      refuse(member, 'CSSStyleValue', `The value provided ('${source}') could not be parsed as a '${shown}'.`);
    }
    return values;
  }

  return {
    __proto__: null,
    // What the groups built on these values use.
    internals: { __proto__: null, reify: reify, parseProperty: parseProperty, takesNumber: takesNumber },
    CSSStyleValue: {
      __proto__: null,
      static_parse: function (property, text) {
        if (arguments.length < 2) refuse('parse', 'CSSStyleValue', count(2, arguments.length));
        return read('parse', property, text)[0];
      },
      static_parseAll: function (property, text) {
        if (arguments.length < 2) refuse('parseAll', 'CSSStyleValue', count(2, arguments.length));
        return read('parseAll', property, text);
      }
    }
  };
})
