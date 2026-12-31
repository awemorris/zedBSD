/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Iterator, the iterator helpers and the Iterator.prototype that they are
 * on: Iterator.from, concat, zip and zipKeyed, the methods reduce, toArray,
 * forEach, some, every, find, map, filter, take, drop, flatMap, join and
 * includes, the
 * objects (%IteratorHelperPrototype%'s) that map, filter, take, drop and
 * flatMap return, Iterator.prototype's constructor and Symbol.toStringTag,
 * and Iterator.prototype[Symbol.dispose].  They walk an iterator by its
 * next method (read once) and close it as the language says, and keep the
 * state of a helper in a table of their own.
 *
 * Iterator and the helpers are written in the language, and compiled and
 * run in a realm at their first use only: when the global object's
 * Iterator is first read (a value made later), or when a helper of
 * Iterator.prototype, which any iterator reaches without the name, is
 * first called.  Iterator.prototype has its properties from the start: a
 * helper is a native that runs the one written in the language, so that
 * it is the same function before and after; the accessors and
 * Symbol.dispose are natives of their own, and only the constructor's
 * getter, which gives Iterator, makes the part.
 */

#include "js/builtin.h"

#include <errno.h>

/*
 * The source text of the part written in the language, compiled once for a
 * heap and run in a realm at the first use, over the built-ins the realm
 * was made with; it returns Iterator and the helpers.  Each function is an
 * object literal's method, so that, like a native built-in, it is no
 * constructor and has no prototype property, and it shows as native code.
 */
static const char iterator_helpers_source[] =
	"(function (S) {\n"
	"  'use strict';\n"
	"  /* S: the built-ins as the realm was made with them (JS_PRIMORDIAL_*), which a script may have replaced since. */\n"
	"  var call = S[26];\n"
	"  var wmGet = S[3];\n"
	"  var wmSet = S[4];\n"
	"  var ObjectCreate = S[5];\n"
	"  var defineProperty = S[6];\n"
	"  var getPrototypeOf = S[7];\n"
	"  var setPrototypeOf = S[9];\n"
	"  var ObjectPrototype = S[10];\n"
	"  var IteratorPrototype = S[20];\n"
	"  var DONE = {};\n"
	"  var HS = new S[2]();\n"
	"  var WS = new S[2]();\n"
	"  var SYM_ITERATOR = S[21];\n"
	"  var SYM_TAG = S[22];\n"
	"  var TE = S[15];\n"
	"  var RE = S[16];\n"
	"  var StringCtor = S[19];\n"
	"  var getOwnPropertyDescriptor = S[8];\n"
	"  var ownKeys = S[35];\n"
	"\n"
	"  /* Every descriptor and every list of the part's own has no prototype, so that what a script puts on Object.prototype and Array.prototype changes nothing. */\n"
	"  function def(o, name, f) { defineProperty(o, name, { __proto__: null, value: f, writable: true, configurable: true, enumerable: false }); }\n"
	"  function isObject(v) { return (typeof v === 'object' && v !== null) || typeof v === 'function'; }\n"
	"  function iterResult(value, done) { return { value: value, done: done }; }\n"
	"\n"
	"  /* GetMethod(O, name): undefined for undefined and null, a TypeError for a value that is not callable. */\n"
	"  function getMethod(o, key) {\n"
	"    var f = o[key];\n"
	"    if (f === undefined || f === null) return undefined;\n"
	"    if (typeof f !== 'function') throw new TE('property is not a function');\n"
	"    return f;\n"
	"  }\n"
	"  /* IteratorClose with a normal (or return) completion: what the return method does goes on. */\n"
	"  function closeNormal(iterator) {\n"
	"    var f = getMethod(iterator, 'return');\n"
	"    if (f === undefined) return;\n"
	"    var r = call(f, iterator);\n"
	"    if (!isObject(r)) throw new TE('iterator.return() did not return an object');\n"
	"  }\n"
	"  /* IteratorClose with a throw completion: nothing the return method does shows. */\n"
	"  function closeQuiet(iterator) {\n"
	"    try {\n"
	"      var f = getMethod(iterator, 'return');\n"
	"      if (f !== undefined) call(f, iterator);\n"
	"    } catch (e) {}\n"
	"  }\n"
	"  function direct(o) { return { iterator: o, next: o.next }; }\n"
	"  /* IteratorStepValue: DONE when the iterator is exhausted; an error of next or of the result is not closed over. */\n"
	"  function stepValue(rec) {\n"
	"    var r = call(rec.next, rec.iterator);\n"
	"    if (!isObject(r)) throw new TE('iterator result is not an object');\n"
	"    if (r.done) return DONE;\n"
	"    return r.value;\n"
	"  }\n"
	"  function flattenable(o, allowStrings) {\n"
	"    if (!isObject(o) && !(allowStrings && typeof o === 'string')) throw new TE('value is not an object');\n"
	"    var method = getMethod(o, SYM_ITERATOR), it;\n"
	"    if (method === undefined) it = o; else it = call(method, o);\n"
	"    if (!isObject(it)) throw new TE('iterator is not an object');\n"
	"    return direct(it);\n"
	"  }\n"
	"  function requireObject(o, what) { if (!isObject(o)) throw new TE(what + ' called on a non-object'); }\n"
	"  function requireCallable(o, f) {\n"
	"    if (typeof f !== 'function') { closeQuiet(o); throw new TE(StringCtor(typeof f) + ' is not a function'); }\n"
	"  }\n"
	"\n"
	"  /* The helper objects: their state is suspended-start (0), suspended-yield (1), running (2) or completed (3). */\n"
	"  var HelperPrototype = ObjectCreate(IteratorPrototype);\n"
	"  function makeHelper(rec, step, abrupt) {\n"
	"    var h = ObjectCreate(HelperPrototype);\n"
	"    call(wmSet, HS, h, { rec: rec, step: step, abrupt: abrupt, state: 0 });\n"
	"    return h;\n"
	"  }\n"
	"  function helperState(h, what) {\n"
	"    var s = call(wmGet, HS, h);\n"
	"    if (s === undefined) throw new TE(what + ' called on an object that is not an Iterator Helper');\n"
	"    return s;\n"
	"  }\n"
	"  var helperNext = { next() {\n"
	"    var s = helperState(this, 'next'), v;\n"
	"    if (s.state === 2) throw new TE('Generator is already running');\n"
	"    if (s.state === 3) return iterResult(undefined, true);\n"
	"    s.state = 2;\n"
	"    try { v = s.step(); } catch (e) { s.state = 3; throw e; }\n"
	"    if (v === DONE) { s.state = 3; return iterResult(undefined, true); }\n"
	"    s.state = 1;\n"
	"    return iterResult(v, false);\n"
	"  } }.next;\n"
	"  var helperReturn = { return() {\n"
	"    var s = helperState(this, 'return');\n"
	"    if (s.state === 2) throw new TE('Generator is already running');\n"
	"    if (s.state === 3) return iterResult(undefined, true);\n"
	"    if (s.state === 0) {\n"
	"      s.state = 3;\n"
	"      if (s.rec !== null) closeNormal(s.rec.iterator); else s.abrupt();\n"
	"      return iterResult(undefined, true);\n"
	"    }\n"
	"    s.state = 2;\n"
	"    try { s.abrupt(); } catch (e) { s.state = 3; throw e; }\n"
	"    s.state = 3;\n"
	"    return iterResult(undefined, true);\n"
	"  } }.return;\n"
	"  /* Their methods are natives that run these (S[29], S[30]), so that a call stack shows them as V8 shows its built-ins. */\n"
	"  def(HelperPrototype, 'next', S[29]);\n"
	"  def(HelperPrototype, 'return', S[30]);\n"
	"  defineProperty(HelperPrototype, SYM_TAG, { __proto__: null, value: 'Iterator Helper', configurable: true });\n"
	"\n"
	"  /* The Iterator constructor. */\n"
	"  function Iterator() {\n"
	"    if (new.target === undefined || new.target === Iterator) throw new TE('Abstract class Iterator not directly constructable');\n"
	"    /* A new.target whose prototype is no object gets Iterator.prototype, which an ordinary construct took to be Object.prototype. */\n"
	"    if (getPrototypeOf(this) === ObjectPrototype && !isObject(new.target.prototype)) setPrototypeOf(this, IteratorPrototype);\n"
	"  }\n"
	"  defineProperty(Iterator, 'prototype', { __proto__: null, value: IteratorPrototype, writable: false, enumerable: false, configurable: false });\n"
	"\n"
	"  /* Iterator.from and the wrapper it makes of an iterator that does not inherit from Iterator.prototype. */\n"
	"  var WrapPrototype = ObjectCreate(IteratorPrototype);\n"
	"  def(WrapPrototype, 'next', { next() {\n"
	"    var rec = call(wmGet, WS, this);\n"
	"    if (rec === undefined) throw new TE('next called on an object that is not a wrapped iterator');\n"
	"    return call(rec.next, rec.iterator);\n"
	"  } }.next);\n"
	"  def(WrapPrototype, 'return', { return() {\n"
	"    var rec = call(wmGet, WS, this);\n"
	"    if (rec === undefined) throw new TE('return called on an object that is not a wrapped iterator');\n"
	"    var f = getMethod(rec.iterator, 'return');\n"
	"    if (f === undefined) return iterResult(undefined, true);\n"
	"    return call(f, rec.iterator);\n"
	"  } }.return);\n"
	"  def(Iterator, 'from', { from(o) {\n"
	"    var rec = flattenable(o, true);\n"
	"    var it = rec.iterator;\n"
	"    var has = false;\n"
	"    if (isObject(it)) {\n"
	"      var p = getPrototypeOf(it);\n"
	"      for (; p !== null; p = getPrototypeOf(p)) if (p === IteratorPrototype) { has = true; break; }\n"
	"    }\n"
	"    if (has) return it;\n"
	"    var w = ObjectCreate(WrapPrototype);\n"
	"    call(wmSet, WS, w, rec);\n"
	"    return w;\n"
	"  } }.from);\n"
	"\n"
	"  /* Iterator.concat. */\n"
	"  def(Iterator, 'concat', { concat() {\n"
	"    var items = setPrototypeOf([], null), i, method;\n"
	"    for (i = 0; i < arguments.length; i++) {\n"
	"      var item = arguments[i];\n"
	"      if (!isObject(item)) throw new TE('Iterator.concat requires iterable objects');\n"
	"      method = getMethod(item, SYM_ITERATOR);\n"
	"      if (method === undefined) throw new TE('Iterator.concat requires iterable objects');\n"
	"      items[items.length] = { iterable: item, method: method };\n"
	"    }\n"
	"    var index = 0, inner = null;\n"
	"    return makeHelper(null, function () {\n"
	"      for (;;) {\n"
	"        if (inner === null) {\n"
	"          if (index >= items.length) return DONE;\n"
	"          var entry = items[index++];\n"
	"          var it = call(entry.method, entry.iterable);\n"
	"          if (!isObject(it)) throw new TE('iterator is not an object');\n"
	"          inner = direct(it);\n"
	"        }\n"
	"        var v = stepValue(inner);\n"
	"        if (v !== DONE) return v;\n"
	"        inner = null;\n"
	"      }\n"
	"    }, function () { if (inner !== null) closeNormal(inner.iterator); });\n"
	"  } }.concat);\n"
	"\n"
	"  /* Iterator.zip and zipKeyed.  Each input is a record in a list of the part's own, null once it is exhausted or closed. */\n"
	"  function stepDone(rec) {\n"
	"    var r = call(rec.next, rec.iterator);\n"
	"    if (!isObject(r)) throw new TE('iterator result is not an object');\n"
	"    return !!r.done;\n"
	"  }\n"
	"  /* IteratorCloseAll: the open iterators closed from the last to the first; the first error is the one thrown. */\n"
	"  function closeAll(list, failed, error) {\n"
	"    for (var i = list.length - 1; i >= 0; i--) {\n"
	"      var rec = list[i];\n"
	"      if (rec === null) continue;\n"
	"      list[i] = null;\n"
	"      if (failed) closeQuiet(rec.iterator);\n"
	"      else try { closeNormal(rec.iterator); } catch (e) { failed = true; error = e; }\n"
	"    }\n"
	"    if (failed) throw error;\n"
	"  }\n"
	"  /* An error while the inputs are opened: those opened are closed, then the input's iterator. */\n"
	"  function abandon(iters, input, error) {\n"
	"    for (var i = iters.length - 1; i >= 0; i--) closeQuiet(iters[i].iterator);\n"
	"    if (input !== null) closeQuiet(input.iterator);\n"
	"    throw error;\n"
	"  }\n"
	"  function createData(o, key, value) { defineProperty(o, key, { __proto__: null, value: value, writable: true, enumerable: true, configurable: true }); }\n"
	"  function zipOptions(options) {\n"
	"    var mode = 'shortest', padding;\n"
	"    if (options !== undefined) {\n"
	"      if (!isObject(options)) throw new TE('options called on non-object');\n"
	"      mode = options.mode;\n"
	"      if (mode === undefined) mode = 'shortest';\n"
	"      if (mode !== 'shortest' && mode !== 'longest' && mode !== 'strict') throw new TE('Iterator.zip mode must be \\'shortest\\', \\'longest\\', or \\'strict\\'');\n"
	"      if (mode === 'longest') {\n"
	"        padding = options.padding;\n"
	"        if (padding !== undefined && !isObject(padding)) throw new TE('padding called on non-object');\n"
	"      }\n"
	"    }\n"
	"    return { __proto__: null, mode: mode, padding: padding };\n"
	"  }\n"
	"  function iteratorOf(o) {\n"
	"    var method = getMethod(o, SYM_ITERATOR);\n"
	"    if (method === undefined) throw new TE('object is not iterable');\n"
	"    var it = call(method, o);\n"
	"    if (!isObject(it)) throw new TE('iterator is not an object');\n"
	"    return direct(it);\n"
	"  }\n"
	"  /* IteratorZip: a helper that steps every open input once for each of its values. */\n"
	"  function zipped(iters, mode, padding, make) {\n"
	"    var count = iters.length, open = count;\n"
	"    return makeHelper(null, function () {\n"
	"      if (count === 0) return DONE;\n"
	"      var results = setPrototypeOf([], null), i, k, rec, v, done;\n"
	"      for (i = 0; i < count; i++) {\n"
	"        rec = iters[i];\n"
	"        if (rec === null) {\n"
	"          v = padding[i];\n"
	"        } else {\n"
	"          try { v = stepValue(rec); } catch (e) { iters[i] = null; closeAll(iters, true, e); }\n"
	"          if (v === DONE) {\n"
	"            iters[i] = null;\n"
	"            open--;\n"
	"            if (mode === 'shortest') { closeAll(iters, false); return DONE; }\n"
	"            if (mode === 'strict') {\n"
	"              if (i !== 0) closeAll(iters, true, new TE('Iterators passed to Iterator.zip in \\'strict\\' mode must have the same length'));\n"
	"              for (k = 1; k < count; k++) {\n"
	"                try { done = stepDone(iters[k]); } catch (e) { iters[k] = null; closeAll(iters, true, e); }\n"
	"                if (done) iters[k] = null;\n"
	"                else closeAll(iters, true, new TE('Iterators passed to Iterator.zip in \\'strict\\' mode must have the same length'));\n"
	"              }\n"
	"              return DONE;\n"
	"            }\n"
	"            if (open === 0) return DONE;\n"
	"            v = padding[i];\n"
	"          }\n"
	"        }\n"
	"        results[i] = v;\n"
	"      }\n"
	"      return make(results);\n"
	"    }, function () { closeAll(iters, false); });\n"
	"  }\n"
	"  function makeRow(values) {\n"
	"    var row = [];\n"
	"    for (var i = 0; i < values.length; i++) createData(row, i, values[i]);\n"
	"    return row;\n"
	"  }\n"
	"  def(Iterator, 'zip', { zip(iterables, options = undefined) {\n"
	"    if (!isObject(iterables)) throw new TE('Iterator.zip called on non-object');\n"
	"    var opt = zipOptions(options);\n"
	"    var iters = setPrototypeOf([], null), padding = setPrototypeOf([], null), v, i;\n"
	"    var input = iteratorOf(iterables);\n"
	"    for (;;) {\n"
	"      try { v = stepValue(input); } catch (e) { abandon(iters, null, e); }\n"
	"      if (v === DONE) break;\n"
	"      try { iters[iters.length] = flattenable(v, false); } catch (e) { abandon(iters, input, e); }\n"
	"    }\n"
	"    if (opt.mode === 'longest') {\n"
	"      var pads = null, more = false;\n"
	"      if (opt.padding !== undefined) {\n"
	"        try { pads = iteratorOf(opt.padding); more = true; } catch (e) { abandon(iters, null, e); }\n"
	"      }\n"
	"      for (i = 0; i < iters.length; i++) {\n"
	"        v = undefined;\n"
	"        if (more) {\n"
	"          try { v = stepValue(pads); } catch (e) { abandon(iters, null, e); }\n"
	"          if (v === DONE) { more = false; v = undefined; }\n"
	"        }\n"
	"        padding[i] = v;\n"
	"      }\n"
	"      if (more) try { closeNormal(pads.iterator); } catch (e) { abandon(iters, null, e); }\n"
	"    }\n"
	"    return zipped(iters, opt.mode, padding, makeRow);\n"
	"  } }.zip);\n"
	"  def(Iterator, 'zipKeyed', { zipKeyed(iterables, options = undefined) {\n"
	"    if (!isObject(iterables)) throw new TE('Iterator.zipKeyed called on non-object');\n"
	"    var opt = zipOptions(options);\n"
	"    var iters = setPrototypeOf([], null), keys = setPrototypeOf([], null), padding = setPrototypeOf([], null), i;\n"
	"    var all = call(ownKeys, undefined, iterables);\n"
	"    for (i = 0; i < all.length; i++) {\n"
	"      try {\n"
	"        var key = all[i];\n"
	"        var descriptor = call(getOwnPropertyDescriptor, undefined, iterables, key);\n"
	"        if (descriptor === undefined || !descriptor.enumerable) continue;\n"
	"        var v = iterables[key];\n"
	"        if (v === undefined) continue;\n"
	"        iters[iters.length] = flattenable(v, false);\n"
	"        keys[keys.length] = key;\n"
	"      } catch (e) { abandon(iters, null, e); }\n"
	"    }\n"
	"    if (opt.mode === 'longest') {\n"
	"      for (i = 0; i < keys.length; i++) {\n"
	"        if (opt.padding === undefined) padding[i] = undefined;\n"
	"        else try { padding[i] = opt.padding[keys[i]]; } catch (e) { abandon(iters, null, e); }\n"
	"      }\n"
	"    }\n"
	"    return zipped(iters, opt.mode, padding, function (values) {\n"
	"      var row = ObjectCreate(null);\n"
	"      for (var j = 0; j < values.length; j++) createData(row, keys[j], values[j]);\n"
	"      return row;\n"
	"    });\n"
	"  } }.zipKeyed);\n"
	"\n"
	"  var map = { map(mapper) {\n"
	"    requireObject(this, 'Iterator.prototype.map');\n"
	"    var o = this;\n"
	"    requireCallable(o, mapper);\n"
	"    var rec = direct(o), counter = 0;\n"
	"    return makeHelper(rec, function () {\n"
	"      var v = stepValue(rec);\n"
	"      if (v === DONE) return DONE;\n"
	"      var m;\n"
	"      try { m = call(mapper, undefined, v, counter); } catch (e) { closeQuiet(o); throw e; }\n"
	"      counter++;\n"
	"      return m;\n"
	"    }, function () { closeNormal(o); });\n"
	"  } }.map;\n"
	"  var filter = { filter(predicate) {\n"
	"    requireObject(this, 'Iterator.prototype.filter');\n"
	"    var o = this;\n"
	"    requireCallable(o, predicate);\n"
	"    var rec = direct(o), counter = 0;\n"
	"    return makeHelper(rec, function () {\n"
	"      for (;;) {\n"
	"        var v = stepValue(rec);\n"
	"        if (v === DONE) return DONE;\n"
	"        var keep;\n"
	"        try { keep = call(predicate, undefined, v, counter); } catch (e) { closeQuiet(o); throw e; }\n"
	"        counter++;\n"
	"        if (keep) return v;\n"
	"      }\n"
	"    }, function () { closeNormal(o); });\n"
	"  } }.filter;\n"
	"  function limitOf(o, limit) {\n"
	"    var n;\n"
	"    try { n = +limit; } catch (e) { closeQuiet(o); throw e; }\n"
	"    if (n !== n) { closeQuiet(o); throw new RE('limit must be a number that is not NaN'); }\n"
	"    if (n !== Infinity && n !== -Infinity) n = n - n % 1;\n"
	"    if (n < 0 || (n > 9007199254740991 && n !== Infinity)) { closeQuiet(o); throw new RE('limit is out of range'); }\n"
	"    return n;\n"
	"  }\n"
	"  var take = { take(limit) {\n"
	"    requireObject(this, 'Iterator.prototype.take');\n"
	"    var o = this;\n"
	"    var remaining = limitOf(o, limit);\n"
	"    var rec = direct(o);\n"
	"    return makeHelper(rec, function () {\n"
	"      if (remaining === 0) { closeNormal(o); return DONE; }\n"
	"      if (remaining !== Infinity) remaining--;\n"
	"      return stepValue(rec);\n"
	"    }, function () { closeNormal(o); });\n"
	"  } }.take;\n"
	"  var drop = { drop(limit) {\n"
	"    requireObject(this, 'Iterator.prototype.drop');\n"
	"    var o = this;\n"
	"    var remaining = limitOf(o, limit);\n"
	"    var rec = direct(o);\n"
	"    return makeHelper(rec, function () {\n"
	"      while (remaining > 0) {\n"
	"        if (remaining !== Infinity) remaining--;\n"
	"        if (stepValue(rec) === DONE) return DONE;\n"
	"      }\n"
	"      return stepValue(rec);\n"
	"    }, function () { closeNormal(o); });\n"
	"  } }.drop;\n"
	"  var flatMap = { flatMap(mapper) {\n"
	"    requireObject(this, 'Iterator.prototype.flatMap');\n"
	"    var o = this;\n"
	"    requireCallable(o, mapper);\n"
	"    var rec = direct(o), counter = 0, inner = null;\n"
	"    return makeHelper(rec, function () {\n"
	"      for (;;) {\n"
	"        if (inner !== null) {\n"
	"          var iv;\n"
	"          try { iv = stepValue(inner); } catch (e) { closeQuiet(o); throw e; }\n"
	"          if (iv !== DONE) return iv;\n"
	"          inner = null;\n"
	"          counter++;\n"
	"        }\n"
	"        var v = stepValue(rec);\n"
	"        if (v === DONE) return DONE;\n"
	"        try { inner = flattenable(call(mapper, undefined, v, counter), false); } catch (e) { closeQuiet(o); throw e; }\n"
	"      }\n"
	"    }, function () {\n"
	"      try { closeNormal(inner.iterator); } catch (e) { closeQuiet(o); throw e; }\n"
	"      closeNormal(o);\n"
	"    });\n"
	"  } }.flatMap;\n"
	"  var reduce = { reduce(reducer) {\n"
	"    requireObject(this, 'Iterator.prototype.reduce');\n"
	"    var o = this;\n"
	"    requireCallable(o, reducer);\n"
	"    var rec = direct(o), acc, counter, v;\n"
	"    if (arguments.length < 2) {\n"
	"      acc = stepValue(rec);\n"
	"      if (acc === DONE) throw new TE('Reduce of empty iterator with no initial value');\n"
	"      counter = 1;\n"
	"    } else {\n"
	"      acc = arguments[1];\n"
	"      counter = 0;\n"
	"    }\n"
	"    for (;;) {\n"
	"      v = stepValue(rec);\n"
	"      if (v === DONE) return acc;\n"
	"      try { acc = call(reducer, undefined, acc, v, counter); } catch (e) { closeQuiet(o); throw e; }\n"
	"      counter++;\n"
	"    }\n"
	"  } }.reduce;\n"
	"  var toArray = { toArray() {\n"
	"    requireObject(this, 'Iterator.prototype.toArray');\n"
	"    var rec = direct(this), items = [], v, n = 0;\n"
	"    /* CreateDataProperty: an element is defined, past any setter of Array.prototype. */\n"
	"    var element = { __proto__: null, value: undefined, writable: true, enumerable: true, configurable: true };\n"
	"    for (;;) {\n"
	"      v = stepValue(rec);\n"
	"      if (v === DONE) return items;\n"
	"      element.value = v;\n"
	"      defineProperty(items, n++, element);\n"
	"    }\n"
	"  } }.toArray;\n"
	"  var forEach = { forEach(fn) {\n"
	"    requireObject(this, 'Iterator.prototype.forEach');\n"
	"    var o = this;\n"
	"    requireCallable(o, fn);\n"
	"    var rec = direct(o), counter = 0, v;\n"
	"    for (;;) {\n"
	"      v = stepValue(rec);\n"
	"      if (v === DONE) return undefined;\n"
	"      try { call(fn, undefined, v, counter); } catch (e) { closeQuiet(o); throw e; }\n"
	"      counter++;\n"
	"    }\n"
	"  } }.forEach;\n"
	"  var some = { some(predicate) {\n"
	"    requireObject(this, 'Iterator.prototype.some');\n"
	"    var o = this;\n"
	"    requireCallable(o, predicate);\n"
	"    var rec = direct(o), counter = 0, v, r;\n"
	"    for (;;) {\n"
	"      v = stepValue(rec);\n"
	"      if (v === DONE) return false;\n"
	"      try { r = call(predicate, undefined, v, counter); } catch (e) { closeQuiet(o); throw e; }\n"
	"      if (r) { closeNormal(o); return true; }\n"
	"      counter++;\n"
	"    }\n"
	"  } }.some;\n"
	"  var every = { every(predicate) {\n"
	"    requireObject(this, 'Iterator.prototype.every');\n"
	"    var o = this;\n"
	"    requireCallable(o, predicate);\n"
	"    var rec = direct(o), counter = 0, v, r;\n"
	"    for (;;) {\n"
	"      v = stepValue(rec);\n"
	"      if (v === DONE) return true;\n"
	"      try { r = call(predicate, undefined, v, counter); } catch (e) { closeQuiet(o); throw e; }\n"
	"      if (!r) { closeNormal(o); return false; }\n"
	"      counter++;\n"
	"    }\n"
	"  } }.every;\n"
	"  var find = { find(predicate) {\n"
	"    requireObject(this, 'Iterator.prototype.find');\n"
	"    var o = this;\n"
	"    requireCallable(o, predicate);\n"
	"    var rec = direct(o), counter = 0, v, r;\n"
	"    for (;;) {\n"
	"      v = stepValue(rec);\n"
	"      if (v === DONE) return undefined;\n"
	"      try { r = call(predicate, undefined, v, counter); } catch (e) { closeQuiet(o); throw e; }\n"
	"      if (r) { closeNormal(o); return v; }\n"
	"      counter++;\n"
	"    }\n"
	"  } }.find;\n"
	"  var join = { join(separator) {\n"
	"    requireObject(this, 'Iterator.prototype.join');\n"
	"    var o = this, sep = ',';\n"
	"    if (separator !== undefined) try { sep = `${separator}`; } catch (e) { closeQuiet(o); throw e; }\n"
	"    var rec = direct(o), result = '', first = true, v, piece;\n"
	"    for (;;) {\n"
	"      v = stepValue(rec);\n"
	"      if (v === DONE) return result;\n"
	"      if (!first) result += sep;\n"
	"      first = false;\n"
	"      if (v !== undefined && v !== null) {\n"
	"        try { piece = `${v}`; } catch (e) { closeQuiet(o); throw e; }\n"
	"        result += piece;\n"
	"      }\n"
	"    }\n"
	"  } }.join;\n"
	"  var includes = { includes(searchElement, skippedElements = undefined) {\n"
	"    requireObject(this, 'Iterator.prototype.includes');\n"
	"    var o = this, toSkip = 0;\n"
	"    if (skippedElements !== undefined) {\n"
	"      toSkip = skippedElements;\n"
	"      if (typeof toSkip !== 'number' || (toSkip !== Infinity && toSkip !== -Infinity && toSkip % 1 !== 0)) {\n"
	"        closeQuiet(o);\n"
	"        throw new TE('skippedElements argument must be undefined or an integer');\n"
	"      }\n"
	"      if (toSkip < 0) { closeQuiet(o); throw new RE(StringCtor(toSkip) + ' must be positive'); }\n"
	"    }\n"
	"    var rec = direct(o), skipped = 0, v;\n"
	"    for (;;) {\n"
	"      v = stepValue(rec);\n"
	"      if (v === DONE) return false;\n"
	"      if (skipped < toSkip) skipped++;\n"
	"      else if (v === searchElement || (v !== v && searchElement !== searchElement)) { closeNormal(o); return true; }\n"
	"    }\n"
	"  } }.includes;\n"
	"  /* Iterator, then Iterator.prototype's helpers and the helper objects' next and return, in the order of ITERATOR_PART_*, which their natives call. */\n"
	"  return [Iterator, reduce, toArray, forEach, some, every, find, map, filter, take, drop, flatMap, join, includes, helperNext, helperReturn];\n"
	"})\n";

/* What the part's function returns, in this order: Iterator, the helpers of Iterator.prototype, then the helper objects' next and return. */
enum iterator_part {
	ITERATOR_PART_ITERATOR,
	ITERATOR_PART_REDUCE,
	ITERATOR_PART_TO_ARRAY,
	ITERATOR_PART_FOR_EACH,
	ITERATOR_PART_SOME,
	ITERATOR_PART_EVERY,
	ITERATOR_PART_FIND,
	ITERATOR_PART_MAP,
	ITERATOR_PART_FILTER,
	ITERATOR_PART_TAKE,
	ITERATOR_PART_DROP,
	ITERATOR_PART_FLAT_MAP,
	ITERATOR_PART_JOIN,
	ITERATOR_PART_INCLUDES,
	ITERATOR_PART_HELPER_NEXT,
	ITERATOR_PART_HELPER_RETURN,
	ITERATOR_PARTS
};

/* A helper of Iterator.prototype: its name and length, and which value of the part it runs. */
struct iterator_helper {
	const char *name;
	unsigned length;
	uint32_t part;
};

static int iterator_part(struct vm_realm *realm, struct vm_object **part);
static int iterator_helper_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int iterator_constructor_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int iterator_constructor_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int iterator_tag_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int iterator_tag_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int iterator_set_on_receiver(struct vm_realm *realm, vm_value this_value, vm_value key, vm_value value);
static int iterator_dispose(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Iterator.prototype's helpers, in the order they are its properties. */
static const struct iterator_helper iterator_helpers[] = {
	{ "reduce", 1, ITERATOR_PART_REDUCE },
	{ "toArray", 0, ITERATOR_PART_TO_ARRAY },
	{ "forEach", 1, ITERATOR_PART_FOR_EACH },
	{ "some", 1, ITERATOR_PART_SOME },
	{ "every", 1, ITERATOR_PART_EVERY },
	{ "find", 1, ITERATOR_PART_FIND },
	{ "map", 1, ITERATOR_PART_MAP },
	{ "filter", 1, ITERATOR_PART_FILTER },
	{ "take", 1, ITERATOR_PART_TAKE },
	{ "drop", 1, ITERATOR_PART_DROP },
	{ "flatMap", 1, ITERATOR_PART_FLAT_MAP },
	{ "join", 1, ITERATOR_PART_JOIN },
	{ "includes", 1, ITERATOR_PART_INCLUDES }
};

/*
 * Installs Iterator.prototype's constructor and Symbol.toStringTag (accessors
 * whose setters write on the receiver), its helpers and Symbol.dispose, and
 * the global object's Iterator, made at its first read.  Nothing written in
 * the language runs yet.
 */
int
js_builtin_install_iterator_helpers(
	struct vm_realm *realm)
{
	vm_value getter;
	struct vm_function *setter;
	struct vm_function *function;
	struct vm_accessor *accessor;
	vm_value prototype;
	unsigned index;
	struct vm_function *made;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &getter);
	vm_pin_local(realm->heap, &prototype);

	/* Iterator.prototype's constructor, whose getter gives Iterator. */
	prototype = vm_value_cell(realm->intrinsics[VM_INTRINSIC_ITERATOR_PROTOTYPE]);
	error = js_builtin_accessor(realm, vm_object_of(prototype), "constructor", iterator_constructor_get, iterator_constructor_set);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Its Symbol.toStringTag, "Iterator". */
	error = js_builtin_function(realm, "get [Symbol.toStringTag]", 0, iterator_tag_get, NULL, &made);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	getter = vm_value_cell(made);
	error = js_builtin_function(realm, "set [Symbol.toStringTag]", 1, iterator_tag_set, NULL, &setter);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	accessor = vm_accessor_create(realm->heap, getter, vm_value_cell(setter));
	if (accessor == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = js_builtin_symbol_value(realm, vm_object_of(prototype), VM_SYMBOL_TO_STRING_TAG, vm_value_cell(accessor), VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/*
	 * The helpers, each a native that runs its part written in the language
	 * (its number in data).  A call stack shows its frame, as V8 shows its
	 * built-in's ("Iterator.toArray"), and not the part's.
	 */
	for (index = 0; index < sizeof(iterator_helpers) / sizeof(iterator_helpers[0]); index++) {
		error = js_builtin_function(realm, iterator_helpers[index].name, iterator_helpers[index].length, iterator_helper_call, NULL, &function);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		function->data = vm_value_int32((int32_t)iterator_helpers[index].part);
		error = js_builtin_value(realm, vm_object_of(prototype), iterator_helpers[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Symbol.dispose, which calls the iterator's return method. */
	error = js_builtin_function(realm, "[Symbol.dispose]", 0, iterator_dispose, NULL, &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = js_builtin_symbol_value(realm, vm_object_of(prototype), VM_SYMBOL_DISPOSE, vm_value_cell(function), JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The global object's Iterator, made at its first read. */
	error = js_builtin_value(realm, realm->global, "Iterator", vm_value_lazy(JS_BUILTIN_LAZY_ITERATOR), JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: Iterator.prototype has its properties and Iterator its name. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes the natives that %IteratorHelperPrototype%'s next and return are
 * (the part puts them there when it runs), each running the part's own, as
 * Iterator.prototype's helpers do, so that a call stack shows their frames
 * ("Iterator.next").  Made with the realm, before any script runs.
 */
int
js_builtin_iterator_helper_natives(
	struct vm_realm *realm,
	vm_value *next,
	vm_value *return_value)
{
	struct vm_function *function;
	int error;

	/* next, which runs the part's helperNext. */
	error = js_builtin_function(realm, "next", 0, iterator_helper_call, NULL, &function);
	if (error != 0)
		return error;
	function->data = vm_value_int32((int32_t)ITERATOR_PART_HELPER_NEXT);
	*next = vm_value_cell(function);

	/* return, which runs the part's helperReturn. */
	error = js_builtin_function(realm, "return", 0, iterator_helper_call, NULL, &function);
	if (error != 0)
		return error;
	function->data = vm_value_int32((int32_t)ITERATOR_PART_HELPER_RETURN);
	*return_value = vm_value_cell(function);

	/* Succeeded: the two natives. */
	return 0;
}

/* Makes the value of the global object's Iterator (the realm's maker, JS_BUILTIN_LAZY_ITERATOR). */
int
js_builtin_iterator_make(
	struct vm_realm *realm,
	vm_value *value)
{
	struct vm_object *part;
	int error;

	/* Iterator, of the part made at the first use. */
	error = iterator_part(realm, &part);
	if (error != 0)
		return error;
	error = js_builtin_part_value(part, ITERATOR_PART_ITERATOR, value);
	if (error != 0)
		return error;

	/* Succeeded: Iterator. */
	return 0;
}

/* Gives the values of the part written in the language, compiled and run the first time in the realm. */
static int
iterator_part(
	struct vm_realm *realm,
	struct vm_object **part)
{
	int error;

	/* The part's values, kept as an intrinsic. */
	error = js_builtin_part(realm, VM_INTRINSIC_ITERATOR_PART, iterator_helpers_source, sizeof(iterator_helpers_source) - 1U, part);
	if (error != 0)
		return error;

	/* Succeeded: the part's values. */
	return 0;
}

/* A helper of Iterator.prototype: runs the one written in the language with the call's receiver and arguments. */
static int
iterator_helper_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *callee;
	struct vm_object *part;
	vm_value helper;
	uint32_t which;
	int error;

	/* Which helper this is, read before anything can call another function. */
	callee = js_builtin_callee(realm);
	which = (uint32_t)vm_value_as_int32(callee->data);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The helper written in the language, of the part made at the first use. */
	error = iterator_part(realm, &part);
	if (error != 0)
		return error;
	error = js_builtin_part_value(part, which, &helper);
	if (error != 0)
		return error;

	/* It runs as this call. */
	error = vm_call(realm, helper, this_value, args, count, result);
	if (error != 0)
		return error;

	/* Succeeded: what the helper returned. */
	return 0;
}

/* Iterator.prototype.constructor's getter: Iterator (of this realm, whatever the global object's name holds). */
static int
iterator_constructor_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Iterator, made with its part at the first use. */
	error = js_builtin_iterator_make(realm, result);
	if (error != 0)
		return error;

	/* Succeeded: Iterator. */
	return 0;
}

/* Iterator.prototype.constructor's setter: writes the receiver's own constructor. */
static int
iterator_constructor_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value key;
	int error;

	/* The receiver's constructor. */
	*result = VM_VALUE_UNDEFINED;
	key = vm_common_key_get(realm->heap, VM_COMMON_KEY_CONSTRUCTOR);
	error = iterator_set_on_receiver(realm, this_value, key, js_argument(args, count, 0));
	if (error != 0)
		return error;

	/* Succeeded: the receiver holds the value. */
	return 0;
}

/* Iterator.prototype[Symbol.toStringTag]'s getter: "Iterator". */
static int
iterator_tag_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The tag, whatever the receiver. */
	error = js_builtin_string(realm, "Iterator", result);
	if (error != 0)
		return error;

	/* Succeeded: the tag. */
	return 0;
}

/* Iterator.prototype[Symbol.toStringTag]'s setter: writes the receiver's own tag. */
static int
iterator_tag_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* The receiver's Symbol.toStringTag. */
	*result = VM_VALUE_UNDEFINED;
	error = iterator_set_on_receiver(realm, this_value, vm_symbol_key(realm, VM_SYMBOL_TO_STRING_TAG), js_argument(args, count, 0));
	if (error != 0)
		return error;

	/* Succeeded: the receiver holds the value. */
	return 0;
}

/*
 * Writes a value of Iterator.prototype's accessor on the receiver
 * (SetterThatIgnoresPrototypeProperties): a TypeError for a receiver that
 * is no object or is Iterator.prototype itself; a new own data property
 * when the receiver has none of the key, an assignment when it has one.
 */
static int
iterator_set_on_receiver(
	struct vm_realm *realm,
	vm_value this_value,
	vm_value key,
	vm_value value)
{
	struct vm_object *home;
	uint32_t attributes;
	int is_object;
	int found;
	size_t mark;
	int error;

	/* Only an object other than Iterator.prototype itself takes the value. */
	is_object = vm_value_is_object(this_value);
	if (!is_object) {
		error = vm_throw_type_error(realm, "setter called on a non-object");
		return error;
	}
	home = realm->intrinsics[VM_INTRINSIC_ITERATOR_PROTOTYPE];
	if (vm_same_object(this_value, vm_value_cell(home))) {
		error = vm_throw_type_error(realm, "Cannot assign to this property of Iterator.prototype");
		return error;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &key);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_argument(realm->heap, &value);

	/* Whether the receiver has the key of its own (a Proxy's trap tells). */
	error = vm_get_own_attributes(realm, vm_object_of(this_value), key, &attributes, &found);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* A receiver without it gets a data property of its own. */
	if (!found) {
		error = vm_define_data(realm, this_value, key, value);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);

		/* Succeeded: the receiver has the property. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* One with it is assigned to, as a strict assignment is. */
	error = vm_set(realm, this_value, key, value, 1);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the receiver's property holds the value. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Iterator.prototype[Symbol.dispose]: calls the receiver's return method, when it has one. */
static int
iterator_dispose(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value method;
	vm_value ignored;
	vm_value key;
	int is_object;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver must be an object. */
	*result = VM_VALUE_UNDEFINED;
	is_object = vm_value_is_object(this_value);
	if (!is_object) {
		error = vm_throw_type_error(realm, "Iterator.prototype[Symbol.dispose] called on a non-object");
		return error;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &ignored);
	vm_pin_local(realm->heap, &method);
	vm_pin_argument(realm->heap, &this_value);

	/* Its return method (GetMethod: a TypeError for one that cannot be called). */
	key = vm_key_from_ascii(realm->heap, "return");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_get_method(realm, this_value, key, &method);
	if (error != 0)
		return error;

	/* Called with the receiver, its result dropped. */
	if (method != VM_VALUE_UNDEFINED) {
		error = vm_call(realm, method, this_value, NULL, 0, &ignored);
		if (error != 0)
			return error;
	}

	/* Succeeded: undefined. */
	return 0;
}
