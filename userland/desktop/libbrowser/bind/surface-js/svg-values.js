// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The value types of SVG 2 that a page makes with the svg element's create methods and gets from getCTM and
  // getScreenCTM: SVGPoint, SVGMatrix, SVGTransform, SVGNumber and SVGAngle, and those methods of SVGSVGElement.
  // One object of functions by interface and member, each taking the receiver first.  The values of an object are in
  // a record in a WeakMap, which the page never sees.  The source names no global (the page may have replaced them)
  // and calls no method of a built-in prototype (the page may have changed them): the engine's functions come in with
  // host.  The arithmetic is that of a 2D affine matrix [a, b, c, d, e, f] in doubles; the float members are rounded
  // to float.
  var call = host.call;
  var create = host.create;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var records = host.registry(new host.WeakMap());
  var prototypes = { __proto__: null };
  var fround = host.fround;
  var sin = host.sin;
  var cos = host.cos;
  var tan = host.tan;
  var atan2 = host.atan2;
  var PI = 3.141592653589793;
  var FLOAT_PI = fround(PI);

  // The kinds of records.
  var POINT = 1;
  var MATRIX = 2;
  var TRANSFORM = 3;
  var NUMBER = 4;
  var ANGLE = 5;

  // The types of an SVGTransform.
  var TYPE_MATRIX = 1;
  var TYPE_TRANSLATE = 2;
  var TYPE_SCALE = 3;
  var TYPE_ROTATE = 4;
  var TYPE_SKEWX = 5;
  var TYPE_SKEWY = 6;

  // The units of an SVGAngle.
  var UNSPECIFIED = 1;
  var DEG = 2;
  var RAD = 3;
  var GRAD = 4;

  // The record of a receiver of the kind, or a TypeError.
  function need(receiver, kind) {
    var record = call(weakMapGet, records, receiver);
    if (record === undefined || record.kind !== kind) throw new TypeError('Illegal invocation');
    return record;
  }

  // A new object of an interface of the group, with its record.
  function make(name, record) {
    var prototype = prototypes[name];
    if (prototype === undefined) prototype = prototypes[name] = host.prototype(name);
    var object = create(prototype);
    call(weakMapSet, records, object, record);
    host.brand(object, name);
    return object;
  }

  // A method's TypeError for arguments left out.
  function required(given, needed, method, type) {
    if (given >= needed) return;
    var plural = needed === 1 ? 'argument' : 'arguments';
    throw new TypeError(`Failed to execute '${method}' on '${type}': ${needed} ${plural} required, but only ${given} present.`);
  }

  // A float argument or attribute value, which must be finite as a float.
  function finiteFloat(value, context) {
    var number = fround(+value);
    if (number - number !== 0) throw new TypeError(`${context}The provided float value is non-finite.`);
    return number;
  }

  // A double argument or attribute value, which must be finite.
  function finiteDouble(value, context) {
    var number = +value;
    if (number - number !== 0) throw new TypeError(`${context}The provided double value is non-finite.`);
    return number;
  }

  function executing(method, type) {
    return `Failed to execute '${method}' on '${type}': `;
  }

  function setting(name, type) {
    return `Failed to set the '${name}' property on '${type}': `;
  }

  // The record of an argument that must be an SVGMatrix.
  function matrixArgument(value, method, type) {
    var record = call(weakMapGet, records, value);
    if (record === undefined || record.kind !== MATRIX)
      throw new TypeError(`${executing(method, type)}parameter 1 is not of type 'SVGMatrix'.`);
    return record;
  }

  // ---- Matrices.

  function matrixRecord(a, b, c, d, e, f) {
    return { __proto__: null, kind: MATRIX, m: [a, b, c, d, e, f], owner: null };
  }

  function makeMatrix(a, b, c, d, e, f) {
    return make('SVGMatrix', matrixRecord(a, b, c, d, e, f));
  }

  // m times n, as a new array of six.
  function product(m, n) {
    return [m[0] * n[0] + m[2] * n[1], m[1] * n[0] + m[3] * n[1], m[0] * n[2] + m[2] * n[3], m[1] * n[2] + m[3] * n[3],
      m[0] * n[4] + m[2] * n[5] + m[4], m[1] * n[4] + m[3] * n[5] + m[5]];
  }

  function translated(m, tx, ty) {
    return [m[0], m[1], m[2], m[3], m[4] + (tx * m[0] + ty * m[2]), m[5] + (tx * m[1] + ty * m[3])];
  }

  function scaled(m, sx, sy) {
    return [m[0] * sx, m[1] * sx, m[2] * sy, m[3] * sy, m[4], m[5]];
  }

  function rotatedRadians(m, radians) {
    var c = cos(radians), s = sin(radians);
    return product(m, [c, s, -s, c, 0, 0]);
  }

  function rotated(m, degrees) {
    return rotatedRadians(m, degrees * PI / 180);
  }

  function give(m) {
    return makeMatrix(m[0], m[1], m[2], m[3], m[4], m[5]);
  }

  function matrixGet(receiver, index) {
    return need(receiver, MATRIX).m[index];
  }

  // Writing a matrix that is a transform's makes the transform a matrix one.
  function matrixSet(receiver, index, name, value) {
    var record = need(receiver, MATRIX);
    record.m[index] = finiteDouble(value, setting(name, 'SVGMatrix'));
    if (record.owner !== null) {
      record.owner.type = TYPE_MATRIX;
      record.owner.angle = 0;
    }
  }

  // The number of an argument of a matrix method.
  function argument(value, method) {
    return finiteDouble(value, executing(method, 'SVGMatrix'));
  }

  // ---- Transforms.

  // A new transform of a matrix (a copy of the six numbers).
  function makeTransform(m) {
    var record = { __proto__: null, kind: TRANSFORM, type: TYPE_MATRIX, angle: 0, matrix: null, values: null };
    var matrix = matrixRecord(m[0], m[1], m[2], m[3], m[4], m[5]);
    matrix.owner = record;
    record.values = matrix;
    record.matrix = make('SVGMatrix', matrix);
    return make('SVGTransform', record);
  }

  function setTransform(record, type, angle, m) {
    var values = record.values.m, i;
    for (i = 0; i < 6; i++) values[i] = m[i];
    record.type = type;
    record.angle = angle;
  }

  var IDENTITY = [1, 0, 0, 1, 0, 0];

  // ---- Angles.

  // The degrees of a number in an angle's unit, and a number of degrees in it, in floats.
  function toDegrees(number, unit) {
    if (unit === RAD) return fround(fround(number * 180) / FLOAT_PI);
    if (unit === GRAD) return fround(fround(number * 360) / 400);
    return number;
  }

  function fromDegrees(degrees, unit) {
    if (unit === RAD) return fround(fround(degrees * FLOAT_PI) / 180);
    if (unit === GRAD) return fround(fround(degrees * 400) / 360);
    return degrees;
  }

  function angleText(record) {
    var suffix = '';
    if (record.unit === DEG) suffix = 'deg';
    else if (record.unit === RAD) suffix = 'rad';
    else if (record.unit === GRAD) suffix = 'grad';
    return `${host.floatText(record.number)}${suffix}`;
  }

  // The unit argument of newValueSpecifiedUnits and convertToSpecifiedUnits.
  function angleUnit(value) {
    var unit = +value;
    unit = unit - unit === 0 ? unit % 65536 : 0;
    if (unit < 0) unit += 65536;
    return unit - (unit % 1);
  }

  // ---- What the table's members call.

  function svgElement(receiver) {
    if (!host.svgRoot(receiver)) throw new TypeError('Illegal invocation');
  }

  var implementation = {
    __proto__: null,

    makeMatrix: function (a, b, c, d, e, f) {
      return makeMatrix(a, b, c, d, e, f);
    },

    SVGSVGElement: {
      __proto__: null,
      createSVGPoint(receiver) {
        svgElement(receiver);
        return make('SVGPoint', { __proto__: null, kind: POINT, x: 0, y: 0 });
      },
      createSVGMatrix(receiver) {
        svgElement(receiver);
        return give(IDENTITY);
      },
      createSVGNumber(receiver) {
        svgElement(receiver);
        return make('SVGNumber', { __proto__: null, kind: NUMBER, value: 0 });
      },
      createSVGAngle(receiver) {
        svgElement(receiver);
        return make('SVGAngle', { __proto__: null, kind: ANGLE, unit: UNSPECIFIED, number: 0 });
      },
      createSVGTransform(receiver) {
        svgElement(receiver);
        return makeTransform(IDENTITY);
      },
      createSVGTransformFromMatrix(receiver, matrix) {
        svgElement(receiver);
        required(arguments.length - 1, 1, 'createSVGTransformFromMatrix', 'SVGSVGElement');
        return makeTransform(matrixArgument(matrix, 'createSVGTransformFromMatrix', 'SVGSVGElement').m);
      },
      suspendRedraw(receiver) {
        svgElement(receiver);
        required(arguments.length - 1, 1, 'suspendRedraw', 'SVGSVGElement');
        return 1;
      },
      unsuspendRedraw(receiver) {
        svgElement(receiver);
        required(arguments.length - 1, 1, 'unsuspendRedraw', 'SVGSVGElement');
      },
      unsuspendRedrawAll(receiver) {
        svgElement(receiver);
      },
      forceRedraw(receiver) {
        svgElement(receiver);
      }
    },

    SVGPoint: {
      __proto__: null,
      get_x(receiver) { return need(receiver, POINT).x; },
      set_x(receiver, value) {
        var record = need(receiver, POINT);
        record.x = finiteFloat(value, setting('x', 'SVGPoint'));
      },
      get_y(receiver) { return need(receiver, POINT).y; },
      set_y(receiver, value) {
        var record = need(receiver, POINT);
        record.y = finiteFloat(value, setting('y', 'SVGPoint'));
      },
      matrixTransform(receiver, matrix) {
        var record = need(receiver, POINT);
        required(arguments.length - 1, 1, 'matrixTransform', 'SVGPoint');
        var m = matrixArgument(matrix, 'matrixTransform', 'SVGPoint').m;
        return make('SVGPoint', { __proto__: null, kind: POINT,
          x: fround(m[0] * record.x + m[2] * record.y + m[4]),
          y: fround(m[1] * record.x + m[3] * record.y + m[5]) });
      }
    },

    SVGMatrix: {
      __proto__: null,
      get_a(receiver) { return matrixGet(receiver, 0); },
      set_a(receiver, value) { matrixSet(receiver, 0, 'a', value); },
      get_b(receiver) { return matrixGet(receiver, 1); },
      set_b(receiver, value) { matrixSet(receiver, 1, 'b', value); },
      get_c(receiver) { return matrixGet(receiver, 2); },
      set_c(receiver, value) { matrixSet(receiver, 2, 'c', value); },
      get_d(receiver) { return matrixGet(receiver, 3); },
      set_d(receiver, value) { matrixSet(receiver, 3, 'd', value); },
      get_e(receiver) { return matrixGet(receiver, 4); },
      set_e(receiver, value) { matrixSet(receiver, 4, 'e', value); },
      get_f(receiver) { return matrixGet(receiver, 5); },
      set_f(receiver, value) { matrixSet(receiver, 5, 'f', value); },
      flipX(receiver) {
        return give(scaled(need(receiver, MATRIX).m, -1, 1));
      },
      flipY(receiver) {
        return give(scaled(need(receiver, MATRIX).m, 1, -1));
      },
      inverse(receiver) {
        var m = need(receiver, MATRIX).m;
        var det = m[0] * m[3] - m[1] * m[2];
        if (det === 0 || det - det !== 0)
          throw host.domException('InvalidStateError', "Failed to execute 'inverse' on 'SVGMatrix': The matrix is not invertible.");
        return makeMatrix(m[3] / det, -m[1] / det, -m[2] / det, m[0] / det,
          (m[2] * m[5] - m[3] * m[4]) / det, (m[1] * m[4] - m[0] * m[5]) / det);
      },
      multiply(receiver, other) {
        var record = need(receiver, MATRIX);
        required(arguments.length - 1, 1, 'multiply', 'SVGMatrix');
        return give(product(record.m, matrixArgument(other, 'multiply', 'SVGMatrix').m));
      },
      rotate(receiver, angle) {
        var record = need(receiver, MATRIX);
        required(arguments.length - 1, 1, 'rotate', 'SVGMatrix');
        return give(rotated(record.m, argument(angle, 'rotate')));
      },
      rotateFromVector(receiver, x, y) {
        var record = need(receiver, MATRIX);
        required(arguments.length - 1, 2, 'rotateFromVector', 'SVGMatrix');
        var across = argument(x, 'rotateFromVector');
        var down = argument(y, 'rotateFromVector');
        if (across === 0 || down === 0)
          throw host.domException('InvalidAccessError', "Failed to execute 'rotateFromVector' on 'SVGMatrix': Arguments cannot be zero.");
        return give(rotatedRadians(record.m, atan2(down, across)));
      },
      scale(receiver, factor) {
        var record = need(receiver, MATRIX);
        required(arguments.length - 1, 1, 'scale', 'SVGMatrix');
        var number = argument(factor, 'scale');
        return give(scaled(record.m, number, number));
      },
      scaleNonUniform(receiver, x, y) {
        var record = need(receiver, MATRIX);
        required(arguments.length - 1, 2, 'scaleNonUniform', 'SVGMatrix');
        var across = argument(x, 'scaleNonUniform');
        return give(scaled(record.m, across, argument(y, 'scaleNonUniform')));
      },
      skewX(receiver, angle) {
        var record = need(receiver, MATRIX);
        required(arguments.length - 1, 1, 'skewX', 'SVGMatrix');
        return give(product(record.m, [1, 0, tan(argument(angle, 'skewX') * PI / 180), 1, 0, 0]));
      },
      skewY(receiver, angle) {
        var record = need(receiver, MATRIX);
        required(arguments.length - 1, 1, 'skewY', 'SVGMatrix');
        return give(product(record.m, [1, tan(argument(angle, 'skewY') * PI / 180), 0, 1, 0, 0]));
      },
      translate(receiver, x, y) {
        var record = need(receiver, MATRIX);
        required(arguments.length - 1, 2, 'translate', 'SVGMatrix');
        var across = argument(x, 'translate');
        return give(translated(record.m, across, argument(y, 'translate')));
      }
    },

    SVGTransform: {
      __proto__: null,
      get_type(receiver) { return need(receiver, TRANSFORM).type; },
      get_matrix(receiver) { return need(receiver, TRANSFORM).matrix; },
      get_angle(receiver) { return need(receiver, TRANSFORM).angle; },
      setMatrix(receiver, matrix) {
        var record = need(receiver, TRANSFORM);
        required(arguments.length - 1, 1, 'setMatrix', 'SVGTransform');
        setTransform(record, TYPE_MATRIX, 0, matrixArgument(matrix, 'setMatrix', 'SVGTransform').m);
      },
      setRotate(receiver, angle, cx, cy) {
        var record = need(receiver, TRANSFORM);
        required(arguments.length - 1, 3, 'setRotate', 'SVGTransform');
        var context = executing('setRotate', 'SVGTransform');
        var degrees = finiteFloat(angle, context);
        var x = finiteFloat(cx, context);
        var y = finiteFloat(cy, context);
        setTransform(record, TYPE_ROTATE, degrees, translated(rotated(translated(IDENTITY, x, y), degrees), -x, -y));
      },
      setScale(receiver, sx, sy) {
        var record = need(receiver, TRANSFORM);
        required(arguments.length - 1, 2, 'setScale', 'SVGTransform');
        var context = executing('setScale', 'SVGTransform');
        var x = finiteFloat(sx, context);
        setTransform(record, TYPE_SCALE, 0, scaled(IDENTITY, x, finiteFloat(sy, context)));
      },
      setSkewX(receiver, angle) {
        var record = need(receiver, TRANSFORM);
        required(arguments.length - 1, 1, 'setSkewX', 'SVGTransform');
        var degrees = finiteFloat(angle, executing('setSkewX', 'SVGTransform'));
        setTransform(record, TYPE_SKEWX, degrees, [1, 0, tan(degrees * PI / 180), 1, 0, 0]);
      },
      setSkewY(receiver, angle) {
        var record = need(receiver, TRANSFORM);
        required(arguments.length - 1, 1, 'setSkewY', 'SVGTransform');
        var degrees = finiteFloat(angle, executing('setSkewY', 'SVGTransform'));
        setTransform(record, TYPE_SKEWY, degrees, [1, tan(degrees * PI / 180), 0, 1, 0, 0]);
      },
      setTranslate(receiver, tx, ty) {
        var record = need(receiver, TRANSFORM);
        required(arguments.length - 1, 2, 'setTranslate', 'SVGTransform');
        var context = executing('setTranslate', 'SVGTransform');
        var x = finiteFloat(tx, context);
        setTransform(record, TYPE_TRANSLATE, 0, translated(IDENTITY, x, finiteFloat(ty, context)));
      }
    },

    SVGNumber: {
      __proto__: null,
      get_value(receiver) { return need(receiver, NUMBER).value; },
      set_value(receiver, value) {
        var record = need(receiver, NUMBER);
        record.value = finiteFloat(value, setting('value', 'SVGNumber'));
      }
    },

    SVGAngle: {
      __proto__: null,
      get_unitType(receiver) { return need(receiver, ANGLE).unit; },
      get_value(receiver) {
        var record = need(receiver, ANGLE);
        return toDegrees(record.number, record.unit);
      },
      set_value(receiver, value) {
        var record = need(receiver, ANGLE);
        record.number = fromDegrees(finiteFloat(value, setting('value', 'SVGAngle')), record.unit);
      },
      get_valueInSpecifiedUnits(receiver) { return need(receiver, ANGLE).number; },
      set_valueInSpecifiedUnits(receiver, value) {
        var record = need(receiver, ANGLE);
        record.number = finiteFloat(value, setting('valueInSpecifiedUnits', 'SVGAngle'));
      },
      get_valueAsString(receiver) { return angleText(need(receiver, ANGLE)); },
      set_valueAsString(receiver, value) {
        var record = need(receiver, ANGLE);
        var text = `${value}`;
        var unit = host.angleUnit(text);
        if (unit === 0)
          throw host.domException('SyntaxError',
            `Failed to set the 'valueAsString' property on 'SVGAngle': The value provided ('${text}') is invalid.`);
        record.number = host.angleNumber(text);
        record.unit = unit;
      },
      convertToSpecifiedUnits(receiver, type) {
        var record = need(receiver, ANGLE);
        required(arguments.length - 1, 1, 'convertToSpecifiedUnits', 'SVGAngle');
        var unit = angleUnit(type);
        if (unit < UNSPECIFIED || unit > GRAD)
          throw host.domException('NotSupportedError',
            `Failed to execute 'convertToSpecifiedUnits' on 'SVGAngle': Cannot convert to unknown or invalid units (${unit}).`);
        record.number = fromDegrees(toDegrees(record.number, record.unit), unit);
        record.unit = unit;
      },
      newValueSpecifiedUnits(receiver, type, value) {
        var record = need(receiver, ANGLE);
        required(arguments.length - 1, 2, 'newValueSpecifiedUnits', 'SVGAngle');
        var unit = angleUnit(type);
        var number = finiteFloat(value, executing('newValueSpecifiedUnits', 'SVGAngle'));
        if (unit < UNSPECIFIED || unit > GRAD)
          throw host.domException('NotSupportedError',
            `Failed to execute 'newValueSpecifiedUnits' on 'SVGAngle': Cannot set value with unknown or invalid units (${unit}).`);
        record.unit = unit;
        record.number = number;
      }
    }
  };
  return implementation;
})
