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
  // to float.  Also the members of SVGTransformList: the list a page holds is a Proxy of the wrapper the engine made,
  // whose indices are the transforms the attribute lists, and its record is in the WeakMap under both.  The attribute's
  // text is the one truth: the transforms are read again when it changes, and a change of the list, of a transform in
  // it or of that transform's matrix writes it.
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
  var LIST = 6;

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

  // Writing a matrix that is a transform's makes the transform a matrix one, and writes the list it is in.
  function matrixSet(receiver, index, name, value) {
    var record = need(receiver, MATRIX);
    var number = finiteDouble(value, setting(name, 'SVGMatrix'));
    var owner = record.owner;
    if (owner !== null) changing(owner, setting(name, 'SVGMatrix'));
    record.m[index] = number;
    if (owner !== null) {
      owner.type = TYPE_MATRIX;
      owner.angle = 0;
      owner.cx = 0;
      owner.cy = 0;
      changed(owner);
    }
  }

  // The number of an argument of a matrix method.
  function argument(value, method) {
    return finiteDouble(value, executing(method, 'SVGMatrix'));
  }

  // ---- Transforms.

  // The record of a new transform of a matrix (a copy of the six numbers), with its object and its matrix's.
  // cx and cy are a rotation's center; list is the list record it is in.
  function transformRecord(type, angle, cx, cy, m) {
    var record = { __proto__: null, kind: TRANSFORM, type: type, angle: angle, cx: cx, cy: cy,
      matrix: null, values: null, object: null, list: null };
    var matrix = matrixRecord(m[0], m[1], m[2], m[3], m[4], m[5]);
    matrix.owner = record;
    record.values = matrix;
    record.matrix = make('SVGMatrix', matrix);
    record.object = make('SVGTransform', record);
    return record;
  }

  // A new transform of a matrix.
  function makeTransform(m) {
    return transformRecord(TYPE_MATRIX, 0, 0, 0, m).object;
  }

  function setTransform(record, type, angle, cx, cy, m) {
    var values = record.values.m, i;
    for (i = 0; i < 6; i++) values[i] = m[i];
    record.type = type;
    record.angle = angle;
    record.cx = cx;
    record.cy = cy;
  }

  // What comes before a change of a transform: its list reads the attribute again, and a read-only one refuses.
  function changing(record, context) {
    var list = record.list;
    if (list === null) return;
    sync(list);
    if (record.list === list && list.readonly) locked(context);
  }

  // What comes after it: the list the transform is still in is written.
  function changed(record) {
    if (record.list !== null) store(record.list);
  }

  // One of the set methods of a transform, after its arguments are checked.
  function applyTransform(record, method, type, angle, cx, cy, m) {
    changing(record, executing(method, 'SVGTransform'));
    setTransform(record, type, angle, cx, cy, m);
    changed(record);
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

  // ---- Transform lists.

  // The record of the transform whose eight numbers (type, count of written arguments, six arguments) start at raw[at].
  function readTransform(raw, at) {
    var type = raw[at], written = raw[at + 1];
    var a = fround(raw[at + 2]), b = fround(raw[at + 3]), c = fround(raw[at + 4]);
    var d = fround(raw[at + 5]), e = fround(raw[at + 6]), f = fround(raw[at + 7]);
    var x, y;
    if (type === TYPE_MATRIX) return transformRecord(type, 0, 0, 0, [a, b, c, d, e, f]);
    if (type === TYPE_TRANSLATE) {
      y = written === 2 ? b : 0;
      return transformRecord(type, 0, 0, 0, translated(IDENTITY, a, y));
    }
    if (type === TYPE_SCALE) {
      y = written === 2 ? b : a;
      return transformRecord(type, 0, 0, 0, scaled(IDENTITY, a, y));
    }
    if (type === TYPE_ROTATE) {
      x = written === 3 ? b : 0;
      y = written === 3 ? c : 0;
      return transformRecord(type, a, x, y, translated(rotated(translated(IDENTITY, x, y), a), -x, -y));
    }
    if (type === TYPE_SKEWX) return transformRecord(type, a, 0, 0, [1, 0, tan(a * PI / 180), 1, 0, 0]);
    return transformRecord(type, a, 0, 0, [1, tan(a * PI / 180), 0, 1, 0, 0]);
  }

  // Takes every transform out of a list.
  function release(list) {
    var i;
    for (i = 0; i < list.count; i++) list.items[i].list = null;
    list.items = { __proto__: null };
    list.count = 0;
  }

  // A number as the attribute writes it: six significant digits, without the trailing zeros unless in exponent form.
  function digits(value) {
    var text = call(host.toPrecision, value, 6);
    var number = +text;
    var size = number < 0 ? -number : number;
    if (size !== 0 && (size >= 1e6 || size < 1e-6)) return text;
    return `${number + 0}`;
  }

  // The text of one transform.
  function transformText(record) {
    var m = record.values.m;
    if (record.type === TYPE_MATRIX)
      return `matrix(${digits(m[0])} ${digits(m[1])} ${digits(m[2])} ${digits(m[3])} ${digits(m[4])} ${digits(m[5])})`;
    if (record.type === TYPE_TRANSLATE) return `translate(${digits(m[4])} ${digits(m[5])})`;
    if (record.type === TYPE_SCALE) return `scale(${digits(m[0])} ${digits(m[3])})`;
    if (record.type === TYPE_ROTATE) {
      if (record.cx !== 0 || record.cy !== 0) return `rotate(${digits(record.angle)} ${digits(record.cx)} ${digits(record.cy)})`;
      return `rotate(${digits(record.angle)})`;
    }
    if (record.type === TYPE_SKEWX) return `skewX(${digits(record.angle)})`;
    return `skewY(${digits(record.angle)})`;
  }

  // Writes a list to its attribute, removing it when the list is empty.  The text read back is the list's own, so the
  // transforms stay.
  function store(list) {
    var text = null, i;
    if (list.count > 0) {
      text = transformText(list.items[0]);
      for (i = 1; i < list.count; i++) text = `${text} ${transformText(list.items[i])}`;
    }
    host.transformWrite(list.wrapper, text);
    list.text = host.transformText(list.wrapper);
  }

  // Reads the list's attribute again when its text changed; the transforms read before leave the list.
  function sync(list) {
    var text = host.transformText(list.wrapper);
    if (text === list.text) return;
    release(list);
    list.text = text;
    var raw = host.transformRead(list.wrapper);
    var total = raw.length / 8, i, record;
    for (i = 0; i < total; i++) {
      record = readTransform(raw, i * 8);
      record.list = list;
      list.items[i] = record;
    }
    list.count = total;
  }

  // The index a property key names, or -1.
  function indexOf(key) {
    if (typeof key !== 'string') return -1;
    var n = key >>> 0;
    if (`${n}` !== key || n === 4294967295) return -1;
    return n;
  }

  // The handler of a list's Proxy: its indices are the list's transforms, which a page writes but cannot remove.
  function traps(list) {
    return {
      __proto__: null,
      get(target, key, receiver) {
        var n = indexOf(key);
        if (n < 0) return host.reflectGet(target, key, receiver);
        sync(list);
        if (n < list.count) return list.items[n].object;
        return undefined;
      },
      has(target, key) {
        var n = indexOf(key);
        if (n < 0) return host.reflectHas(target, key);
        sync(list);
        return n < list.count;
      },
      getOwnPropertyDescriptor(target, key) {
        var n = indexOf(key);
        if (n < 0) return host.getOwnPropertyDescriptor(target, key);
        sync(list);
        if (n >= list.count) return undefined;
        return { __proto__: null, value: list.items[n].object, writable: true, enumerable: true, configurable: true };
      },
      ownKeys(target) {
        sync(list);
        var own = host.reflectOwnKeys(target);
        var count = list.count, keys = { __proto__: null, length: count + own.length }, i;
        for (i = 0; i < count; i++) keys[i] = `${i}`;
        for (i = 0; i < own.length; i++) keys[count + i] = own[i];
        return keys;
      },
      set(target, key, value, receiver) {
        var n = indexOf(key);
        if (n < 0) return host.reflectSet(target, key, value, receiver);
        assign(list, n, value);
        return true;
      },
      defineProperty(target, key, descriptor) {
        var n = indexOf(key);
        if (n < 0) return host.reflectDefineProperty(target, key, descriptor);
        if (host.getOwnPropertyDescriptor(descriptor, 'value') === undefined) return false;
        assign(list, n, descriptor.value);
        return true;
      },
      deleteProperty(target, key) {
        var n = indexOf(key);
        if (n < 0) return host.reflectDeleteProperty(target, key);
        sync(list);
        return n >= list.count;
      },
      preventExtensions() {
        return false;
      }
    };
  }

  // The IndexSizeError of an index past the list.
  function bounds(list, at, context) {
    if (at < list.count) return;
    var relation = at === list.count ? 'greater than or equal to' : 'greater than';
    throw host.domException('IndexSizeError',
      `${context}The index provided (${at}) is ${relation} the maximum bound (${list.count}).`);
  }

  // The NoModificationAllowedError of a change to what an animVal holds.
  function locked(context) {
    throw host.domException('NoModificationAllowedError', `${context}This object is read-only.`);
  }

  // The record of an argument that must be an SVGTransform; parameter is the argument's place, from 1.
  function transformArgument(value, context, parameter) {
    var record = call(weakMapGet, records, value);
    if (record === undefined || record.kind !== TRANSFORM)
      throw new TypeError(`${context}parameter ${parameter} is not of type 'SVGTransform'.`);
    return record;
  }

  // The transform to put in a list: the one given when it is in no list, else a copy.  Its list reads the attribute
  // first: a change of the attribute may have taken the transform out of it.
  function adopt(list, record) {
    var taken = record;
    if (record.list !== null) sync(record.list);
    if (record.list !== null)
      taken = transformRecord(record.type, record.angle, record.cx, record.cy, record.values.m);
    taken.list = list;
    return taken;
  }

  // Puts a transform at a place (the end when past it), moving those after it down.
  function place(list, at, record) {
    var to = at > list.count ? list.count : at, i;
    for (i = list.count; i > to; i--) list.items[i] = list.items[i - 1];
    list.items[to] = record;
    list.count++;
  }

  // Takes the transform at a place out, moving those after it up.
  function take(list, at) {
    var i;
    list.items[at].list = null;
    for (i = at; i < list.count - 1; i++) list.items[i] = list.items[i + 1];
    delete list.items[list.count - 1];
    list.count--;
  }

  // Puts a transform in the place of the one there.
  function replace(list, at, record) {
    var taken = adopt(list, record);
    list.items[at].list = null;
    list.items[at] = taken;
    return taken;
  }

  // What a write of an index does: replaceItem, with its own message.
  function assign(list, at, value) {
    var context = `Failed to set an indexed property [${at}] on 'SVGTransformList': `;
    var record = transformArgument(value, context, 2);
    if (list.readonly) locked(context);
    sync(list);
    bounds(list, at, context);
    replace(list, at, record);
    store(list);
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

    // The point an element's getPointAtLength gives.
    makePoint: function (x, y) {
      return make('SVGPoint', { __proto__: null, kind: POINT, x: x, y: y });
    },

    // The list of a wrapper the engine made of a transform attribute, the same Proxy every time.
    transformList: function (wrapper, readonly) {
      var record = call(weakMapGet, records, wrapper);
      if (record !== undefined) return record.proxy;
      record = { __proto__: null, kind: LIST, wrapper: wrapper, proxy: null, readonly: readonly, text: null, count: 0,
        items: { __proto__: null } };
      record.proxy = new host.Proxy(wrapper, traps(record));
      call(weakMapSet, records, wrapper, record);
      call(weakMapSet, records, record.proxy, record);
      return record.proxy;
    },

    SVGTransformList: {
      __proto__: null,
      get_length(receiver) {
        var list = need(receiver, LIST);
        sync(list);
        return list.count;
      },
      get_numberOfItems(receiver) {
        var list = need(receiver, LIST);
        sync(list);
        return list.count;
      },
      getItem(receiver, index) {
        var list = need(receiver, LIST);
        required(arguments.length - 1, 1, 'getItem', 'SVGTransformList');
        var at = index >>> 0;
        sync(list);
        bounds(list, at, executing('getItem', 'SVGTransformList'));
        return list.items[at].object;
      },
      appendItem(receiver, item) {
        var list = need(receiver, LIST);
        required(arguments.length - 1, 1, 'appendItem', 'SVGTransformList');
        var context = executing('appendItem', 'SVGTransformList');
        var record = transformArgument(item, context, 1);
        if (list.readonly) locked(context);
        sync(list);
        var taken = adopt(list, record);
        place(list, list.count, taken);
        store(list);
        return taken.object;
      },
      clear(receiver) {
        var list = need(receiver, LIST);
        if (list.readonly) locked(executing('clear', 'SVGTransformList'));
        sync(list);
        release(list);
        store(list);
      },
      consolidate(receiver) {
        var list = need(receiver, LIST);
        if (list.readonly) locked(executing('consolidate', 'SVGTransformList'));
        sync(list);
        if (list.count === 0) return null;
        var m = list.items[0].values.m, i;
        for (i = 1; i < list.count; i++) m = product(m, list.items[i].values.m);
        var record = transformRecord(TYPE_MATRIX, 0, 0, 0, m);
        release(list);
        record.list = list;
        place(list, 0, record);
        store(list);
        return record.object;
      },
      createSVGTransformFromMatrix(receiver, matrix) {
        need(receiver, LIST);
        required(arguments.length - 1, 1, 'createSVGTransformFromMatrix', 'SVGTransformList');
        return makeTransform(matrixArgument(matrix, 'createSVGTransformFromMatrix', 'SVGTransformList').m);
      },
      initialize(receiver, item) {
        var list = need(receiver, LIST);
        required(arguments.length - 1, 1, 'initialize', 'SVGTransformList');
        var context = executing('initialize', 'SVGTransformList');
        var record = transformArgument(item, context, 1);
        if (list.readonly) locked(context);
        sync(list);
        var taken = adopt(list, record);
        release(list);
        taken.list = list;
        place(list, 0, taken);
        store(list);
        return taken.object;
      },
      insertItemBefore(receiver, item, index) {
        var list = need(receiver, LIST);
        required(arguments.length - 1, 2, 'insertItemBefore', 'SVGTransformList');
        var context = executing('insertItemBefore', 'SVGTransformList');
        var record = transformArgument(item, context, 1);
        var at = index >>> 0;
        if (list.readonly) locked(context);
        sync(list);
        var taken = adopt(list, record);
        place(list, at, taken);
        store(list);
        return taken.object;
      },
      removeItem(receiver, index) {
        var list = need(receiver, LIST);
        required(arguments.length - 1, 1, 'removeItem', 'SVGTransformList');
        var context = executing('removeItem', 'SVGTransformList');
        var at = index >>> 0;
        if (list.readonly) locked(context);
        sync(list);
        bounds(list, at, context);
        var removed = list.items[at];
        take(list, at);
        store(list);
        return removed.object;
      },
      replaceItem(receiver, item, index) {
        var list = need(receiver, LIST);
        required(arguments.length - 1, 2, 'replaceItem', 'SVGTransformList');
        var context = executing('replaceItem', 'SVGTransformList');
        var record = transformArgument(item, context, 1);
        var at = index >>> 0;
        if (list.readonly) locked(context);
        sync(list);
        bounds(list, at, context);
        var taken = replace(list, at, record);
        store(list);
        return taken.object;
      }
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
        applyTransform(record, 'setMatrix', TYPE_MATRIX, 0, 0, 0, matrixArgument(matrix, 'setMatrix', 'SVGTransform').m);
      },
      setRotate(receiver, angle, cx, cy) {
        var record = need(receiver, TRANSFORM);
        required(arguments.length - 1, 3, 'setRotate', 'SVGTransform');
        var context = executing('setRotate', 'SVGTransform');
        var degrees = finiteFloat(angle, context);
        var x = finiteFloat(cx, context);
        var y = finiteFloat(cy, context);
        var m = translated(rotated(translated(IDENTITY, x, y), degrees), -x, -y);
        applyTransform(record, 'setRotate', TYPE_ROTATE, degrees, x, y, m);
      },
      setScale(receiver, sx, sy) {
        var record = need(receiver, TRANSFORM);
        required(arguments.length - 1, 2, 'setScale', 'SVGTransform');
        var context = executing('setScale', 'SVGTransform');
        var x = finiteFloat(sx, context);
        var m = scaled(IDENTITY, x, finiteFloat(sy, context));
        applyTransform(record, 'setScale', TYPE_SCALE, 0, 0, 0, m);
      },
      setSkewX(receiver, angle) {
        var record = need(receiver, TRANSFORM);
        required(arguments.length - 1, 1, 'setSkewX', 'SVGTransform');
        var degrees = finiteFloat(angle, executing('setSkewX', 'SVGTransform'));
        applyTransform(record, 'setSkewX', TYPE_SKEWX, degrees, 0, 0, [1, 0, tan(degrees * PI / 180), 1, 0, 0]);
      },
      setSkewY(receiver, angle) {
        var record = need(receiver, TRANSFORM);
        required(arguments.length - 1, 1, 'setSkewY', 'SVGTransform');
        var degrees = finiteFloat(angle, executing('setSkewY', 'SVGTransform'));
        applyTransform(record, 'setSkewY', TYPE_SKEWY, degrees, 0, 0, [1, tan(degrees * PI / 180), 0, 1, 0, 0]);
      },
      setTranslate(receiver, tx, ty) {
        var record = need(receiver, TRANSFORM);
        required(arguments.length - 1, 2, 'setTranslate', 'SVGTransform');
        var context = executing('setTranslate', 'SVGTransform');
        var x = finiteFloat(tx, context);
        var m = translated(IDENTITY, x, finiteFloat(ty, context));
        applyTransform(record, 'setTranslate', TYPE_TRANSLATE, 0, 0, 0, m);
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
