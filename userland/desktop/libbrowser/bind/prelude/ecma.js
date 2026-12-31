// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- ECMAScript standard library additions
  var ECMA_OBJECT = g.Object;
  var ECMA_DEFINE = ECMA_OBJECT.defineProperty;
  var ECMA_CREATE = ECMA_OBJECT.create;
  var ECMA_ARRAY = g.Array;
  var ECMA_STRING = g.String;
  var ECMA_NUMBER = g.Number;
  var ECMA_BOOLEAN = g.Boolean;
  var ECMA_SYMBOL = g.Symbol;
  var ECMA_SYMBOL_ITERATOR = ECMA_SYMBOL.iterator;
  var ECMA_SYMBOL_ASYNC_ITERATOR = ECMA_SYMBOL.asyncIterator;
  var ECMA_SYMBOL_KEY_FOR = ECMA_SYMBOL.keyFor;
  var ECMA_TYPE_ERROR = g.TypeError;
  var ECMA_RANGE_ERROR = g.RangeError;
  var ECMA_STRING_PROTO = ECMA_STRING.prototype;
  var ECMA_STRING_INDEX_OF = UNCURRY(ECMA_STRING_PROTO.indexOf);
  var ECMA_STRING_SLICE = UNCURRY(ECMA_STRING_PROTO.slice);
  var ECMA_STRING_CHAR_CODE_AT = UNCURRY(ECMA_STRING_PROTO.charCodeAt);
  var ECMA_STRING_FROM_CHAR_CODE = ECMA_STRING.fromCharCode;
  var ECMA_ARRAY_PUSH = UNCURRY(ECMA_ARRAY.prototype.push);
  var ECMA_FUNCTION_CALL = UNCURRY(g.Function.prototype.call);
  var ECMA_FUNCTION_APPLY = UNCURRY(g.Function.prototype.apply);
  var ECMA_MAP = g.Map;
  var ECMA_MAP_PROTO = ECMA_MAP.prototype;
  var ECMA_MAP_GET = UNCURRY(ECMA_MAP_PROTO.get);
  var ECMA_MAP_SET = UNCURRY(ECMA_MAP_PROTO.set);
  var ECMA_MAP_HAS = UNCURRY(ECMA_MAP_PROTO.has);
  var ECMA_MAP_FOR_EACH = UNCURRY(ECMA_MAP_PROTO.forEach);
  var ECMA_REFLECT_OWN_KEYS = g.Reflect.ownKeys;
  var ECMA_WEAK_MAP = g.WeakMap;
  var ECMA_WEAK_MAP_PROTO = ECMA_WEAK_MAP.prototype;
  var ECMA_WEAK_MAP_GET = UNCURRY(ECMA_WEAK_MAP_PROTO.get);
  var ECMA_WEAK_MAP_SET = UNCURRY(ECMA_WEAK_MAP_PROTO.set);
  var ECMA_WEAK_MAP_HAS = UNCURRY(ECMA_WEAK_MAP_PROTO.has);
  var ECMA_SET = g.Set;
  var ECMA_SET_PROTO = ECMA_SET.prototype;
  var ECMA_SET_ADD = UNCURRY(ECMA_SET_PROTO.add);
  var ECMA_SET_HAS = UNCURRY(ECMA_SET_PROTO.has);
  var ECMA_SET_DELETE = UNCURRY(ECMA_SET_PROTO.delete);
  var ECMA_SET_FOR_EACH = UNCURRY(ECMA_SET_PROTO.forEach);
  var ECMA_SET_VALUES = UNCURRY(ECMA_SET_PROTO.values);
  var ECMA_SET_ITER_NEXT = UNCURRY(ECMA_OBJECT.getPrototypeOf(new ECMA_SET().values()).next);
  var ECMA_SET_SIZE = UNCURRY(ECMA_OBJECT.getOwnPropertyDescriptor(ECMA_SET_PROTO, 'size').get);
  var ECMA_MATH = g.Math;
  var ECMA_MATH_TRUNC = ECMA_MATH.trunc;
  var ECMA_MATH_ABS = ECMA_MATH.abs;
  var ECMA_MATH_POW = ECMA_MATH.pow;
  var ECMA_NUMBER_IS_NAN = ECMA_NUMBER.isNaN;
  var ECMA_NUMBER_IS_FINITE = ECMA_NUMBER.isFinite;
  var ECMA_NUMBER_IS_INTEGER = ECMA_NUMBER.isInteger;
  var ECMA_PROMISE = g.Promise;
  var ECMA_PROMISE_RESOLVE = UNCURRY(ECMA_PROMISE.resolve);
  var ECMA_PROMISE_REJECT = UNCURRY(ECMA_PROMISE.reject);
  var ECMA_REGEXP = g.RegExp;
  var ECMA_BIGINT = g.BigInt;
  var ECMA_BIGINT_TO_STRING = UNCURRY(ECMA_BIGINT.prototype.toString);
  var ECMA_F64 = new g.Float64Array(1);
  var ECMA_U32 = new g.Uint32Array(ECMA_F64.buffer);
  ECMA_F64[0] = 1.0;
  var ECMA_HI = ECMA_U32[1] === 0x3FF00000 ? 1 : 0;
  var ECMA_LO = 1 - ECMA_HI;

  function ecmaRequireObjectCoercible(v) {
    if (v === null || v === undefined) throw new ECMA_TYPE_ERROR('Cannot convert undefined or null to object');
    return v;
  }

  function ecmaToString(v) {
    if (typeof v === 'symbol') throw new ECMA_TYPE_ERROR('Cannot convert a Symbol value to a string');
    return ECMA_STRING(v);
  }

  function ecmaEscapeAttr(v) {
    var i = ECMA_STRING_INDEX_OF(v, '"', 0);
    if (i === -1) return v;
    var out = '';
    var start = 0;
    while (i !== -1) {
      out += ECMA_STRING_SLICE(v, start, i) + '&quot;';
      start = i + 1;
      i = ECMA_STRING_INDEX_OF(v, '"', start);
    }
    return out + ECMA_STRING_SLICE(v, start);
  }

  function ecmaCreateHTML(str, tag, attr, val) {
    ecmaRequireObjectCoercible(str);
    var s = ecmaToString(str);
    var p1 = '<' + tag;
    if (attr !== '') {
      var v = ecmaToString(val);
      p1 += ' ' + attr + '="' + ecmaEscapeAttr(v) + '"';
    }
    return p1 + '>' + s + '</' + tag + '>';
  }

  // Annex B.2.2 String.prototype HTML wrapper methods
  if (!ECMA_STRING_PROTO.anchor) hidden(ECMA_STRING_PROTO, 'anchor', { anchor(name) { return ecmaCreateHTML(this, 'a', 'name', name); } }.anchor);
  if (!ECMA_STRING_PROTO.big) hidden(ECMA_STRING_PROTO, 'big', { big() { return ecmaCreateHTML(this, 'big', '', ''); } }.big);
  if (!ECMA_STRING_PROTO.blink) hidden(ECMA_STRING_PROTO, 'blink', { blink() { return ecmaCreateHTML(this, 'blink', '', ''); } }.blink);
  if (!ECMA_STRING_PROTO.bold) hidden(ECMA_STRING_PROTO, 'bold', { bold() { return ecmaCreateHTML(this, 'b', '', ''); } }.bold);
  if (!ECMA_STRING_PROTO.fixed) hidden(ECMA_STRING_PROTO, 'fixed', { fixed() { return ecmaCreateHTML(this, 'tt', '', ''); } }.fixed);
  if (!ECMA_STRING_PROTO.fontcolor) hidden(ECMA_STRING_PROTO, 'fontcolor', { fontcolor(color) { return ecmaCreateHTML(this, 'font', 'color', color); } }.fontcolor);
  if (!ECMA_STRING_PROTO.fontsize) hidden(ECMA_STRING_PROTO, 'fontsize', { fontsize(size) { return ecmaCreateHTML(this, 'font', 'size', size); } }.fontsize);
  if (!ECMA_STRING_PROTO.italics) hidden(ECMA_STRING_PROTO, 'italics', { italics() { return ecmaCreateHTML(this, 'i', '', ''); } }.italics);
  if (!ECMA_STRING_PROTO.link) hidden(ECMA_STRING_PROTO, 'link', { link(url) { return ecmaCreateHTML(this, 'a', 'href', url); } }.link);
  if (!ECMA_STRING_PROTO.small) hidden(ECMA_STRING_PROTO, 'small', { small() { return ecmaCreateHTML(this, 'small', '', ''); } }.small);
  if (!ECMA_STRING_PROTO.strike) hidden(ECMA_STRING_PROTO, 'strike', { strike() { return ecmaCreateHTML(this, 'strike', '', ''); } }.strike);
  if (!ECMA_STRING_PROTO.sub) hidden(ECMA_STRING_PROTO, 'sub', { sub() { return ecmaCreateHTML(this, 'sub', '', ''); } }.sub);
  if (!ECMA_STRING_PROTO.sup) hidden(ECMA_STRING_PROTO, 'sup', { sup() { return ecmaCreateHTML(this, 'sup', '', ''); } }.sup);

  function ecmaIsObject(v) {
    return v !== null && (typeof v === 'object' || typeof v === 'function');
  }

  function ecmaCreateDataProperty(obj, key, value) {
    ECMA_DEFINE(obj, key, { __proto__: null, value: value, writable: true, enumerable: true, configurable: true });
  }

  function ecmaGetIterator(iterable) {
    var method = iterable[ECMA_SYMBOL_ITERATOR];
    if (typeof method !== 'function') throw new ECMA_TYPE_ERROR('Value is not iterable');
    var iterator = ECMA_FUNCTION_CALL(method, iterable);
    if (!ecmaIsObject(iterator)) throw new ECMA_TYPE_ERROR('Iterator is not an object');
    var nextMethod = iterator.next;
    return { __proto__: null, iterator: iterator, nextMethod: nextMethod };
  }

  function ecmaIteratorStep(record) {
    var result = ECMA_FUNCTION_CALL(record.nextMethod, record.iterator);
    if (!ecmaIsObject(result)) throw new ECMA_TYPE_ERROR('Iterator result is not an object');
    return result;
  }

  function ecmaIteratorClose(iterator, isAbrupt) {
    if (isAbrupt) {
      try {
        var ret = iterator.return;
        if (ret !== undefined && ret !== null) ECMA_FUNCTION_CALL(ret, iterator);
      } catch (e) {}
      return;
    }
    var retNormal = iterator.return;
    if (retNormal === undefined || retNormal === null) return;
    if (typeof retNormal !== 'function') throw new ECMA_TYPE_ERROR('Iterator return is not callable');
    var res = ECMA_FUNCTION_CALL(retNormal, iterator);
    if (!ecmaIsObject(res)) throw new ECMA_TYPE_ERROR('Iterator result is not an object');
  }

  // 20.1.2.7 Object.fromEntries ( iterable )
  if (!ECMA_OBJECT.fromEntries) {
    hidden(ECMA_OBJECT, 'fromEntries', {
      fromEntries(iterable) {
        ecmaRequireObjectCoercible(iterable);
        var obj = {};
        // One descriptor for every entry (the definition keeps none of it), and the engine's own walk, which closes the iterator on a throw.
        var entry = { __proto__: null, value: undefined, writable: true, enumerable: true, configurable: true };
        for (var item of iterable) {
          if (!ecmaIsObject(item)) throw new ECMA_TYPE_ERROR('Iterator value is not an entry object');
          var k = item[0];
          entry.value = item[1];
          ECMA_DEFINE(obj, k, entry);
        }
        return obj;
      }
    }.fromEntries);
  }

  function ecmaToPropertyKey(v) {
    if (typeof v === 'string' || typeof v === 'symbol') return v;
    if (!ecmaIsObject(v)) return ECMA_STRING(v);
    var probe = ECMA_CREATE(null);
    ecmaCreateDataProperty(probe, v, 0);
    return ECMA_REFLECT_OWN_KEYS(probe)[0];
  }

  function ecmaGroupBy(items, callbackfn, keyCoercion) {
    ecmaRequireObjectCoercible(items);
    if (typeof callbackfn !== 'function') throw new ECMA_TYPE_ERROR('Callback is not callable');
    var groups = new ECMA_MAP();
    var record = ecmaGetIterator(items);
    var k = 0;
    for (;;) {
      if (k >= 9007199254740991) {
        var errLimit = new ECMA_TYPE_ERROR('Too many elements in groupBy');
        ecmaIteratorClose(record.iterator, true);
        throw errLimit;
      }
      var step = ecmaIteratorStep(record);
      if (step.done) return groups;
      var value = step.value;
      try {
        var key = ECMA_FUNCTION_CALL(callbackfn, undefined, value, k);
        if (keyCoercion === 'property') {
          key = ecmaToPropertyKey(key);
        } else if (key === 0) {
          key = 0;
        }
        var list = ECMA_MAP_GET(groups, key);
        if (list === undefined) {
          list = [];
          ECMA_MAP_SET(groups, key, list);
        }
        ecmaCreateDataProperty(list, list.length, value);
      } catch (err) {
        ecmaIteratorClose(record.iterator, true);
        throw err;
      }
      k += 1;
    }
  }

  // 20.1.2.13 Object.groupBy ( items, callbackfn )
  if (!ECMA_OBJECT.groupBy) {
    hidden(ECMA_OBJECT, 'groupBy', {
      groupBy(items, callbackfn) {
        var groups = ecmaGroupBy(items, callbackfn, 'property');
        var obj = ECMA_CREATE(null);
        ECMA_MAP_FOR_EACH(groups, function (elements, key) {
          ecmaCreateDataProperty(obj, key, elements);
        });
        return obj;
      }
    }.groupBy);
  }

  // 24.1.2.1 Map.groupBy ( items, callbackfn )
  if (!ECMA_MAP.groupBy) {
    hidden(ECMA_MAP, 'groupBy', {
      groupBy(items, callbackfn) {
        return ecmaGroupBy(items, callbackfn, 'collection');
      }
    }.groupBy);
  }

  // 27.2.4.8 Promise.try ( callback, ...args )
  if (!ECMA_PROMISE.try) {
    hidden(ECMA_PROMISE, 'try', {
      try(callback) {
        var C = this;
        if (!ecmaIsObject(C)) throw new ECMA_TYPE_ERROR('Promise.try called on non-object');
        var args = [];
        var i;
        for (i = 1; i < arguments.length; i++) ecmaCreateDataProperty(args, i - 1, arguments[i]);
        var result;
        try {
          result = ECMA_FUNCTION_APPLY(callback, undefined, args);
        } catch (err) {
          return ECMA_PROMISE_REJECT(C, err);
        }
        return ECMA_PROMISE_RESOLVE(C, result);
      }
    }.try);
  }

  var ECMA_HEX = '0123456789abcdef';
  function ecmaHex2(n) {
    return ECMA_HEX[(n >> 4) & 15] + ECMA_HEX[n & 15];
  }
  function ecmaHex4(n) {
    return ECMA_HEX[(n >> 12) & 15] + ECMA_HEX[(n >> 8) & 15] + ECMA_HEX[(n >> 4) & 15] + ECMA_HEX[n & 15];
  }

  function ecmaIsRegExpEscapeHex(c) {
    if (c === 0x20 || c === 0xA0 || c === 0x1680 || c === 0x2028 || c === 0x2029 || c === 0x202F || c === 0x205F || c === 0x3000 || c === 0xFEFF)
      return true;
    if (c >= 0x2000 && c <= 0x200A) return true;
    if (c >= 0xD800 && c <= 0xDFFF) return true;
    // , - = < > # & ! % : ; @ ~ ' ` "
    if (c === 0x2C || c === 0x2D || c === 0x3D || c === 0x3C || c === 0x3E || c === 0x23 || c === 0x26 || c === 0x21 ||
        c === 0x25 || c === 0x3A || c === 0x3B || c === 0x40 || c === 0x7E || c === 0x27 || c === 0x60 || c === 0x22)
      return true;
    return false;
  }

  // 22.2.5.1 RegExp.escape ( S )
  if (!ECMA_REGEXP.escape) {
    hidden(ECMA_REGEXP, 'escape', {
      escape(S) {
        if (typeof S !== 'string') throw new ECMA_TYPE_ERROR('RegExp.escape requires a string');
        var len = S.length;
        var out = '';
        var i = 0;
        while (i < len) {
          var c = ECMA_STRING_CHAR_CODE_AT(S, i);
          if (c >= 0xD800 && c <= 0xDBFF && i + 1 < len) {
            var next = ECMA_STRING_CHAR_CODE_AT(S, i + 1);
            if (next >= 0xDC00 && next <= 0xDFFF) {
              out += ECMA_STRING_FROM_CHAR_CODE(c, next);
              i += 2;
              continue;
            }
          }
          if (i === 0 && ((c >= 0x30 && c <= 0x39) || (c >= 0x41 && c <= 0x5A) || (c >= 0x61 && c <= 0x7A))) {
            out += '\\x' + ecmaHex2(c);
          } else if (c === 0x5E || c === 0x24 || c === 0x5C || c === 0x2E || c === 0x2A || c === 0x2B || c === 0x3F ||
                     c === 0x28 || c === 0x29 || c === 0x5B || c === 0x5D || c === 0x7B || c === 0x7D || c === 0x7C || c === 0x2F) {
            out += '\\' + ECMA_STRING_FROM_CHAR_CODE(c);
          } else if (c === 0x09) {
            out += '\\t';
          } else if (c === 0x0A) {
            out += '\\n';
          } else if (c === 0x0B) {
            out += '\\v';
          } else if (c === 0x0C) {
            out += '\\f';
          } else if (c === 0x0D) {
            out += '\\r';
          } else if (ecmaIsRegExpEscapeHex(c)) {
            if (c <= 0xFF) out += '\\x' + ecmaHex2(c);
            else out += '\\u' + ecmaHex4(c);
          } else {
            out += ECMA_STRING_FROM_CHAR_CODE(c);
          }
          i += 1;
        }
        return out;
      }
    }.escape);
  }

  function ecmaCanBeHeldWeakly(v) {
    if (ecmaIsObject(v)) return true;
    if (typeof v === 'symbol' && ECMA_SYMBOL_KEY_FOR(v) === undefined) return true;
    return false;
  }

  // Map.prototype.getOrInsert ( key, value )
  if (!ECMA_MAP_PROTO.getOrInsert) {
    hidden(ECMA_MAP_PROTO, 'getOrInsert', {
      getOrInsert(key, value) {
        if (key === 0) key = 0;
        if (ECMA_MAP_HAS(this, key)) return ECMA_MAP_GET(this, key);
        ECMA_MAP_SET(this, key, value);
        return value;
      }
    }.getOrInsert);
  }

  // Map.prototype.getOrInsertComputed ( key, callback )
  if (!ECMA_MAP_PROTO.getOrInsertComputed) {
    hidden(ECMA_MAP_PROTO, 'getOrInsertComputed', {
      getOrInsertComputed(key, callback) {
        ECMA_MAP_HAS(this, undefined);
        if (typeof callback !== 'function') throw new ECMA_TYPE_ERROR('Callback is not callable');
        if (key === 0) key = 0;
        if (ECMA_MAP_HAS(this, key)) return ECMA_MAP_GET(this, key);
        var value = ECMA_FUNCTION_CALL(callback, undefined, key);
        ECMA_MAP_SET(this, key, value);
        return value;
      }
    }.getOrInsertComputed);
  }

  // WeakMap.prototype.getOrInsert ( key, value )
  if (!ECMA_WEAK_MAP_PROTO.getOrInsert) {
    hidden(ECMA_WEAK_MAP_PROTO, 'getOrInsert', {
      getOrInsert(key, value) {
        ECMA_WEAK_MAP_HAS(this, undefined);
        if (!ecmaCanBeHeldWeakly(key)) throw new ECMA_TYPE_ERROR('Invalid value used as weak map key');
        if (ECMA_WEAK_MAP_HAS(this, key)) return ECMA_WEAK_MAP_GET(this, key);
        ECMA_WEAK_MAP_SET(this, key, value);
        return value;
      }
    }.getOrInsert);
  }

  // WeakMap.prototype.getOrInsertComputed ( key, callback )
  if (!ECMA_WEAK_MAP_PROTO.getOrInsertComputed) {
    hidden(ECMA_WEAK_MAP_PROTO, 'getOrInsertComputed', {
      getOrInsertComputed(key, callback) {
        ECMA_WEAK_MAP_HAS(this, undefined);
        if (!ecmaCanBeHeldWeakly(key)) throw new ECMA_TYPE_ERROR('Invalid value used as weak map key');
        if (typeof callback !== 'function') throw new ECMA_TYPE_ERROR('Callback is not callable');
        if (ECMA_WEAK_MAP_HAS(this, key)) return ECMA_WEAK_MAP_GET(this, key);
        var value = ECMA_FUNCTION_CALL(callback, undefined, key);
        ECMA_WEAK_MAP_SET(this, key, value);
        return value;
      }
    }.getOrInsertComputed);
  }

  function ecmaBigIntBitLength(n) {
    var hex = ECMA_BIGINT_TO_STRING(n, 16);
    var top = ECMA_STRING_CHAR_CODE_AT(hex, 0);
    var d = top <= 0x39 ? top - 0x30 : top - 0x61 + 10;
    var lead = d >= 8 ? 4 : d >= 4 ? 3 : d >= 2 ? 2 : 1;
    return (hex.length - 1) * 4 + lead;
  }

  function ecmaNumberToScaledBigInt(x) {
    ECMA_F64[0] = x;
    var hi = ECMA_U32[ECMA_HI];
    var lo = ECMA_U32[ECMA_LO];
    var neg = (hi & 0x80000000) !== 0;
    var exp = (hi >>> 20) & 0x7FF;
    var fracHi = hi & 0xFFFFF;
    var mant;
    if (exp === 0) {
      mant = (ECMA_BIGINT(fracHi) << 32n) | ECMA_BIGINT(lo);
    } else {
      mant = ((ECMA_BIGINT(fracHi | 0x100000) << 32n) | ECMA_BIGINT(lo)) << ECMA_BIGINT(exp - 1);
    }
    return neg ? -mant : mant;
  }

  function ecmaScaledBigIntToNumber(total) {
    if (total === 0n) return 0;
    var neg = total < 0n;
    var abs = neg ? -total : total;
    var bits = ecmaBigIntBitLength(abs);
    if (bits <= 52) {
      ECMA_U32[ECMA_HI] = (neg ? 0x80000000 : 0) | ECMA_NUMBER(abs >> 32n);
      ECMA_U32[ECMA_LO] = ECMA_NUMBER(abs & 0xFFFFFFFFn);
      return ECMA_F64[0];
    }
    var shift = bits - 53;
    var q = abs >> ECMA_BIGINT(shift);
    if (shift > 0) {
      var shiftBig = ECMA_BIGINT(shift);
      var rem = abs - (q << shiftBig);
      var half = 1n << ECMA_BIGINT(shift - 1);
      if (rem > half || (rem === half && (q & 1n) === 1n)) {
        q += 1n;
        if (q === 0x20000000000000n) {
          q = 0x10000000000000n;
          bits += 1;
        }
      }
    }
    var exp = bits - 52;
    if (exp >= 2047) return neg ? -Infinity : Infinity;
    var frac = q - 0x10000000000000n;
    ECMA_U32[ECMA_HI] = (neg ? 0x80000000 : 0) | (exp << 20) | ECMA_NUMBER(frac >> 32n);
    ECMA_U32[ECMA_LO] = ECMA_NUMBER(frac & 0xFFFFFFFFn);
    return ECMA_F64[0];
  }

  // Math.sumPrecise ( items )
  if (!ECMA_MATH.sumPrecise) {
    hidden(ECMA_MATH, 'sumPrecise', {
      sumPrecise(items) {
        ecmaRequireObjectCoercible(items);
        var record = ecmaGetIterator(items);
        var state = 0; // 0: MINUS_ZERO, 1: FINITE, 2: PLUS_INF, 3: MINUS_INF, 4: NAN
        var total = 0n;
        for (;;) {
          var step = ecmaIteratorStep(record);
          if (step.done) break;
          var x = step.value;
          if (typeof x !== 'number') {
            var err = new ECMA_TYPE_ERROR('Math.sumPrecise requires numbers');
            ecmaIteratorClose(record.iterator, true);
            throw err;
          }
          if (state === 4) continue;
          if (ECMA_NUMBER_IS_NAN(x)) {
            state = 4;
          } else if (x === Infinity) {
            state = state === 3 ? 4 : 2;
          } else if (x === -Infinity) {
            state = state === 2 ? 4 : 3;
          } else if (state === 2 || state === 3) {
            continue;
          } else if (x === 0) {
            if (1 / x > 0 && state === 0) state = 1;
          } else {
            state = 1;
            total += ecmaNumberToScaledBigInt(x);
          }
        }
        if (state === 0) return -0;
        if (state === 4) return NaN;
        if (state === 2) return Infinity;
        if (state === 3) return -Infinity;
        return ecmaScaledBigIntToNumber(total);
      }
    }.sumPrecise);
  }

  function ecmaGetSetRecord(obj) {
    if (!ecmaIsObject(obj)) throw new ECMA_TYPE_ERROR('Set operation argument must be an object');
    var rawSize = obj.size;
    var numSize = +rawSize;
    if (ECMA_NUMBER_IS_NAN(numSize)) throw new ECMA_TYPE_ERROR('Set record size is NaN');
    var intSize = (numSize === Infinity || numSize === -Infinity) ? numSize : (numSize === 0 ? 0 : ECMA_MATH_TRUNC(numSize));
    if (intSize < 0) throw new ECMA_RANGE_ERROR('Set record size must be non-negative');
    var has = obj.has;
    if (typeof has !== 'function') throw new ECMA_TYPE_ERROR('Set record has is not callable');
    var keys = obj.keys;
    if (typeof keys !== 'function') throw new ECMA_TYPE_ERROR('Set record keys is not callable');
    return { __proto__: null, setObject: obj, size: intSize, has: has, keys: keys };
  }

  function ecmaGetKeysIterator(setRecord) {
    var iterator = ECMA_FUNCTION_CALL(setRecord.keys, setRecord.setObject);
    if (!ecmaIsObject(iterator)) throw new ECMA_TYPE_ERROR('Set keys iterator is not an object');
    var nextMethod = iterator.next;
    return { __proto__: null, iterator: iterator, nextMethod: nextMethod };
  }

  function ecmaCloneSet(setObj) {
    var out = new ECMA_SET();
    ECMA_SET_FOR_EACH(setObj, function (v) {
      ECMA_SET_ADD(out, v);
    });
    return out;
  }

  // 24.2.4.19 Set.prototype.union ( other )
  if (!ECMA_SET_PROTO.union) {
    hidden(ECMA_SET_PROTO, 'union', {
      union(other) {
        ECMA_SET_SIZE(this);
        var otherRec = ecmaGetSetRecord(other);
        var keysIter = ecmaGetKeysIterator(otherRec);
        var result = ecmaCloneSet(this);
        for (;;) {
          var step = ecmaIteratorStep(keysIter);
          if (step.done) return result;
          var e = step.value;
          if (e === 0) e = 0;
          ECMA_SET_ADD(result, e);
        }
      }
    }.union);
  }

  // 24.2.4.9 Set.prototype.intersection ( other )
  if (!ECMA_SET_PROTO.intersection) {
    hidden(ECMA_SET_PROTO, 'intersection', {
      intersection(other) {
        var thisSize = ECMA_SET_SIZE(this);
        var otherRec = ecmaGetSetRecord(other);
        var result = new ECMA_SET();
        if (thisSize <= otherRec.size) {
          var iter = ECMA_SET_VALUES(this);
          for (;;) {
            var step = ECMA_SET_ITER_NEXT(iter);
            if (step.done) return result;
            var e = step.value;
            var inOther = ECMA_BOOLEAN(ECMA_FUNCTION_CALL(otherRec.has, otherRec.setObject, e));
            if (inOther && ECMA_SET_HAS(this, e)) ECMA_SET_ADD(result, e);
          }
        }
        var keysIter = ecmaGetKeysIterator(otherRec);
        for (;;) {
          var kstep = ecmaIteratorStep(keysIter);
          if (kstep.done) return result;
          var ke = kstep.value;
          if (ke === 0) ke = 0;
          if (ECMA_SET_HAS(this, ke)) ECMA_SET_ADD(result, ke);
        }
      }
    }.intersection);
  }

  // 24.2.4.5 Set.prototype.difference ( other )
  if (!ECMA_SET_PROTO.difference) {
    hidden(ECMA_SET_PROTO, 'difference', {
      difference(other) {
        var thisSize = ECMA_SET_SIZE(this);
        var otherRec = ecmaGetSetRecord(other);
        var result = ecmaCloneSet(this);
        if (thisSize <= otherRec.size) {
          var iter = ECMA_SET_VALUES(result);
          for (;;) {
            var step = ECMA_SET_ITER_NEXT(iter);
            if (step.done) return result;
            var e = step.value;
            var inOther = ECMA_BOOLEAN(ECMA_FUNCTION_CALL(otherRec.has, otherRec.setObject, e));
            if (inOther) ECMA_SET_DELETE(result, e);
          }
        }
        var keysIter = ecmaGetKeysIterator(otherRec);
        for (;;) {
          var kstep = ecmaIteratorStep(keysIter);
          if (kstep.done) return result;
          var ke = kstep.value;
          if (ke === 0) ke = 0;
          ECMA_SET_DELETE(result, ke);
        }
      }
    }.difference);
  }

  // 24.2.4.17 Set.prototype.symmetricDifference ( other )
  if (!ECMA_SET_PROTO.symmetricDifference) {
    hidden(ECMA_SET_PROTO, 'symmetricDifference', {
      symmetricDifference(other) {
        ECMA_SET_SIZE(this);
        var otherRec = ecmaGetSetRecord(other);
        var keysIter = ecmaGetKeysIterator(otherRec);
        var result = ecmaCloneSet(this);
        for (;;) {
          var step = ecmaIteratorStep(keysIter);
          if (step.done) return result;
          var e = step.value;
          if (e === 0) e = 0;
          var inResult = ECMA_SET_HAS(result, e);
          if (ECMA_SET_HAS(this, e)) {
            if (inResult) ECMA_SET_DELETE(result, e);
          } else if (!inResult) {
            ECMA_SET_ADD(result, e);
          }
        }
      }
    }.symmetricDifference);
  }

  // 24.2.4.11 Set.prototype.isSubsetOf ( other )
  if (!ECMA_SET_PROTO.isSubsetOf) {
    hidden(ECMA_SET_PROTO, 'isSubsetOf', {
      isSubsetOf(other) {
        var thisSize = ECMA_SET_SIZE(this);
        var otherRec = ecmaGetSetRecord(other);
        if (thisSize > otherRec.size) return false;
        var iter = ECMA_SET_VALUES(this);
        for (;;) {
          var step = ECMA_SET_ITER_NEXT(iter);
          if (step.done) return true;
          var e = step.value;
          var inOther = ECMA_BOOLEAN(ECMA_FUNCTION_CALL(otherRec.has, otherRec.setObject, e));
          if (!inOther) return false;
        }
      }
    }.isSubsetOf);
  }

  // 24.2.4.12 Set.prototype.isSupersetOf ( other )
  if (!ECMA_SET_PROTO.isSupersetOf) {
    hidden(ECMA_SET_PROTO, 'isSupersetOf', {
      isSupersetOf(other) {
        var thisSize = ECMA_SET_SIZE(this);
        var otherRec = ecmaGetSetRecord(other);
        if (thisSize < otherRec.size) return false;
        var keysIter = ecmaGetKeysIterator(otherRec);
        for (;;) {
          var step = ecmaIteratorStep(keysIter);
          if (step.done) return true;
          var e = step.value;
          if (!ECMA_SET_HAS(this, e)) {
            ecmaIteratorClose(keysIter.iterator, false);
            return false;
          }
        }
      }
    }.isSupersetOf);
  }

  // 24.2.4.10 Set.prototype.isDisjointFrom ( other )
  if (!ECMA_SET_PROTO.isDisjointFrom) {
    hidden(ECMA_SET_PROTO, 'isDisjointFrom', {
      isDisjointFrom(other) {
        var thisSize = ECMA_SET_SIZE(this);
        var otherRec = ecmaGetSetRecord(other);
        if (thisSize <= otherRec.size) {
          var iter = ECMA_SET_VALUES(this);
          for (;;) {
            var step = ECMA_SET_ITER_NEXT(iter);
            if (step.done) return true;
            var e = step.value;
            var inOther = ECMA_BOOLEAN(ECMA_FUNCTION_CALL(otherRec.has, otherRec.setObject, e));
            if (inOther) return false;
          }
        }
        var keysIter = ecmaGetKeysIterator(otherRec);
        for (;;) {
          var kstep = ecmaIteratorStep(keysIter);
          if (kstep.done) return true;
          var ke = kstep.value;
          if (ECMA_SET_HAS(this, ke)) {
            ecmaIteratorClose(keysIter.iterator, false);
            return false;
          }
        }
      }
    }.isDisjointFrom);
  }

  // 23.1.2 Array.fromAsync ( asyncItems, mapfn, thisArg )
  function ecmaGetMethod(obj, key) {
    var method = obj[key];
    if (method === undefined || method === null) return undefined;
    if (typeof method !== 'function') throw new ECMA_TYPE_ERROR('property is not a function');
    return method;
  }

  async function ecmaFromAsync(ctor, items, mapper, thisArg) {
    var mapping = mapper !== undefined;
    if (mapping && typeof mapper !== 'function') throw new ECMA_TYPE_ERROR('mapfn is not a function');
    var asyncMethod = ecmaGetMethod(items, ECMA_SYMBOL_ASYNC_ITERATOR);
    var syncMethod = asyncMethod === undefined ? ecmaGetMethod(items, ECMA_SYMBOL_ITERATOR) : undefined;
    var constructs = native.isConstructor(ctor);
    var result;
    var k = 0;
    if (asyncMethod !== undefined || syncMethod !== undefined) {
      // The loop reads next once and closes the iterator on a throw.  A sync iterator's values are awaited in the body of a plain
      // for-of, so that a rejected one closes it too.
      var iterator = ECMA_FUNCTION_CALL(asyncMethod !== undefined ? asyncMethod : syncMethod, items);
      if (!ecmaIsObject(iterator)) throw new ECMA_TYPE_ERROR('iterator is not an object');
      var source = { __proto__: null };
      ecmaCreateDataProperty(source, asyncMethod !== undefined ? ECMA_SYMBOL_ASYNC_ITERATOR : ECMA_SYMBOL_ITERATOR, function () { return iterator; });
      result = constructs ? new ctor() : [];
      if (asyncMethod !== undefined) {
        for await (var value of source) {
          if (mapping) value = await ECMA_FUNCTION_CALL(mapper, thisArg, value, k);
          ecmaCreateDataProperty(result, k, value);
          k++;
        }
      } else {
        for (var next of source) {
          var item = await next;
          if (mapping) item = await ECMA_FUNCTION_CALL(mapper, thisArg, item, k);
          ecmaCreateDataProperty(result, k, item);
          k++;
        }
      }
      result.length = k;
      return result;
    }
    var like = ECMA_OBJECT(items);
    var length = +like.length;
    length = length > 0 ? ECMA_MATH_TRUNC(length) : 0;
    if (length > 9007199254740991) length = 9007199254740991;
    result = constructs ? new ctor(length) : new ECMA_ARRAY(length);
    for (; k < length; k++) {
      var element = await like[k];
      if (mapping) element = await ECMA_FUNCTION_CALL(mapper, thisArg, element, k);
      ecmaCreateDataProperty(result, k, element);
    }
    result.length = length;
    return result;
  }

  if (!ECMA_ARRAY.fromAsync) {
    hidden(ECMA_ARRAY, 'fromAsync', {
      fromAsync(items, mapper = undefined, thisArg = undefined) {
        return ecmaFromAsync(this, items, mapper, thisArg);
      }
    }.fromAsync);
  }
