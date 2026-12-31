// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The transforms of CSS Typed OM (the transform components and CSSTransformValue) and CSSPositionValue: their
  // checks, their texts and their matrices.  It builds on the functions the group "typed-om" keeps in internals, which
  // hold the records, and takes the matrices ("geometry"), the unit conversions ("typed-om-convert") and keyword
  // values ("typed-om-style") only when one is wanted; this group keeps no state.  Like those groups, it names no
  // global and calls no method of a built-in prototype.
  var core = host.internals('typed-om');
  var rec = core.rec;
  var need = core.need;
  var make = core.make;
  var blank = core.blank;
  var attach = core.attach;
  var indexed = core.indexed;
  var handlerOf = core.handlerOf;
  var sequence = core.sequence;
  var append = core.append;
  var units = core.units;
  var unitValue = core.unitValue;
  var typeOf = core.typeOf;
  var literal = core.literal;
  var prefix = core.prefix;
  var refuse = core.refuse;
  var count = core.count;
  var lower = host.lower;
  var TypeError = host.TypeError;

  // The groups asked for when first used.
  var matrices = null;
  var conversions = null;
  var styles = null;

  // The kinds of records, with the values the group "typed-om" gives them.
  var UNIT = 1;
  var SUM = 2;
  var PRODUCT = 4;
  var NEGATE = 8;
  var INVERT = 16;
  var NUMERIC = 255;
  var KEYWORD = 512;
  var POSITION = 16384;
  var COMPONENT = 32768;
  var TRANSFORM = 65536;

  // The interface of each type of component.
  var names = { __proto__: null, translate: 'CSSTranslate', rotate: 'CSSRotate', scale: 'CSSScale', skew: 'CSSSkew',
    skewX: 'CSSSkewX', skewY: 'CSSSkewY', perspective: 'CSSPerspective', matrix: 'CSSMatrixComponent' };

  // The functions the other math values are written as, by kind.
  var functions = { __proto__: null, 32: 'min', 64: 'max', 128: 'clamp' };

  // The base types of a numeric value's type, as the values' group names them.
  var BASES = ['length', 'angle', 'time', 'frequency', 'resolution', 'flex', 'percent'];

  function geometry() {
    if (matrices === null) matrices = host.internals('geometry');
    return matrices;
  }
  function convert() {
    if (conversions === null) conversions = host.internals('typed-om-convert');
    return conversions;
  }

  // ---- The arguments.

  // Whether the type has the power one of the base type name (none, for a number: null) and nothing else.
  function only(type, name) {
    var i;
    for (i = 0; i < 7; i++) if (type[BASES[i]] !== (BASES[i] === name ? 1 : 0)) return false;
    return true;
  }
  // Whether a numeric value is of the base type (null for a number); where percentages are taken, a percentage and a
  // value whose percentages stand for the base type are too.
  function matches(value, base, percents) {
    var type = typeOf(value);
    if (type.hint !== null) return percents && type.hint === base && only(type, base);
    return only(type, base) || (percents && only(type, 'percent'));
  }
  function setting(member, name) {
    return `Failed to set the '${member}' property on '${name}': `;
  }
  // The argument at a place of a constructor, which must be a numeric value.
  function numericArgument(value, place, name) {
    var record = rec(value);
    if (record === undefined || !(record.kind & NUMERIC))
      refuse(null, name, `parameter ${place} is not of type 'CSSNumericValue'.`);
    return value;
  }
  // The value given to a setter of a numeric value.
  function numericGiven(value, lead) {
    var record = rec(value);
    if (record === undefined || !(record.kind & NUMERIC))
      throw new TypeError(`${lead}Failed to convert value to 'CSSNumericValue'.`);
    return value;
  }
  // A CSSNumberish as a value.
  function numberish(value, lead) {
    var record = rec(value), number;
    if (record !== undefined && record.kind & NUMERIC) return value;
    number = +value;
    if (number - number !== 0) throw new TypeError(`${lead}The provided double value is non-finite.`);
    return unitValue(number, 'number');
  }
  // The length of a perspective: a length, or the keyword none (given as itself or as a string).
  function perspectiveLength(value, lead) {
    var record = rec(value), given;
    if (record === undefined) {
      given = `${value}`;
      if (lower(given) === 'none') {
        if (styles === null) styles = host.internals('typed-om-style');
        return styles.keyword(given);
      }
    } else if (record.kind & NUMERIC) {
      if (matches(value, 'length', false)) return value;
    } else if (record.kind === KEYWORD && lower(record.value) === 'none') {
      return value;
    }
    throw new TypeError(`${lead}Must pass length or none to CSSPerspective`);
  }

  // ---- The records.

  // A component of a type; a, b, c and d are its values in the order its constructor takes them.
  function componentRecord(type, is2D, a, b, c, d) {
    return { __proto__: null, kind: COMPONENT, type: type, is2D: is2D, a: a, b: b, c: c, d: d };
  }
  // The record of a receiver that is a component of the type.
  function partOf(receiver, type) {
    var record = need(receiver, COMPONENT);
    if (record.type !== type) throw new TypeError('Illegal invocation');
    return record;
  }
  // A component of an iterable or an assignment to an index, or undefined.
  function componentItem(value) {
    var record = rec(value);
    return record !== undefined && record.kind === COMPONENT ? value : undefined;
  }
  var handler = handlerOf('CSSTransformValue', componentItem, 'CSSTransformComponent');

  // Makers that check nothing, for the groups that read values from text.
  function componentValue(type, is2D, a, b, c, d) {
    return make(names[type], componentRecord(type, is2D, a, b, c, d));
  }
  function transformRecord(items) {
    return { __proto__: null, kind: TRANSFORM, items: items };
  }
  function transformValue(items) {
    return indexed(blank('CSSTransformValue'), transformRecord(items), handler);
  }
  function positionRecord(x, y) {
    return { __proto__: null, kind: POSITION, x: x, y: y };
  }
  function positionValue(x, y) {
    return make('CSSPositionValue', positionRecord(x, y));
  }

  // ---- The texts.

  // Adds the terms of a sum, or the factors of a product, to the list of their key in groups.  A sum in a sum and a
  // product in a product give theirs, and what is taken away from a sum changes its sign.  The keys are in the order
  // the terms are written in: numbers, percentages, dimensions by the canonical unit's name, then the rest.
  function collect(object, kind, negative, groups, keys) {
    var record = rec(object), unit = units[record.unit], name, key, i;
    if (record.kind === kind) {
      for (i = 0; i < record.values.length; i++) collect(record.values[i], kind, negative, groups, keys);
      return;
    }
    if (record.kind === NEGATE && kind === SUM) return collect(record.values[0], kind, !negative, groups, keys);
    name = unit === undefined ? null : unit.to;
    key = name === null ? '3' : name === 'number' ? '0' : name === 'percent' ? '1' : `2${name}`;
    if (groups[key] === undefined) {
      groups[key] = [];
      append(keys, key);
      for (i = keys.length - 1; i > 0 && key < keys[i - 1]; i--) keys[i] = keys[i - 1];
      keys[i] = key;
    }
    append(groups[key], name === null ? { __proto__: null, object: object, value: negative ? -1 : 1 } :
      { __proto__: null, object: null, value: record.value * (negative ? -unit.factor : unit.factor), unit: name });
  }
  // The text of a math value between open and close, as a property's value has it: the terms and factors in order.
  function ordered(object, open, close) {
    var record = rec(object), kind = record.kind, groups = { __proto__: null }, keys = [], list = [], body = '';
    var item, minus, operator, written, i, j;
    if (functions[kind] !== undefined) {
      for (i = 0; i < record.values.length; i++) body = `${body}${i === 0 ? '' : ', '}${ordered(record.values[i], '', '')}`;
      return `${functions[kind]}(${body})`;
    }
    if (kind === INVERT) return `${open}1 / ${ordered(record.values[0], '(', ')')}${close}`;
    collect(object, kind === PRODUCT ? PRODUCT : SUM, false, groups, keys);
    for (i = 0; i < keys.length; i++) for (j = 0; j < groups[keys[i]].length; j++) append(list, groups[keys[i]][j]);
    item = list[0];
    if (list.length === 1 && item.object !== null)
      return item.value > 0 ? ordered(item.object, open, close) : `${open}-1 * ${ordered(item.object, '(', ')')}${close}`;
    if (list.length === 1 && open === '(') return literal(item.value, item.unit, false);
    for (i = 0; i < list.length; i++) {
      item = list[i];
      minus = kind !== PRODUCT && item.value < 0;
      operator = i === 0 ? '' : kind === PRODUCT ? ' * ' : minus ? ' - ' : ' + ';
      if (item.object === null) {
        written = literal(minus && i > 0 ? -item.value : item.value, item.unit, false);
      } else if (kind === PRODUCT && i > 0 && rec(item.object).kind === INVERT) {
        operator = ' / ';
        written = ordered(rec(item.object).values[0], '(', ')');
      } else {
        written = ordered(item.object, '(', ')');
        if (minus && i === 0) written = `(-1 * ${written})`;
      }
      body = `${body}${operator}${written}`;
    }
    return `${open}${body}${close}`;
  }
  // The text of a value that a component or a position holds.  The style engine puts an exact one in order itself.
  function held(value, exact) {
    return exact || rec(value).kind === UNIT ? core.text(value, 0, exact) : ordered(value, 'calc(', ')');
  }
  function entry(value, exact) {
    return literal(value, 'number', exact);
  }
  function write(record, exact) {
    var type = record.type, a = record.a, b = record.b, c = record.c, d = record.d, other, m, out, i;
    if (type === 'translate') {
      if (record.is2D) return `translate(${held(a, exact)}, ${held(b, exact)})`;
      return `translate3d(${held(a, exact)}, ${held(b, exact)}, ${held(c, exact)})`;
    }
    if (type === 'rotate') {
      if (record.is2D) return `rotate(${held(d, exact)})`;
      return `rotate3d(${held(a, exact)}, ${held(b, exact)}, ${held(c, exact)}, ${held(d, exact)})`;
    }
    if (type === 'scale') {
      if (record.is2D) return `scale(${held(a, exact)}, ${held(b, exact)})`;
      return `scale3d(${held(a, exact)}, ${held(b, exact)}, ${held(c, exact)})`;
    }
    if (type === 'skew') {
      other = rec(b);
      if (other.kind === UNIT && other.value === 0) return `skew(${held(a, exact)})`;
      return `skew(${held(a, exact)}, ${held(b, exact)})`;
    }
    if (type === 'skewX') return `skewX(${held(a, exact)})`;
    if (type === 'skewY') return `skewY(${held(a, exact)})`;
    if (type === 'perspective') {
      other = rec(a);
      if (other.kind === KEYWORD) return 'perspective(none)';
      if (other.kind === UNIT && other.value < 0) return `perspective(calc(${held(a, exact)}))`;
      return `perspective(${held(a, exact)})`;
    }
    // The matrix, which the object the component holds has at this time.
    m = geometry().read(a).m;
    if (record.is2D)
      return `matrix(${entry(m[0], exact)}, ${entry(m[1], exact)}, ${entry(m[4], exact)}, ${entry(m[5], exact)}, ${entry(m[12], exact)}, ${entry(m[13], exact)})`;
    out = entry(m[0], exact);
    for (i = 1; i < 16; i++) out = `${out}, ${entry(m[i], exact)}`;
    return `matrix3d(${out})`;
  }
  // The text of a transform, a position or a component; exact is for the style engine.
  function text(object, exact) {
    var record = rec(object), items, out, i;
    if (record.kind === COMPONENT) return write(record, exact);
    if (record.kind === POSITION) return `${held(record.x, exact)} ${held(record.y, exact)}`;
    items = record.items;
    out = write(rec(items[0]), exact);
    for (i = 1; i < items.length; i++) out = `${out} ${write(rec(items[i]), exact)}`;
    return out;
  }

  // ---- The matrices.

  // The number a value of a component comes to in the unit, or a TypeError of the toMatrix of the interface where.
  function amount(value, unit, where) {
    var given = convert().amount(value, unit);
    if (given === null) refuse('toMatrix', where, 'Cannot create matrix if units are not compatible with px');
    return given;
  }
  // The matrix of a component as { m, flat }.
  function matrixOf(record, where) {
    var type = record.type, a = record.a, b = record.b, c = record.c, d = record.d, g = geometry(), m, source, i;
    if (type === 'translate') {
      m = g.translation(amount(a, 'px', where), amount(b, 'px', where), record.is2D ? 0 : amount(c, 'px', where));
    } else if (type === 'rotate') {
      m = record.is2D ? g.rotation(0, 0, 1, amount(d, 'deg', where)) :
        g.rotation(amount(a, 'number', where), amount(b, 'number', where), amount(c, 'number', where),
          amount(d, 'deg', where));
    } else if (type === 'scale') {
      m = g.scaling(amount(a, 'number', where), amount(b, 'number', where),
        record.is2D ? 1 : amount(c, 'number', where));
    } else if (type === 'skew') {
      m = g.skewing(amount(a, 'deg', where), amount(b, 'deg', where));
    } else if (type === 'skewX') {
      m = g.skewing(amount(a, 'deg', where), 0);
    } else if (type === 'skewY') {
      m = g.skewing(0, amount(a, 'deg', where));
    } else if (type === 'perspective') {
      // The distance must be a length, though the matrix is the identity whatever it is, as in other browsers.
      if (rec(a).kind !== KEYWORD) amount(a, 'px', where);
      m = g.identity();
    } else {
      source = g.read(a).m;
      m = g.identity();
      if (record.is2D) {
        m[0] = source[0];
        m[1] = source[1];
        m[4] = source[4];
        m[5] = source[5];
        m[12] = source[12];
        m[13] = source[13];
      } else {
        for (i = 0; i < 16; i++) m[i] = source[i];
      }
    }
    return { __proto__: null, m: m, flat: g.is2DValues(m) };
  }

  // ---- The members.

  // A getter of a value of a component of the type.
  function getter(type, slot) {
    return function (receiver) {
      return partOf(receiver, type)[slot];
    };
  }
  // A setter of a numeric value of the base type, with the message for another one.
  function numericSetter(type, slot, member, base, percents, message) {
    return function (receiver, value) {
      var record = partOf(receiver, type), lead = setting(member, names[type]), given = numericGiven(value, lead);
      if (!matches(given, base, percents)) throw new TypeError(`${lead}${message}`);
      record[slot] = given;
    };
  }
  // A setter of a number (a CSSNumberish).
  function numberSetter(type, slot, member) {
    return function (receiver, value) {
      var record = partOf(receiver, type), lead = setting(member, names[type]), given = numberish(value, lead);
      if (!matches(given, null, false)) throw new TypeError(`${lead}Must specify a number unit`);
      record[slot] = given;
    };
  }
  function angleSetter(type, slot, member) {
    return numericSetter(type, slot, member, 'angle', false, 'Must specify an angle unit');
  }
  // The constructor of a skew along one axis.
  function skewOne(type) {
    return function (object, angle) {
      var name = names[type], given = arguments.length - 1;
      if (given < 1) refuse(null, name, count(1, given));
      numericArgument(angle, 1, name);
      if (!matches(angle, 'angle', false)) refuse(null, name, `${name} does not support non-angles`);
      attach(object, componentRecord(type, true, angle));
    };
  }

  // A position's coordinate, which is a length or a percentage.
  function coordinate(value, lead, axis) {
    if (!matches(value, 'length', true))
      throw new TypeError(`${lead}Must pass length or percentage to ${axis} in CSSPositionValue`);
    return value;
  }
  function positionSetter(axis) {
    return function (receiver, value) {
      var record = need(receiver, POSITION), lead = setting(axis, 'CSSPositionValue');
      record[axis] = coordinate(numericGiven(value, lead), lead, axis);
    };
  }

  return {
    __proto__: null,
    // What the groups built on these values use.
    internals: {
      __proto__: null,
      text: text,
      component: componentValue,
      transform: transformValue,
      position: positionValue
    },
    CSSTransformComponent: {
      __proto__: null,
      get_is2D: function (receiver) {
        return need(receiver, COMPONENT).is2D;
      },
      set_is2D: function (receiver, value) {
        var record = need(receiver, COMPONENT), type = record.type;
        // A skew is always 2D and a perspective never is.
        if (type === 'skew' || type === 'skewX' || type === 'skewY' || type === 'perspective') return;
        record.is2D = !!value;
      },
      toMatrix: function (receiver) {
        var matrix = matrixOf(need(receiver, COMPONENT), 'CSSTransformComponent');
        return geometry().give(matrix.m, matrix.flat);
      },
      toString: function (receiver) {
        return write(need(receiver, COMPONENT), false);
      }
    },
    CSSTranslate: {
      __proto__: null,
      construct: function (object, x, y, z) {
        var given = arguments.length - 1;
        if (given < 2) refuse(null, 'CSSTranslate', count(2, given));
        numericArgument(x, 1, 'CSSTranslate');
        numericArgument(y, 2, 'CSSTranslate');
        if (z === undefined) {
          if (!matches(x, 'length', true) || !matches(y, 'length', true))
            refuse(null, 'CSSTranslate', 'Must pass length or percentage to X and Y of CSSTranslate');
          attach(object, componentRecord('translate', true, x, y, unitValue(0, 'px')));
          return;
        }
        numericArgument(z, 3, 'CSSTranslate');
        if (!matches(x, 'length', true) || !matches(y, 'length', true) || !matches(z, 'length', false))
          refuse(null, 'CSSTranslate', 'Must pass length or percentage to X, Y and Z of CSSTranslate');
        attach(object, componentRecord('translate', false, x, y, z));
      },
      get_x: getter('translate', 'a'),
      set_x: numericSetter('translate', 'a', 'x', 'length', true, 'Must pass length or percentage to X of CSSTranslate'),
      get_y: getter('translate', 'b'),
      set_y: numericSetter('translate', 'b', 'y', 'length', true, 'Must pass length or percent to Y of CSSTranslate'),
      get_z: getter('translate', 'c'),
      set_z: numericSetter('translate', 'c', 'z', 'length', false, 'Must pass length to Z of CSSTranslate')
    },
    CSSRotate: {
      __proto__: null,
      construct: function (object, first, second, third, fourth) {
        var given = arguments.length - 1, lead = prefix(null, 'CSSRotate'), x, y, z;
        if (given === 0) refuse(null, 'CSSRotate', count(1, 0));
        if (given === 2 || given === 3) refuse(null, 'CSSRotate', 'Overload resolution failed.');
        if (given === 1) {
          numericArgument(first, 1, 'CSSRotate');
          if (!matches(first, 'angle', false)) refuse(null, 'CSSRotate', 'Must pass an angle to CSSRotate');
          attach(object, componentRecord('rotate', true, unitValue(0, 'number'), unitValue(0, 'number'),
            unitValue(1, 'number'), first));
          return;
        }
        // All the arguments are converted before any unit is checked.
        x = numberish(first, lead);
        y = numberish(second, lead);
        z = numberish(third, lead);
        numericArgument(fourth, 4, 'CSSRotate');
        if (!matches(x, null, false) || !matches(y, null, false) || !matches(z, null, false))
          refuse(null, 'CSSRotate', 'Must specify an number unit');
        if (!matches(fourth, 'angle', false)) refuse(null, 'CSSRotate', 'Must pass an angle to CSSRotate');
        attach(object, componentRecord('rotate', false, x, y, z, fourth));
      },
      get_x: getter('rotate', 'a'),
      set_x: numberSetter('rotate', 'a', 'x'),
      get_y: getter('rotate', 'b'),
      set_y: numberSetter('rotate', 'b', 'y'),
      get_z: getter('rotate', 'c'),
      set_z: numberSetter('rotate', 'c', 'z'),
      get_angle: getter('rotate', 'd'),
      set_angle: numericSetter('rotate', 'd', 'angle', 'angle', false, 'Must pass an angle to CSSRotate')
    },
    CSSScale: {
      __proto__: null,
      construct: function (object, first, second, third) {
        var given = arguments.length - 1, lead = prefix(null, 'CSSScale'), x, y, z;
        if (given < 2) refuse(null, 'CSSScale', count(2, given));
        x = numberish(first, lead);
        y = numberish(second, lead);
        if (third === undefined) {
          if (!matches(x, null, false) || !matches(y, null, false))
            refuse(null, 'CSSScale', 'Must specify an number unit');
          attach(object, componentRecord('scale', true, x, y, unitValue(1, 'number')));
          return;
        }
        z = numberish(third, lead);
        if (!matches(x, null, false) || !matches(y, null, false) || !matches(z, null, false))
          refuse(null, 'CSSScale', 'Must specify a number for X, Y and Z');
        attach(object, componentRecord('scale', false, x, y, z));
      },
      get_x: getter('scale', 'a'),
      set_x: numberSetter('scale', 'a', 'x'),
      get_y: getter('scale', 'b'),
      set_y: numberSetter('scale', 'b', 'y'),
      get_z: getter('scale', 'c'),
      set_z: numberSetter('scale', 'c', 'z')
    },
    CSSSkew: {
      __proto__: null,
      construct: function (object, ax, ay) {
        var given = arguments.length - 1;
        if (given < 2) refuse(null, 'CSSSkew', count(2, given));
        numericArgument(ax, 1, 'CSSSkew');
        numericArgument(ay, 2, 'CSSSkew');
        if (!matches(ax, 'angle', false) || !matches(ay, 'angle', false))
          refuse(null, 'CSSSkew', 'CSSSkew does not support non-angles');
        attach(object, componentRecord('skew', true, ax, ay));
      },
      get_ax: getter('skew', 'a'),
      set_ax: angleSetter('skew', 'a', 'ax'),
      get_ay: getter('skew', 'b'),
      set_ay: angleSetter('skew', 'b', 'ay')
    },
    CSSSkewX: {
      __proto__: null,
      construct: skewOne('skewX'),
      get_ax: getter('skewX', 'a'),
      set_ax: angleSetter('skewX', 'a', 'ax')
    },
    CSSSkewY: {
      __proto__: null,
      construct: skewOne('skewY'),
      get_ay: getter('skewY', 'a'),
      set_ay: angleSetter('skewY', 'a', 'ay')
    },
    CSSPerspective: {
      __proto__: null,
      construct: function (object, length) {
        if (arguments.length < 2) refuse(null, 'CSSPerspective', count(1, 0));
        attach(object, componentRecord('perspective', false, perspectiveLength(length, prefix(null, 'CSSPerspective'))));
      },
      get_length: getter('perspective', 'a'),
      set_length: function (receiver, value) {
        var record = partOf(receiver, 'perspective');
        record.a = perspectiveLength(value, setting('length', 'CSSPerspective'));
      }
    },
    CSSMatrixComponent: {
      __proto__: null,
      construct: function (object, matrix, options) {
        var source, flat, values, i;
        if (arguments.length < 2) refuse(null, 'CSSMatrixComponent', count(1, 0));
        source = geometry().read(matrix);
        if (source === null) refuse(null, 'CSSMatrixComponent', "parameter 1 is not of type 'DOMMatrixReadOnly'.");
        if (options !== undefined && options !== null && typeof options !== 'object' && typeof options !== 'function')
          refuse(null, 'CSSMatrixComponent', "The provided value is not of type 'CSSMatrixComponentOptions'.");
        flat = options === undefined || options === null ? undefined : options.is2D;
        flat = flat === undefined ? source.is2D : !!flat;
        // The component holds a DOMMatrix of its own, which keeps the matrix's numbers and whether it is 2D.
        values = geometry().identity();
        for (i = 0; i < 16; i++) values[i] = source.m[i];
        attach(object, componentRecord('matrix', flat, geometry().give(values, source.is2D)));
      },
      get_matrix: getter('matrix', 'a'),
      set_matrix: function (receiver, value) {
        var record = partOf(receiver, 'matrix'), source = geometry().read(value);
        if (source === null || !source.mutable)
          throw new TypeError(`${setting('matrix', 'CSSMatrixComponent')}Failed to convert value to 'DOMMatrix'.`);
        record.a = value;
      }
    },
    CSSTransformValue: {
      __proto__: null,
      construct: function (object, transforms) {
        var list;
        if (arguments.length < 2) refuse(null, 'CSSTransformValue', count(1, 0));
        list = sequence(transforms, 'CSSTransformValue', function (value) {
          var item = componentItem(value);
          if (item === undefined)
            refuse(null, 'CSSTransformValue', "Failed to convert value to 'CSSTransformComponent'.");
          return item;
        });
        if (list.length === 0) refuse(null, 'CSSTransformValue', 'CSSTransformValue must have at least one component');
        return indexed(object, transformRecord(list), handler);
      },
      get_length: function (receiver) {
        return need(receiver, TRANSFORM).items.length;
      },
      get_is2D: function (receiver) {
        var items = need(receiver, TRANSFORM).items, i;
        for (i = 0; i < items.length; i++) if (!rec(items[i]).is2D) return false;
        return true;
      },
      toMatrix: function (receiver) {
        var items = need(receiver, TRANSFORM).items, g = geometry(), m = g.identity(), flat = true, next, i;
        for (i = 0; i < items.length; i++) {
          next = matrixOf(rec(items[i]), 'CSSTransformValue');
          flat = flat && next.flat;
          m = g.multiplied(m, next.m, flat);
        }
        return g.give(m, g.is2DValues(m));
      }
    },
    CSSPositionValue: {
      __proto__: null,
      construct: function (object, x, y) {
        var given = arguments.length - 1, lead = prefix(null, 'CSSPositionValue');
        if (given < 2) refuse(null, 'CSSPositionValue', count(2, given));
        numericArgument(x, 1, 'CSSPositionValue');
        numericArgument(y, 2, 'CSSPositionValue');
        attach(object, positionRecord(coordinate(x, lead, 'x'), coordinate(y, lead, 'y')));
      },
      get_x: function (receiver) {
        return need(receiver, POSITION).x;
      },
      set_x: positionSetter('x'),
      get_y: function (receiver) {
        return need(receiver, POSITION).y;
      },
      set_y: positionSetter('y')
    }
  };
})
