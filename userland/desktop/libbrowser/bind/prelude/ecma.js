// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- ECMAScript standard library additions
  var ECMA_DEFINE = Object.defineProperty;
  var ECMA_CREATE = Object.create;
  var ECMA_OBJECT = Object;
  var ECMA_ARRAY = Array;
  var ECMA_STRING = String;
  var ECMA_NUMBER = Number;
  var ECMA_BOOLEAN = Boolean;
  var ECMA_SYMBOL = Symbol;
  var ECMA_SYMBOL_ITERATOR = Symbol.iterator;
  var ECMA_TYPE_ERROR = TypeError;
  var ECMA_RANGE_ERROR = RangeError;
  var ECMA_STRING_PROTO = String.prototype;
  var ECMA_STRING_INDEX_OF = UNCURRY(String.prototype.indexOf);
  var ECMA_STRING_SLICE = UNCURRY(String.prototype.slice);
  var ECMA_STRING_CHAR_CODE_AT = UNCURRY(String.prototype.charCodeAt);
  var ECMA_STRING_FROM_CHAR_CODE = String.fromCharCode;
  var ECMA_ARRAY_PUSH = UNCURRY(Array.prototype.push);
  var ECMA_FUNCTION_CALL = UNCURRY(Function.prototype.call);
  var ECMA_FUNCTION_APPLY = UNCURRY(Function.prototype.apply);
  var ECMA_MAP = Map;
  var ECMA_MAP_PROTO = Map.prototype;
  var ECMA_MAP_GET = UNCURRY(Map.prototype.get);
  var ECMA_MAP_SET = UNCURRY(Map.prototype.set);
  var ECMA_MAP_HAS = UNCURRY(Map.prototype.has);
  var ECMA_MAP_FOR_EACH = UNCURRY(Map.prototype.forEach);
  var ECMA_REFLECT_OWN_KEYS = Reflect.ownKeys;
  var ECMA_WEAK_MAP = WeakMap;
  var ECMA_WEAK_MAP_PROTO = WeakMap.prototype;
  var ECMA_WEAK_MAP_GET = UNCURRY(WeakMap.prototype.get);
  var ECMA_WEAK_MAP_SET = UNCURRY(WeakMap.prototype.set);
  var ECMA_WEAK_MAP_HAS = UNCURRY(WeakMap.prototype.has);
  var ECMA_SET = Set;
  var ECMA_SET_PROTO = Set.prototype;
  var ECMA_SET_ADD = UNCURRY(Set.prototype.add);
  var ECMA_SET_HAS = UNCURRY(Set.prototype.has);
  var ECMA_SET_DELETE = UNCURRY(Set.prototype.delete);
  var ECMA_SET_FOR_EACH = UNCURRY(Set.prototype.forEach);
  var ECMA_SET_SIZE = UNCURRY(Object.getOwnPropertyDescriptor(Set.prototype, 'size').get);
  var ECMA_MATH_TRUNC = Math.trunc;
  var ECMA_MATH_ABS = Math.abs;
  var ECMA_MATH_POW = Math.pow;
  var ECMA_NUMBER_IS_NAN = Number.isNaN;
  var ECMA_NUMBER_IS_FINITE = Number.isFinite;
  var ECMA_NUMBER_IS_INTEGER = Number.isInteger;
  var ECMA_PROMISE = Promise;
  var ECMA_REGEXP = RegExp;
  var ECMA_MATH = Math;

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
        var record = ecmaGetIterator(iterable);
        for (;;) {
          var step = ecmaIteratorStep(record);
          if (step.done) return obj;
          var item = step.value;
          try {
            if (!ecmaIsObject(item)) throw new ECMA_TYPE_ERROR('Iterator value is not an entry object');
            var k = item[0];
            var v = item[1];
            ecmaCreateDataProperty(obj, k, v);
          } catch (err) {
            ecmaIteratorClose(record.iterator, true);
            throw err;
          }
        }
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
        var resolve;
        var reject;
        var promise = new C(function (res, rej) {
          if (resolve !== undefined || reject !== undefined) throw new ECMA_TYPE_ERROR('Promise capability already set');
          resolve = res;
          reject = rej;
        });
        if (typeof resolve !== 'function' || typeof reject !== 'function')
          throw new ECMA_TYPE_ERROR('Promise resolve or reject function is not callable');
        var args = [];
        var i;
        for (i = 1; i < arguments.length; i++) ecmaCreateDataProperty(args, i - 1, arguments[i]);
        var result;
        var threw = false;
        var thrown;
        try {
          result = ECMA_FUNCTION_APPLY(callback, undefined, args);
        } catch (err) {
          threw = true;
          thrown = err;
        }
        if (threw) {
          ECMA_FUNCTION_CALL(reject, undefined, thrown);
        } else {
          ECMA_FUNCTION_CALL(resolve, undefined, result);
        }
        return promise;
      }
    }.try);
  }
