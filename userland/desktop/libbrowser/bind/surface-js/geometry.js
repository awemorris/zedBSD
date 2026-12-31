// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The implementation of the geometry types of Geometry Interfaces Module Level 1 (DOMPointReadOnly, DOMPoint,
  // DOMQuad, DOMMatrixReadOnly, DOMMatrix): one object of functions by interface and member, each taking the receiver
  // first (a static one takes the arguments only, and construct takes the new object).  The values of an object are in
  // a record in a WeakMap, which the page never sees.  The source names no global (the page may have replaced them)
  // and calls no method of a built-in prototype (the page may have changed them): the engine's functions come in with
  // host.  Arrays are written as literals and only their existing elements are assigned, so that no setter a page put
  // on Array.prototype is reached.
  var call = host.call;
  var create = host.create;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var symbolIterator = host.symbolIterator;
  var records = host.registry(new host.WeakMap());
  var prototypes = { __proto__: null };
  var sin = host.sin;
  var cos = host.cos;
  var tan = host.tan;
  var sqrt = host.sqrt;
  var atan2 = host.atan2;
  var PI = 3.141592653589793;

  // The kinds of records.
  var POINT = 1;
  var QUAD = 2;
  var MATRIX = 3;

  // The kinds of tokens host.tokens gives.
  var IDENT = 1;
  var FUNCTION = 2;
  var NUMBER = 3;
  var PERCENTAGE = 4;
  var DIMENSION = 5;
  var WHITESPACE = 6;
  var COMMA = 7;
  var CLOSE_PAREN = 8;

  function isObject(value) {
    return value !== null && (typeof value === 'object' || typeof value === 'function');
  }

  // The record of a receiver of the kind (and of the mutable interface when mutable), or a TypeError.
  function need(receiver, kind, mutable) {
    var record = call(weakMapGet, records, receiver);
    if (record === undefined || record.kind !== kind || (mutable && !record.mutable)) throw new TypeError('Illegal invocation');
    return record;
  }

  function recordName(record) {
    if (record.kind === POINT) return record.mutable ? 'DOMPoint' : 'DOMPointReadOnly';
    if (record.kind === QUAD) return 'DOMQuad';
    return record.mutable ? 'DOMMatrix' : 'DOMMatrixReadOnly';
  }

  function attach(object, record) {
    call(weakMapSet, records, object, record);
    host.brand(object, recordName(record));
    return object;
  }

  // A new object of an interface of the group, with its record.
  function make(name, record) {
    var prototype = prototypes[name];
    if (prototype === undefined) prototype = prototypes[name] = host.prototype(name);
    return attach(create(prototype), record);
  }

  // What the text of an error begins with: the method's, or the construction's when method is null.
  function prefix(method, type) {
    if (method === null) return `Failed to construct '${type}': `;
    return `Failed to execute '${method}' on '${type}': `;
  }

  // Whether a value is one that has no number.
  function unnumbered(value) {
    return typeof value === 'symbol' || typeof value === 'bigint';
  }

  function cannot(value) {
    if (typeof value === 'symbol') return 'Cannot convert a Symbol value to a number';
    return 'Cannot convert a BigInt value to a number';
  }

  // An unrestricted double argument, fallback when it is left out.
  function number(value, fallback, method, type) {
    if (value === undefined) return fallback;
    if (unnumbered(value)) throw new TypeError(`${prefix(method, type)}${cannot(value)}`);
    return +value;
  }

  // The value given to an attribute's setter.
  function setterNumber(value, name, type) {
    if (unnumbered(value)) throw new TypeError(`Failed to set the '${name}' property on '${type}': ${cannot(value)}`);
    return +value;
  }

  // A member's value converted to a number.
  function memberNumber(value, name, dictionaryName, method, type) {
    if (unnumbered(value))
      throw new TypeError(`${prefix(method, type)}Failed to read the '${name}' property from '${dictionaryName}': ${cannot(value)}`);
    return +value;
  }

  // A number member of a dictionary, fallback when it is left out.
  function member(init, name, fallback, dictionaryName, method, type) {
    var value = init[name];
    if (value === undefined) return fallback;
    return memberNumber(value, name, dictionaryName, method, type);
  }

  // A dictionary argument: no members for undefined and null, or an object.
  function dictionary(value, dictionaryName, method, type) {
    if (value === undefined || value === null) return { __proto__: null };
    if (!isObject(value)) throw new TypeError(`${prefix(method, type)}The provided value is not of type '${dictionaryName}'.`);
    return value;
  }

  // ---- Points and quadrilaterals.

  function pointRecord(mutable, x, y, z, w) {
    return { __proto__: null, kind: POINT, mutable: mutable, x: x, y: y, z: z, w: w };
  }

  // The record of a DOMPointInit (its members are read in the order WebIDL reads them: w, x, y, z).
  function readPoint(other, method, type) {
    var init = dictionary(other, 'DOMPointInit', method, type);
    var w = member(init, 'w', 1, 'DOMPointInit', method, type);
    var x = member(init, 'x', 0, 'DOMPointInit', method, type);
    var y = member(init, 'y', 0, 'DOMPointInit', method, type);
    var z = member(init, 'z', 0, 'DOMPointInit', method, type);
    return pointRecord(true, x, y, z, w);
  }

  // A new DOMPoint or DOMPointReadOnly with the values of a point's record.
  function makePoint(name, record) {
    record.mutable = name === 'DOMPoint';
    return make(name, record);
  }

  // The point the matrix takes a point to, as a new DOMPoint.
  function transform(m, x, y, z, w) {
    return make('DOMPoint', pointRecord(true,
      m[0] * x + m[4] * y + m[8] * z + m[12] * w, m[1] * x + m[5] * y + m[9] * z + m[13] * w,
      m[2] * x + m[6] * y + m[10] * z + m[14] * w, m[3] * x + m[7] * y + m[11] * z + m[15] * w));
  }

  function quadRecord(p1, p2, p3, p4) {
    return { __proto__: null, kind: QUAD, mutable: false, p1: p1, p2: p2, p3: p3, p4: p4 };
  }

  // The NaN-safe minimum and maximum (-0 is less than 0).
  function least(a, b) {
    if (a !== a || b !== b) return 0 / 0;
    if (a < b) return a;
    if (b < a) return b;
    return a === 0 && 1 / a < 0 ? a : b;
  }

  function greatest(a, b) {
    if (a !== a || b !== b) return 0 / 0;
    if (a > b) return a;
    if (b > a) return b;
    return a === 0 && 1 / a < 0 ? b : a;
  }

  function quadBounds(quad) {
    var a = call(weakMapGet, records, quad.p1);
    var b = call(weakMapGet, records, quad.p2);
    var c = call(weakMapGet, records, quad.p3);
    var d = call(weakMapGet, records, quad.p4);
    var left = least(least(a.x, b.x), least(c.x, d.x));
    var top = least(least(a.y, b.y), least(c.y, d.y));
    var right = greatest(greatest(a.x, b.x), greatest(c.x, d.x));
    var bottom = greatest(greatest(a.y, b.y), greatest(c.y, d.y));
    return host.rect(left, top, right - left, bottom - top);
  }

  function newPoint(x, y) {
    return make('DOMPoint', pointRecord(true, x, y, 0, 1));
  }

  function quadOfRect(other) {
    var init = dictionary(other, 'DOMRectInit', 'fromRect', 'DOMQuad');
    var height = member(init, 'height', 0, 'DOMRectInit', 'fromRect', 'DOMQuad');
    var width = member(init, 'width', 0, 'DOMRectInit', 'fromRect', 'DOMQuad');
    var x = member(init, 'x', 0, 'DOMRectInit', 'fromRect', 'DOMQuad');
    var y = member(init, 'y', 0, 'DOMRectInit', 'fromRect', 'DOMQuad');
    return make('DOMQuad', quadRecord(newPoint(x, y), newPoint(x + width, y), newPoint(x + width, y + height),
      newPoint(x, y + height)));
  }

  // A new point of a quadrilateral with the values of a DOMPointInit.
  function quadPoint(value, method) {
    return makePoint('DOMPoint', readPoint(value, method, 'DOMQuad'));
  }

  // The point of a member of a DOMQuadInit, whose name is part of the error for a value that is no dictionary.
  function quadMember(init, name) {
    var value = init[name];
    if (value !== undefined && value !== null && !isObject(value))
      throw new TypeError(`${prefix('fromQuad', 'DOMQuad')}Failed to read the '${name}' property from 'DOMQuadInit': The provided value is not of type 'DOMPointInit'.`);
    return quadPoint(value, 'fromQuad');
  }

  // ---- Matrices: sixteen numbers in the order of matrix3d() (m11 to m14, then m21 to m24, and so on: column by
  // column), and whether the matrix is a 2D one.

  var NAMES = ['m11', 'm12', 'm13', 'm14', 'm21', 'm22', 'm23', 'm24', 'm31', 'm32', 'm33', 'm34', 'm41', 'm42', 'm43', 'm44'];
  // The 2D names of six of them, their 3D names, places and default values.
  var SHORT_NAMES = ['a', 'b', 'c', 'd', 'e', 'f'];
  var LONG_NAMES = ['m11', 'm12', 'm21', 'm22', 'm41', 'm42'];
  var SHORT_PLACES = [0, 1, 4, 5, 12, 13];
  var SHORT_DEFAULTS = [1, 0, 0, 1, 0, 0];
  // The members of a DOMMatrixInit in the order WebIDL reads them; the first twelve are DOMMatrix2DInit's.
  var INIT_ORDER = ['a', 'b', 'c', 'd', 'e', 'f', 'm11', 'm12', 'm21', 'm22', 'm41', 'm42', 'is2D',
    'm13', 'm14', 'm23', 'm24', 'm31', 'm32', 'm33', 'm34', 'm43', 'm44'];

  function zeros() {
    return [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
  }

  function identity() {
    return [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1];
  }

  function from2D(a, b, c, d, e, f) {
    return [a, b, 0, 0, c, d, 0, 0, 0, 0, 1, 0, e, f, 0, 1];
  }

  // The product A x B of two matrices kept column by column.
  function product(a, b) {
    var out = zeros(), column, row;
    for (column = 0; column < 4; column++)
      for (row = 0; row < 4; row++)
        out[column * 4 + row] = a[row] * b[column * 4] + a[4 + row] * b[column * 4 + 1] + a[8 + row] * b[column * 4 + 2] +
          a[12 + row] * b[column * 4 + 3];
    return out;
  }

  function translation(x, y, z) {
    var m = identity();
    m[12] = x;
    m[13] = y;
    m[14] = z;
    return m;
  }

  function scaling(x, y, z) {
    var m = identity();
    m[0] = x;
    m[5] = y;
    m[10] = z;
    return m;
  }

  // The rotation of an angle in degrees about an axis, as CSS rotate3d() makes it (no rotation when the axis has no
  // length).
  function rotation(x, y, z, degrees) {
    var length = sqrt(x * x + y * y + z * z), angle = degrees * PI / 180, turned, s, c, t, m = identity();
    if (length === 0 || degrees === 0) return m;
    x /= length;
    y /= length;
    z /= length;
    s = sin(angle);
    c = cos(angle);
    // A multiple of 90 degrees is exact.
    if (degrees % 90 === 0) {
      turned = (degrees % 360 + 360) % 360;
      s = turned === 90 ? 1 : turned === 270 ? -1 : 0;
      c = turned === 0 ? 1 : turned === 180 ? -1 : 0;
    }
    t = 1 - c;
    m[0] = t * x * x + c;
    m[1] = t * x * y + s * z;
    m[2] = t * x * z - s * y;
    m[4] = t * x * y - s * z;
    m[5] = t * y * y + c;
    m[6] = t * y * z + s * x;
    m[8] = t * x * z + s * y;
    m[9] = t * y * z - s * x;
    m[10] = t * z * z + c;
    return m;
  }

  function skewing(x, y) {
    var m = identity();
    m[4] = tan(x * PI / 180);
    m[1] = tan(y * PI / 180);
    return m;
  }

  // The inverse by cofactors, or null when the matrix has none.
  function inverse(m) {
    var s0 = m[0] * m[5] - m[4] * m[1], s1 = m[0] * m[6] - m[4] * m[2], s2 = m[0] * m[7] - m[4] * m[3];
    var s3 = m[1] * m[6] - m[5] * m[2], s4 = m[1] * m[7] - m[5] * m[3], s5 = m[2] * m[7] - m[6] * m[3];
    var c5 = m[10] * m[15] - m[14] * m[11], c4 = m[9] * m[15] - m[13] * m[11], c3 = m[9] * m[14] - m[13] * m[10];
    var c2 = m[8] * m[15] - m[12] * m[11], c1 = m[8] * m[14] - m[12] * m[10], c0 = m[8] * m[13] - m[12] * m[9];
    var det = s0 * c5 - s1 * c4 + s2 * c3 + s3 * c2 - s4 * c1 + s5 * c0, out, i;
    // No inverse when the determinant is an infinity or NaN, or has no finite reciprocal (zero, or a subnormal number
    // too small to divide by).
    if (det - det !== 0 || 1 / det - 1 / det !== 0) return null;
    out = [
      m[5] * c5 - m[6] * c4 + m[7] * c3, -m[1] * c5 + m[2] * c4 - m[3] * c3, m[13] * s5 - m[14] * s4 + m[15] * s3,
      -m[9] * s5 + m[10] * s4 - m[11] * s3,
      -m[4] * c5 + m[6] * c2 - m[7] * c1, m[0] * c5 - m[2] * c2 + m[3] * c1, -m[12] * s5 + m[14] * s2 - m[15] * s1,
      m[8] * s5 - m[10] * s2 + m[11] * s1,
      m[4] * c4 - m[5] * c2 + m[7] * c0, -m[0] * c4 + m[1] * c2 - m[3] * c0, m[12] * s4 - m[13] * s2 + m[15] * s0,
      -m[8] * s4 + m[9] * s2 - m[11] * s0,
      -m[4] * c3 + m[5] * c1 - m[6] * c0, m[0] * c3 - m[1] * c1 + m[2] * c0, -m[12] * s3 + m[13] * s1 - m[14] * s0,
      m[8] * s3 - m[9] * s1 + m[10] * s0];
    for (i = 0; i < 16; i++) out[i] /= det;
    return out;
  }

  // Whether the sixteen numbers have only what a 2D matrix may (0 or -0 and 1 elsewhere).
  function is2DValues(m) {
    return m[2] === 0 && m[3] === 0 && m[6] === 0 && m[7] === 0 && m[8] === 0 && m[9] === 0 && m[11] === 0 &&
      m[14] === 0 && m[10] === 1 && m[15] === 1;
  }

  function matrixRecord(mutable, m, flat) {
    return { __proto__: null, kind: MATRIX, mutable: mutable, m: m, is2D: flat };
  }

  function makeMatrix(name, m, flat) {
    return make(name, matrixRecord(name === 'DOMMatrix', m, flat));
  }

  // A mutable record with a matrix's values, which the read-only operations change and give.
  function copy(record) {
    var values = zeros(), i;
    for (i = 0; i < 16; i++) values[i] = record.m[i];
    return matrixRecord(true, values, record.is2D);
  }

  // The record an operation changes: the receiver's for the ...Self ones, else a copy.
  function target(record, changes) {
    return changes ? record : copy(record);
  }

  function give(record) {
    return make('DOMMatrix', record);
  }

  // The product of two matrices; when both are 2D ones only their six numbers take part, so that a NaN or an infinity
  // does not spread to the others, which stay those of a 2D matrix.
  function multiplied(a, b, flat) {
    var out, i;
    if (!flat) return product(a, b);
    out = identity();
    for (i = 0; i < 2; i++) {
      out[i] = a[i] * b[0] + a[4 + i] * b[1];
      out[4 + i] = a[i] * b[4] + a[4 + i] * b[5];
      out[12 + i] = a[i] * b[12] + a[4 + i] * b[13] + a[12 + i];
    }
    return out;
  }

  function postMultiply(record, values, flat) {
    record.is2D = record.is2D && flat;
    record.m = multiplied(record.m, values, record.is2D);
  }

  // The matrix of a DOMMatrixInit (read in WebIDL's order, then checked and completed as the specification fixes up a
  // dictionary), as { m, is2D }.
  function readInit(other, method, type) {
    var init = dictionary(other, 'DOMMatrixInit', method, type);
    var given = { __proto__: null }, i, name, value, brief, full, values, three, flat;
    for (i = 0; i < 23; i++) {
      name = INIT_ORDER[i];
      value = init[name];
      if (value === undefined) continue;
      if (i === 12) given.is2D = !!value;
      else given[name] = memberNumber(value, name, i < 12 ? 'DOMMatrix2DInit' : 'DOMMatrixInit', method, type);
    }
    for (i = 0; i < 6; i++) {
      brief = given[SHORT_NAMES[i]];
      full = given[LONG_NAMES[i]];
      if (brief !== undefined && full !== undefined && brief !== full && (brief === brief || full === full))
        throw new TypeError(`${prefix(method, type)}Property mismatch on matrix initialization.`);
      if (full === undefined) given[LONG_NAMES[i]] = brief === undefined ? SHORT_DEFAULTS[i] : brief;
    }
    values = identity();
    for (i = 0; i < 16; i++) {
      value = given[NAMES[i]];
      if (value !== undefined) values[i] = value;
    }
    three = !is2DValues(values);
    flat = given.is2D;
    if (flat === true && three)
      throw new TypeError(`${prefix(method, type)}The is2D member is set to true but the input matrix is a 3d matrix.`);
    if (flat === undefined) flat = !three;
    return { __proto__: null, m: values, is2D: flat };
  }

  // The matrix of a sequence or a typed array: six numbers make a 2D matrix, sixteen a 3D one.
  function fromNumbers(list, count, method, type) {
    var values, i;
    if (count === 6) return { __proto__: null, m: from2D(list[0], list[1], list[2], list[3], list[4], list[5]), is2D: true };
    if (count !== 16)
      throw new TypeError(`${prefix(method, type)}The sequence must contain 6 elements for a 2D matrix or 16 elements for a 3D matrix.`);
    values = zeros();
    for (i = 0; i < 16; i++) values[i] = list[i];
    return { __proto__: null, m: values, is2D: false };
  }

  function fromTypedArray(array, bits, method, type, given) {
    var list;
    if (given === 0) throw new TypeError(`${prefix(method, type)}1 argument required, but only 0 present.`);
    list = host.floats(array, bits);
    if (list === null) throw new TypeError(`${prefix(method, type)}parameter 1 is not of type 'Float${bits}Array'.`);
    return fromNumbers(list, list.length, method, type);
  }

  // ---- A CSS <transform-list> (the value of the transform property) as a matrix: the functions of CSS Transforms with
  // absolute lengths and angles; a relative length, a percentage of a length and a calculation are refused.

  var LENGTHS = { __proto__: null, px: 1, in: 96, cm: 96 / 2.54, mm: 96 / 25.4, q: 96 / 101.6, pt: 96 / 72, pc: 16 };
  var ANGLES = { __proto__: null, deg: 1, grad: 0.9, rad: 180 / PI, turn: 360 };
  // The functions: the kinds of their arguments (n number, s number or percentage, l length, a angle), how few may be
  // given, and whether the function is a 3D one.
  var FUNCTIONS = {
    __proto__: null, matrix: ['nnnnnn', 6, false], matrix3d: ['nnnnnnnnnnnnnnnn', 16, true], translate: ['ll', 1, false],
    translatex: ['l', 1, false], translatey: ['l', 1, false], translatez: ['l', 1, true], translate3d: ['lll', 3, true],
    scale: ['ss', 1, false], scalex: ['s', 1, false], scaley: ['s', 1, false], scalez: ['s', 1, true], scale3d: ['sss', 3, true],
    rotate: ['a', 1, false], rotatex: ['a', 1, true], rotatey: ['a', 1, true], rotatez: ['a', 1, false], rotate3d: ['nnna', 4, true],
    skew: ['aa', 1, false], skewx: ['a', 1, false], skewy: ['a', 1, false], perspective: ['l', 1, true]
  };

  // One argument of a function, the token at the index, as a number (lengths in px, angles in degrees), or null.
  function argument(tokens, at, kind, name) {
    var type = tokens[at * 4], value = tokens[at * 4 + 2], unit = tokens[at * 4 + 3], factor, given = null;
    if (name === 'perspective' && type === IDENT && unit === 'none') return 1 / 0;
    if (kind === 'n') {
      if (type === NUMBER) given = value;
    } else if (kind === 's') {
      if (type === NUMBER) given = value;
      else if (type === PERCENTAGE) given = value / 100;
    } else if (type === NUMBER) {
      if (value === 0) given = 0;
    } else if (type === DIMENSION) {
      factor = kind === 'l' ? LENGTHS[unit] : ANGLES[unit];
      if (factor !== undefined) given = value * factor;
    }
    if (name === 'perspective' && given !== null && given < 0) return null;
    return given;
  }

  function transformMatrix(name, v, count) {
    var second = count > 1 ? v[1] : undefined, m;
    switch (name) {
    case 'matrix': return from2D(v[0], v[1], v[2], v[3], v[4], v[5]);
    case 'matrix3d': return v;
    case 'translate': return translation(v[0], second === undefined ? 0 : second, 0);
    case 'translatex': return translation(v[0], 0, 0);
    case 'translatey': return translation(0, v[0], 0);
    case 'translatez': return translation(0, 0, v[0]);
    case 'translate3d': return translation(v[0], v[1], v[2]);
    case 'scale': return scaling(v[0], second === undefined ? v[0] : second, 1);
    case 'scalex': return scaling(v[0], 1, 1);
    case 'scaley': return scaling(1, v[0], 1);
    case 'scalez': return scaling(1, 1, v[0]);
    case 'scale3d': return scaling(v[0], v[1], v[2]);
    case 'rotate': case 'rotatez': return rotation(0, 0, 1, v[0]);
    case 'rotatex': return rotation(1, 0, 0, v[0]);
    case 'rotatey': return rotation(0, 1, 0, v[0]);
    case 'rotate3d': return rotation(v[0], v[1], v[2], v[3]);
    case 'skew': return skewing(v[0], second === undefined ? 0 : second);
    case 'skewx': return skewing(v[0], 0);
    case 'skewy': return skewing(0, v[0]);
    }
    // perspective(), whose distance is taken as 1px when it is less.
    m = identity();
    m[11] = -1 / (v[0] < 1 ? 1 : v[0]);
    return m;
  }

  // The matrix of the text of a transform list as { m, is2D }, or null when it does not parse.  Comments are no tokens,
  // and the end of the text may stand for a function's closing parenthesis.
  function parseTransform(text) {
    var tokens, at, end, name, entry, list, count, value, values, flat;
    if (text === '') return { __proto__: null, m: identity(), is2D: true };
    tokens = host.tokens(host.lower(text));
    at = 0;
    end = tokens.length / 4;
    while (at < end && tokens[at * 4] === WHITESPACE) at++;
    while (end > at && tokens[(end - 1) * 4] === WHITESPACE) end--;
    if (at === end) return null;
    if (end - at === 1 && tokens[at * 4] === IDENT && tokens[at * 4 + 3] === 'none')
      return { __proto__: null, m: identity(), is2D: true };
    values = identity();
    flat = true;
    while (at < end) {
      if (tokens[at * 4] === WHITESPACE) {
        at++;
        continue;
      }
      if (tokens[at * 4] !== FUNCTION) return null;
      name = tokens[at * 4 + 3];
      entry = FUNCTIONS[name];
      if (entry === undefined) return null;
      at++;
      list = zeros();
      count = 0;
      for (;;) {
        while (at < end && tokens[at * 4] === WHITESPACE) at++;
        if (at >= end || count >= entry[0].length) return null;
        value = argument(tokens, at, entry[0][count], name);
        if (value === null) return null;
        list[count] = value;
        count++;
        at++;
        while (at < end && tokens[at * 4] === WHITESPACE) at++;
        if (at >= end) break;
        if (tokens[at * 4] === COMMA) {
          at++;
          continue;
        }
        if (tokens[at * 4] !== CLOSE_PAREN) return null;
        at++;
        break;
      }
      if (count < entry[1]) return null;
      if (entry[2]) flat = false;
      values = multiplied(values, transformMatrix(name, list, count), flat);
    }
    return { __proto__: null, m: values, is2D: flat };
  }

  // The matrix of a string argument (a value that is not a sequence).
  function fromText(value, method, type) {
    var text, parsed;
    if (typeof value === 'symbol') throw new TypeError(`${prefix(method, type)}Cannot convert a Symbol value to a string`);
    text = `${value}`;
    parsed = parseTransform(text);
    if (parsed === null) throw host.domException('SyntaxError', `${prefix(method, type)}Failed to parse '${text}'.`);
    return parsed;
  }

  // The constructor's argument: nothing, a sequence of numbers, or else a string.
  function initial(init, type) {
    var list, count, value;
    if (init === undefined) return { __proto__: null, m: identity(), is2D: true };
    if (isObject(init)) {
      value = init[symbolIterator];
      if (value !== undefined && value !== null) {
        list = zeros();
        count = 0;
        for (value of init) {
          if (unnumbered(value)) throw new TypeError(`${prefix(null, type)}${cannot(value)}`);
          value = +value;
          if (count < 16) list[count] = value;
          count++;
        }
        return fromNumbers(list, count, null, type);
      }
    }
    return fromText(init, null, type);
  }

  // ---- The operations, each on the record it changes.

  function translateBy(record, changes, method, type, tx, ty, tz) {
    var x = number(tx, 0, method, type), y = number(ty, 0, method, type), z = number(tz, 0, method, type);
    record = target(record, changes);
    postMultiply(record, translation(x, y, z), z === 0);
    return record;
  }

  function scaleBy(record, changes, method, type, scaleX, scaleY, scaleZ, originX, originY, originZ) {
    var x = number(scaleX, 1, method, type), y = number(scaleY, x, method, type), z = number(scaleZ, 1, method, type);
    return scaleAbout(record, changes, method, type, x, y, z, z === 1, originX, originY, originZ);
  }

  // Scales about an origin, which is read after the factors.
  function scaleAbout(record, changes, method, type, x, y, z, flat, originX, originY, originZ) {
    var ox = number(originX, 0, method, type), oy = number(originY, 0, method, type), oz = number(originZ, 0, method, type);
    record = target(record, changes);
    postMultiply(record, translation(ox, oy, oz), oz === 0);
    postMultiply(record, scaling(x, y, z), flat);
    postMultiply(record, translation(-ox, -oy, -oz), true);
    return record;
  }

  function scale3dBy(record, changes, method, type, scale, originX, originY, originZ) {
    var s = number(scale, 1, method, type);
    return scaleAbout(record, changes, method, type, s, s, s, s === 1, originX, originY, originZ);
  }

  function rotateBy(record, changes, method, type, rotX, rotY, rotZ) {
    var x = number(rotX, 0, method, type), y, z, values;
    if (rotY === undefined && rotZ === undefined) {
      z = x;
      x = 0;
      y = 0;
    } else {
      y = number(rotY, 0, method, type);
      z = number(rotZ, 0, method, type);
    }
    values = product(rotation(0, 0, 1, z), rotation(0, 1, 0, y));
    values = product(values, rotation(1, 0, 0, x));
    record = target(record, changes);
    postMultiply(record, values, x === 0 && y === 0);
    return record;
  }

  function rotateAxisAngleBy(record, changes, method, type, axisX, axisY, axisZ, angle) {
    var x = number(axisX, 0, method, type), y = number(axisY, 0, method, type), z = number(axisZ, 0, method, type);
    var degrees = number(angle, 0, method, type);
    record = target(record, changes);
    postMultiply(record, rotation(x, y, z, degrees), x === 0 && y === 0);
    return record;
  }

  function rotateFromVectorBy(record, changes, method, type, vectorX, vectorY) {
    var x = number(vectorX, 0, method, type), y = number(vectorY, 0, method, type);
    record = target(record, changes);
    postMultiply(record, rotation(0, 0, 1, x === 0 && y === 0 ? 0 : atan2(y, x) * 180 / PI), true);
    return record;
  }

  function skewXBy(record, changes, method, type, sx) {
    var x = number(sx, 0, method, type);
    record = target(record, changes);
    postMultiply(record, skewing(x, 0), true);
    return record;
  }

  function skewYBy(record, changes, method, type, sy) {
    var y = number(sy, 0, method, type);
    record = target(record, changes);
    postMultiply(record, skewing(0, y), true);
    return record;
  }

  function flipBy(record, a, d) {
    record = target(record, false);
    postMultiply(record, from2D(a, 0, 0, d, 0, 0), true);
    return record;
  }

  // Inverts a record's matrix; one with no inverse becomes NaN everywhere, and 3D.
  function invert(record) {
    var values = inverse(record.m), i;
    if (values !== null) {
      record.m = values;
      return record;
    }
    values = zeros();
    for (i = 0; i < 16; i++) values[i] = 0 / 0;
    record.m = values;
    record.is2D = false;
    return record;
  }

  function isIdentity(m) {
    var i;
    for (i = 0; i < 16; i++)
      if (m[i] !== (i % 5 === 0 ? 1 : 0)) return false;
    return true;
  }

  function serialize(record) {
    var m = record.m, i, out;
    for (i = 0; i < 16; i++)
      if (m[i] - m[i] !== 0)
        throw host.domException('InvalidStateError',
          "Failed to execute 'toString' on 'DOMMatrixReadOnly': DOMMatrix cannot be serialized with NaN or Infinity values.");
    if (record.is2D) return `matrix(${m[0]}, ${m[1]}, ${m[4]}, ${m[5]}, ${m[12]}, ${m[13]})`;
    out = `${m[0]}`;
    for (i = 1; i < 16; i++) out = `${out}, ${m[i]}`;
    return `matrix3d(${out})`;
  }

  function typedArray(receiver, bits) {
    var m = need(receiver, MATRIX).m;
    return host.makeFloats(bits, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13],
      m[14], m[15]);
  }

  // ---- What the groups built on the matrices use.

  // The record of a matrix (of any frame of the tree), or null; the caller does not change it.
  function readMatrix(value) {
    var record = call(weakMapGet, records, value);
    return record !== undefined && record.kind === MATRIX ? record : null;
  }

  // A new DOMMatrix with the numbers of m, which it keeps (the caller copies them when it keeps them too).
  function newMatrix(m, flat) {
    return makeMatrix('DOMMatrix', m, flat);
  }

  // ---- What the table's members call.

  var implementation = {
    __proto__: null,

    internals: {
      __proto__: null,
      read: readMatrix,
      give: newMatrix,
      identity: identity,
      translation: translation,
      scaling: scaling,
      rotation: rotation,
      skewing: skewing,
      multiplied: multiplied,
      is2DValues: is2DValues
    },

    DOMPointReadOnly: {
      __proto__: null,
      matrixTransform(receiver, matrix) {
        var point = need(receiver, POINT);
        var init = readInit(matrix, 'matrixTransform', 'DOMPointReadOnly');
        return transform(init.m, point.x, point.y, point.z, point.w);
      },
      toJSON(receiver) {
        var point = need(receiver, POINT);
        return { x: point.x, y: point.y, z: point.z, w: point.w };
      }
    },

    DOMPoint: { __proto__: null },

    DOMQuad: {
      __proto__: null,
      construct(object, p1, p2, p3, p4) {
        attach(object, quadRecord(quadPoint(p1, null), quadPoint(p2, null), quadPoint(p3, null), quadPoint(p4, null)));
      },
      get_p1(receiver) { return need(receiver, QUAD).p1; },
      get_p2(receiver) { return need(receiver, QUAD).p2; },
      get_p3(receiver) { return need(receiver, QUAD).p3; },
      get_p4(receiver) { return need(receiver, QUAD).p4; },
      getBounds(receiver) {
        return quadBounds(need(receiver, QUAD));
      },
      toJSON(receiver) {
        var quad = need(receiver, QUAD);
        return { p1: quad.p1, p2: quad.p2, p3: quad.p3, p4: quad.p4 };
      },
      static_fromRect(other) {
        return quadOfRect(other);
      },
      static_fromQuad(other) {
        var init = dictionary(other, 'DOMQuadInit', 'fromQuad', 'DOMQuad');
        return make('DOMQuad', quadRecord(quadMember(init, 'p1'), quadMember(init, 'p2'), quadMember(init, 'p3'),
          quadMember(init, 'p4')));
      }
    },

    DOMMatrixReadOnly: {
      __proto__: null,
      get_is2D(receiver) { return need(receiver, MATRIX).is2D; },
      get_isIdentity(receiver) { return isIdentity(need(receiver, MATRIX).m); },
      flipX(receiver) {
        return give(flipBy(need(receiver, MATRIX), -1, 1));
      },
      flipY(receiver) {
        return give(flipBy(need(receiver, MATRIX), 1, -1));
      },
      inverse(receiver) {
        return give(invert(copy(need(receiver, MATRIX))));
      },
      multiply(receiver, other) {
        var record = need(receiver, MATRIX);
        var b = readInit(other, 'multiply', 'DOMMatrixReadOnly');
        var result = copy(record);
        postMultiply(result, b.m, b.is2D);
        return give(result);
      },
      scaleNonUniform(receiver, scaleX, scaleY) {
        var record = need(receiver, MATRIX);
        var x = number(scaleX, 1, 'scaleNonUniform', 'DOMMatrixReadOnly');
        var y = number(scaleY, 1, 'scaleNonUniform', 'DOMMatrixReadOnly');
        var result = copy(record);
        postMultiply(result, scaling(x, y, 1), true);
        return give(result);
      },
      transformPoint(receiver, point) {
        var record = need(receiver, MATRIX);
        var given = readPoint(point, 'transformPoint', 'DOMMatrixReadOnly');
        return transform(record.m, given.x, given.y, given.z, given.w);
      },
      toFloat32Array(receiver) { return typedArray(receiver, 32); },
      toFloat64Array(receiver) { return typedArray(receiver, 64); },
      toJSON(receiver) {
        var record = need(receiver, MATRIX), m = record.m;
        return {
          a: m[0], b: m[1], c: m[4], d: m[5], e: m[12], f: m[13],
          m11: m[0], m12: m[1], m13: m[2], m14: m[3], m21: m[4], m22: m[5], m23: m[6], m24: m[7],
          m31: m[8], m32: m[9], m33: m[10], m34: m[11], m41: m[12], m42: m[13], m43: m[14], m44: m[15],
          is2D: record.is2D, isIdentity: isIdentity(m)
        };
      },
      toString(receiver) {
        return serialize(need(receiver, MATRIX));
      }
    },

    DOMMatrix: {
      __proto__: null,
      invertSelf(receiver) {
        invert(need(receiver, MATRIX, true));
        return receiver;
      },
      multiplySelf(receiver, other) {
        var record = need(receiver, MATRIX, true);
        var b = readInit(other, 'multiplySelf', 'DOMMatrix');
        postMultiply(record, b.m, b.is2D);
        return receiver;
      },
      preMultiplySelf(receiver, other) {
        var record = need(receiver, MATRIX, true);
        var b = readInit(other, 'preMultiplySelf', 'DOMMatrix');
        record.is2D = record.is2D && b.is2D;
        record.m = multiplied(b.m, record.m, record.is2D);
        return receiver;
      },
      setMatrixValue(receiver, value) {
        var record = need(receiver, MATRIX, true), parsed;
        if (arguments.length < 2) throw new TypeError(`${prefix('setMatrixValue', 'DOMMatrix')}1 argument required, but only 0 present.`);
        parsed = fromText(value, 'setMatrixValue', 'DOMMatrix');
        record.m = parsed.m;
        record.is2D = parsed.is2D;
        return receiver;
      }
    }
  };

  // A coordinate is an attribute of both point interfaces, which a script may set on a DOMPoint.
  function coordinate(name) {
    var read = function (receiver) { return need(receiver, POINT)[name]; };
    implementation.DOMPointReadOnly[`get_${name}`] = read;
    implementation.DOMPoint[`get_${name}`] = read;
    implementation.DOMPoint[`set_${name}`] = function (receiver, value) {
      var point = need(receiver, POINT, true);
      point[name] = setterNumber(value, name, 'DOMPoint');
    };
  }

  // What each point and matrix interface has of its own: its constructor, and its static makers from a dictionary (and
  // a matrix from a typed array).
  function pointMakers(type, mutable) {
    implementation[type].construct = function (object, x, y, z, w) {
      attach(object, pointRecord(mutable,
        number(x, 0, null, type), number(y, 0, null, type), number(z, 0, null, type), number(w, 1, null, type)));
    };
    implementation[type].static_fromPoint = function (other) {
      return makePoint(type, readPoint(other, 'fromPoint', type));
    };
  }

  function matrixMakers(type, mutable) {
    var made = implementation[type];
    made.construct = function (object, init) {
      var given = initial(init, type);
      attach(object, matrixRecord(mutable, given.m, given.is2D));
    };
    made.static_fromFloat32Array = function (array32) {
      var given = fromTypedArray(array32, 32, 'fromFloat32Array', type, arguments.length);
      return makeMatrix(type, given.m, given.is2D);
    };
    made.static_fromFloat64Array = function (array64) {
      var given = fromTypedArray(array64, 64, 'fromFloat64Array', type, arguments.length);
      return makeMatrix(type, given.m, given.is2D);
    };
    made.static_fromMatrix = function (other) {
      var given = readInit(other, 'fromMatrix', type);
      return makeMatrix(type, given.m, given.is2D);
    };
  }

  // An operation of DOMMatrixReadOnly, which gives a new DOMMatrix, and its ...Self one of DOMMatrix, which changes
  // the receiver.  The arguments are passed on as they came.
  function operation(name, by) {
    var selfName = `${name}Self`;
    implementation.DOMMatrixReadOnly[name] = function (receiver, a, b, c, d, e, f) {
      return give(by(need(receiver, MATRIX), false, name, 'DOMMatrixReadOnly', a, b, c, d, e, f));
    };
    implementation.DOMMatrix[selfName] = function (receiver, a, b, c, d, e, f) {
      by(need(receiver, MATRIX, true), true, selfName, 'DOMMatrix', a, b, c, d, e, f);
      return receiver;
    };
  }

  // The sixteen numbers and their six 2D names are attributes of DOMMatrixReadOnly, and attributes of DOMMatrix that
  // a script may set.
  function element(name, index) {
    var read = function (receiver) { return need(receiver, MATRIX).m[index]; };
    implementation.DOMMatrixReadOnly[`get_${name}`] = read;
    implementation.DOMMatrix[`get_${name}`] = read;
    implementation.DOMMatrix[`set_${name}`] = function (receiver, value) {
      var record = need(receiver, MATRIX, true), given = setterNumber(value, name, 'DOMMatrix');
      record.m[index] = given;
      // A number that only a 3D matrix may have makes it one.
      if (index === 10 || index === 15 ? given !== 1 :
          (index === 2 || index === 3 || index === 6 || index === 7 || index === 8 || index === 9 || index === 11 || index === 14) && given !== 0)
        record.is2D = false;
    };
  }

  var k;
  coordinate('x');
  coordinate('y');
  coordinate('z');
  coordinate('w');
  pointMakers('DOMPointReadOnly', false);
  pointMakers('DOMPoint', true);
  matrixMakers('DOMMatrixReadOnly', false);
  matrixMakers('DOMMatrix', true);
  operation('translate', translateBy);
  operation('scale', scaleBy);
  operation('scale3d', scale3dBy);
  operation('rotate', rotateBy);
  operation('rotateAxisAngle', rotateAxisAngleBy);
  operation('rotateFromVector', rotateFromVectorBy);
  operation('skewX', skewXBy);
  operation('skewY', skewYBy);
  for (k = 0; k < 6; k++) element(SHORT_NAMES[k], SHORT_PLACES[k]);
  for (k = 0; k < 16; k++) element(NAMES[k], k);

  // Internal clone helpers used by structuredClone and postMessage so page-replaced
  // prototypes or getters cannot affect reading or reconstructing geometry objects.
  implementation.__cloneRead = function (receiver) {
    var record = isObject(receiver) ? call(weakMapGet, records, receiver) : undefined;
    var a, b, c, d, m;
    if (record === undefined) return null;
    if (record.kind === POINT) return [record.x, record.y, record.z, record.w];
    if (record.kind === QUAD) {
      a = call(weakMapGet, records, record.p1);
      b = call(weakMapGet, records, record.p2);
      c = call(weakMapGet, records, record.p3);
      d = call(weakMapGet, records, record.p4);
      if (!a || !b || !c || !d) return null;
      return [a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w, c.x, c.y, c.z, c.w, d.x, d.y, d.z, d.w];
    }
    if (record.kind === MATRIX) {
      m = record.m;
      if (record.is2D) return [m[0], m[1], m[4], m[5], m[12], m[13]];
      return [m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]];
    }
    return null;
  };
  implementation.__cloneMake = function (name, v) {
    var p1, p2, p3, p4;
    if (name === 'DOMPoint' || name === 'DOMPointReadOnly') {
      return make(name, pointRecord(name === 'DOMPoint', v[0], v[1], v[2], v[3]));
    }
    if (name === 'DOMQuad') {
      p1 = make('DOMPoint', pointRecord(true, v[0], v[1], v[2], v[3]));
      p2 = make('DOMPoint', pointRecord(true, v[4], v[5], v[6], v[7]));
      p3 = make('DOMPoint', pointRecord(true, v[8], v[9], v[10], v[11]));
      p4 = make('DOMPoint', pointRecord(true, v[12], v[13], v[14], v[15]));
      return make('DOMQuad', quadRecord(p1, p2, p3, p4));
    }
    if (name === 'DOMMatrix' || name === 'DOMMatrixReadOnly') {
      if (v.length === 6) return makeMatrix(name, from2D(v[0], v[1], v[2], v[3], v[4], v[5]), true);
      if (v.length === 16) return makeMatrix(name, [v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15]], false);
    }
    return null;
  };

  return implementation;
})
