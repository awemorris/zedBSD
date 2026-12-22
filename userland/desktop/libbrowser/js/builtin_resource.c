/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Explicit resource management: SuppressedError, DisposableStack and
 * AsyncDisposableStack.  A stack keeps its resources, in the order they
 * were added, in a table of its own and disposes of them last first;
 * a resource's failure and the one that was already pending are joined
 * in a SuppressedError.
 *
 * They are written in the language, and compiled and run in a realm when
 * one of the three names of the global object is first read (each a value
 * made later); nothing else reaches them.
 */

#include "js/builtin.h"

#include <errno.h>

/*
 * The source text of the part written in the language, compiled once for a
 * heap and run in a realm at the first use, over the built-ins the realm
 * was made with; it returns the three constructors.  Each function is an
 * object literal's method, so that, like a native built-in, it is no
 * constructor and has no prototype property, and it shows as native code.
 */
static const char resource_source[] =
	"(function (S) {\n"
	"  'use strict';\n"
	"  /* S: the built-ins as the realm was made with them (JS_PRIMORDIAL_*), which a script may have replaced since. */\n"
	"  var call = S[26];\n"
	"  var wmGet = S[3];\n"
	"  var wmSet = S[4];\n"
	"  var ObjectCreate = S[5];\n"
	"  var defineProperty = S[6];\n"
	"  var getPrototypeOf = S[7];\n"
	"  var getOwnPropertyDescriptor = S[8];\n"
	"  var construct = S[11];\n"
	"  var PromiseReject = S[27];\n"
	"  var PromiseResolve = S[28];\n"
	"  var SYM_TAG = S[22];\n"
	"  var SYM_DISPOSE = S[23];\n"
	"  var SYM_ASYNC_DISPOSE = S[24];\n"
	"  var TE = S[15];\n"
	"  var RefE = S[17];\n"
	"  var ErrorCtor = S[18];\n"
	"  var ObjectPrototype = S[10];\n"
	"  var setPrototypeOf = S[9];\n"
	"\n"
	"  /* Every descriptor and every list of the part's own has no prototype, so that what a script puts on Object.prototype and Array.prototype changes nothing. */\n"
	"  function def(o, name, f) { defineProperty(o, name, { __proto__: null, value: f, writable: true, configurable: true, enumerable: false }); }\n"
	"  function hidden(o, name, v) { defineProperty(o, name, { __proto__: null, value: v, writable: true, configurable: true, enumerable: false }); }\n"
	"  function list() { return setPrototypeOf([], null); }\n"
	"  function isObject(v) { return (typeof v === 'object' && v !== null) || typeof v === 'function'; }\n"
	"  function getMethod(o, key) {\n"
	"    var f = o[key];\n"
	"    if (f === undefined || f === null) return undefined;\n"
	"    if (typeof f !== 'function') throw new TE('property is not a function');\n"
	"    return f;\n"
	"  }\n"
	"\n"
	"  /* SuppressedError(error, suppressed [, message [, options]]) */\n"
	"  function SuppressedError(error, suppressed, message) {\n"
	"    var newTarget = new.target === undefined ? SuppressedError : new.target;\n"
	"    var args = arguments.length > 3 ? [message, arguments[3]] : [message];\n"
	"    var o = construct(ErrorCtor, args, newTarget);\n"
	"    /* A new.target whose prototype is no object gets the intrinsic prototype, which Error's construct took to be its own. */\n"
	"    if (getPrototypeOf(o) === ErrorCtor.prototype && !isObject(newTarget.prototype)) setPrototypeOf(o, SuppressedError.prototype);\n"
	"    hidden(o, 'error', error);\n"
	"    hidden(o, 'suppressed', suppressed);\n"
	"    return o;\n"
	"  }\n"
	"  defineProperty(SuppressedError, 'prototype', { __proto__: null, value: ObjectCreate(ErrorCtor.prototype), writable: false, enumerable: false, configurable: false });\n"
	"  setPrototypeOf(SuppressedError, ErrorCtor);\n"
	"  hidden(SuppressedError.prototype, 'constructor', SuppressedError);\n"
	"  hidden(SuppressedError.prototype, 'message', '');\n"
	"  hidden(SuppressedError.prototype, 'name', 'SuppressedError');\n"
	"\n"
	"  function suppress(error, suppressed) {\n"
	"    return construct(SuppressedError, [error, suppressed], SuppressedError);\n"
	"  }\n"
	"\n"
	"  /* A disposable resource: {value, method}; a method of undefined is a null or undefined resource of an async stack. */\n"
	"  var DS = new S[2]();\n"
	"  var ADS = new S[2]();\n"
	"  function state(map, o, what) {\n"
	"    var s = call(wmGet, map, o);\n"
	"    if (s === undefined) throw new TE(what + ' called on an incompatible receiver');\n"
	"    return s;\n"
	"  }\n"
	"\n"
	"  function disposeResources(resources) {\n"
	"    var completion = { threw: false, error: undefined }, i, r, error;\n"
	"    for (i = resources.length - 1; i >= 0; i--) {\n"
	"      r = resources[i];\n"
	"      try { call(r.method, r.value); }\n"
	"      catch (e) {\n"
	"        if (completion.threw) completion.error = suppress(e, completion.error);\n"
	"        else { completion.threw = true; completion.error = e; }\n"
	"      }\n"
	"    }\n"
	"    resources.length = 0;\n"
	"    if (completion.threw) throw completion.error;\n"
	"  }\n"
	"\n"
	"  async function disposeResourcesAsync(resources) {\n"
	"    var needsAwait = false, hasAwaited = false, threw = false, error, i, r, result;\n"
	"    function fail(e) {\n"
	"      if (threw) error = suppress(e, error);\n"
	"      else { threw = true; error = e; }\n"
	"    }\n"
	"    for (i = resources.length - 1; i >= 0; i--) {\n"
	"      r = resources[i];\n"
	"      if (r.method === undefined) {\n"
	"        needsAwait = true;\n"
	"        continue;\n"
	"      }\n"
	"      try { result = call(r.method, r.value); } catch (e) { fail(e); continue; }\n"
	"      try { await result; } catch (e) { fail(e); }\n"
	"      hasAwaited = true;\n"
	"    }\n"
	"    if (needsAwait && !hasAwaited) await undefined;\n"
	"    resources.length = 0;\n"
	"    if (threw) throw error;\n"
	"  }\n"
	"\n"
	"  /* GetDisposeMethod for async-dispose: the @@asyncDispose method, else @@dispose with its result made a promise. */\n"
	"  function asyncDisposeMethod(v) {\n"
	"    var m = getMethod(v, SYM_ASYNC_DISPOSE);\n"
	"    if (m !== undefined) return m;\n"
	"    m = getMethod(v, SYM_DISPOSE);\n"
	"    if (m === undefined) return undefined;\n"
	"    return function () {\n"
	"      try { call(m, this); } catch (e) { return PromiseReject(e); }\n"
	"      return PromiseResolve(undefined);\n"
	"    };\n"
	"  }\n"
	"\n"
	"  /* DisposableStack */\n"
	"  function DisposableStack() {\n"
	"    if (new.target === undefined) throw new TE(\"Constructor DisposableStack requires 'new'\");\n"
	"    if (getPrototypeOf(this) === ObjectPrototype && !isObject(new.target.prototype)) setPrototypeOf(this, DisposableStack.prototype);\n"
	"    call(wmSet, DS, this, { disposed: false, resources: list() });\n"
	"  }\n"
	"  var DSP = DisposableStack.prototype;\n"
	"  defineProperty(DisposableStack, 'prototype', { __proto__: null, value: DSP, writable: false, enumerable: false, configurable: false });\n"
	"  var dsDisposedGetter = getOwnPropertyDescriptor({ get disposed() {\n"
	"    return state(DS, this, 'DisposableStack.prototype.disposed').disposed;\n"
	"  } }, 'disposed').get;\n"
	"  defineProperty(DSP, 'disposed', { __proto__: null, get: dsDisposedGetter, enumerable: false, configurable: true });\n"
	"  var dsDispose = { dispose() {\n"
	"    var s = state(DS, this, 'DisposableStack.prototype.dispose');\n"
	"    if (s.disposed) return undefined;\n"
	"    s.disposed = true;\n"
	"    disposeResources(s.resources);\n"
	"    return undefined;\n"
	"  } }.dispose;\n"
	"  def(DSP, 'dispose', dsDispose);\n"
	"  def(DSP, 'use', { use(value) {\n"
	"    var s = state(DS, this, 'DisposableStack.prototype.use');\n"
	"    if (s.disposed) throw new RefE('DisposableStack already disposed');\n"
	"    if (value === null || value === undefined) return value;\n"
	"    if (!isObject(value)) throw new TE('The value is not an object');\n"
	"    var m = getMethod(value, SYM_DISPOSE);\n"
	"    if (m === undefined) throw new TE('The value is not disposable');\n"
	"    s.resources[s.resources.length] = { value: value, method: m };\n"
	"    return value;\n"
	"  } }.use);\n"
	"  def(DSP, 'adopt', { adopt(value, onDispose) {\n"
	"    var s = state(DS, this, 'DisposableStack.prototype.adopt');\n"
	"    if (s.disposed) throw new RefE('DisposableStack already disposed');\n"
	"    if (typeof onDispose !== 'function') throw new TE('onDispose is not a function');\n"
	"    s.resources[s.resources.length] = { value: undefined, method: function () { call(onDispose, undefined, value); } };\n"
	"    return value;\n"
	"  } }.adopt);\n"
	"  def(DSP, 'defer', { defer(onDispose) {\n"
	"    var s = state(DS, this, 'DisposableStack.prototype.defer');\n"
	"    if (s.disposed) throw new RefE('DisposableStack already disposed');\n"
	"    if (typeof onDispose !== 'function') throw new TE('onDispose is not a function');\n"
	"    s.resources[s.resources.length] = { value: undefined, method: onDispose };\n"
	"    return undefined;\n"
	"  } }.defer);\n"
	"  def(DSP, 'move', { move() {\n"
	"    var s = state(DS, this, 'DisposableStack.prototype.move');\n"
	"    if (s.disposed) throw new RefE('DisposableStack already disposed');\n"
	"    var n = ObjectCreate(DSP);\n"
	"    call(wmSet, DS, n, { disposed: false, resources: s.resources });\n"
	"    s.resources = list();\n"
	"    s.disposed = true;\n"
	"    return n;\n"
	"  } }.move);\n"
	"  def(DSP, SYM_DISPOSE, dsDispose);\n"
	"  defineProperty(DSP, SYM_TAG, { __proto__: null, value: 'DisposableStack', configurable: true });\n"
	"  hidden(DSP, 'constructor', DisposableStack);\n"
	"\n"
	"  /* AsyncDisposableStack */\n"
	"  function AsyncDisposableStack() {\n"
	"    if (new.target === undefined) throw new TE(\"Constructor AsyncDisposableStack requires 'new'\");\n"
	"    if (getPrototypeOf(this) === ObjectPrototype && !isObject(new.target.prototype)) setPrototypeOf(this, AsyncDisposableStack.prototype);\n"
	"    call(wmSet, ADS, this, { disposed: false, resources: list() });\n"
	"  }\n"
	"  var ADSP = AsyncDisposableStack.prototype;\n"
	"  defineProperty(AsyncDisposableStack, 'prototype', { __proto__: null, value: ADSP, writable: false, enumerable: false, configurable: false });\n"
	"  defineProperty(ADSP, 'disposed', { __proto__: null, get: getOwnPropertyDescriptor({ get disposed() {\n"
	"    return state(ADS, this, 'AsyncDisposableStack.prototype.disposed').disposed;\n"
	"  } }, 'disposed').get, enumerable: false, configurable: true });\n"
	"  var adsDispose = { disposeAsync() {\n"
	"    var s = call(wmGet, ADS, this);\n"
	"    if (s === undefined) return PromiseReject(new TE('AsyncDisposableStack.prototype.disposeAsync called on an incompatible receiver'));\n"
	"    if (s.disposed) return PromiseResolve(undefined);\n"
	"    s.disposed = true;\n"
	"    return disposeResourcesAsync(s.resources);\n"
	"  } }.disposeAsync;\n"
	"  def(ADSP, 'disposeAsync', adsDispose);\n"
	"  def(ADSP, 'use', { use(value) {\n"
	"    var s = state(ADS, this, 'AsyncDisposableStack.prototype.use');\n"
	"    if (s.disposed) throw new RefE('AsyncDisposableStack already disposed');\n"
	"    if (value === null || value === undefined) {\n"
	"      s.resources[s.resources.length] = { value: undefined, method: undefined };\n"
	"      return value;\n"
	"    }\n"
	"    if (!isObject(value)) throw new TE('The value is not an object');\n"
	"    var m = asyncDisposeMethod(value);\n"
	"    if (m === undefined) throw new TE('The value is not disposable');\n"
	"    s.resources[s.resources.length] = { value: value, method: m };\n"
	"    return value;\n"
	"  } }.use);\n"
	"  def(ADSP, 'adopt', { adopt(value, onDisposeAsync) {\n"
	"    var s = state(ADS, this, 'AsyncDisposableStack.prototype.adopt');\n"
	"    if (s.disposed) throw new RefE('AsyncDisposableStack already disposed');\n"
	"    if (typeof onDisposeAsync !== 'function') throw new TE('onDisposeAsync is not a function');\n"
	"    s.resources[s.resources.length] = { value: undefined, method: function () { return call(onDisposeAsync, undefined, value); } };\n"
	"    return value;\n"
	"  } }.adopt);\n"
	"  def(ADSP, 'defer', { defer(onDisposeAsync) {\n"
	"    var s = state(ADS, this, 'AsyncDisposableStack.prototype.defer');\n"
	"    if (s.disposed) throw new RefE('AsyncDisposableStack already disposed');\n"
	"    if (typeof onDisposeAsync !== 'function') throw new TE('onDisposeAsync is not a function');\n"
	"    s.resources[s.resources.length] = { value: undefined, method: onDisposeAsync };\n"
	"    return undefined;\n"
	"  } }.defer);\n"
	"  def(ADSP, 'move', { move() {\n"
	"    var s = state(ADS, this, 'AsyncDisposableStack.prototype.move');\n"
	"    if (s.disposed) throw new RefE('AsyncDisposableStack already disposed');\n"
	"    var n = ObjectCreate(ADSP);\n"
	"    call(wmSet, ADS, n, { disposed: false, resources: s.resources });\n"
	"    s.resources = list();\n"
	"    s.disposed = true;\n"
	"    return n;\n"
	"  } }.move);\n"
	"  def(ADSP, SYM_ASYNC_DISPOSE, adsDispose);\n"
	"  defineProperty(ADSP, SYM_TAG, { __proto__: null, value: 'AsyncDisposableStack', configurable: true });\n"
	"  hidden(ADSP, 'constructor', AsyncDisposableStack);\n"
	"\n"
	"  /* SuppressedError, DisposableStack and AsyncDisposableStack, in the order of RESOURCE_PART_*. */\n"
	"  return [SuppressedError, DisposableStack, AsyncDisposableStack];\n"
	"})\n";

/* What the part's function returns, in this order. */
enum resource_part {
	RESOURCE_PART_SUPPRESSED_ERROR,
	RESOURCE_PART_DISPOSABLE_STACK,
	RESOURCE_PART_ASYNC_DISPOSABLE_STACK,
	RESOURCE_PARTS
};

/* Installs the global object's SuppressedError, DisposableStack and AsyncDisposableStack, made at their first read. */
int
js_builtin_install_resource(
	struct vm_realm *realm)
{
	int error;

	/* The three names, in this order, with the numbers the realm's maker makes them by. */
	error = js_builtin_value(realm, realm->global, "SuppressedError", vm_value_lazy(JS_BUILTIN_LAZY_SUPPRESSED_ERROR), JS_BUILTIN_METHOD);
	if (error != 0)
		return error;
	error = js_builtin_value(realm, realm->global, "DisposableStack", vm_value_lazy(JS_BUILTIN_LAZY_DISPOSABLE_STACK), JS_BUILTIN_METHOD);
	if (error != 0)
		return error;
	error = js_builtin_value(realm, realm->global, "AsyncDisposableStack", vm_value_lazy(JS_BUILTIN_LAZY_ASYNC_DISPOSABLE_STACK), JS_BUILTIN_METHOD);
	if (error != 0)
		return error;

	/* Succeeded: the names are there. */
	return 0;
}

/*
 * Makes the value of the global object's SuppressedError, DisposableStack
 * or AsyncDisposableStack (the realm's maker, JS_BUILTIN_LAZY_*): the part
 * is compiled and run the first time one is read, and makes all three.
 */
int
js_builtin_resource_make(
	struct vm_realm *realm,
	uint32_t number,
	vm_value *value)
{
	struct vm_object *part;
	uint32_t which;
	int error;

	/* Which of the part's values the name holds. */
	switch (number) {
	case JS_BUILTIN_LAZY_SUPPRESSED_ERROR:
		which = RESOURCE_PART_SUPPRESSED_ERROR;
		break;
	case JS_BUILTIN_LAZY_DISPOSABLE_STACK:
		which = RESOURCE_PART_DISPOSABLE_STACK;
		break;
	case JS_BUILTIN_LAZY_ASYNC_DISPOSABLE_STACK:
		which = RESOURCE_PART_ASYNC_DISPOSABLE_STACK;
		break;
	default:
		return EINVAL;
	}

	/* The part's values, kept as an intrinsic, and the one asked for. */
	error = js_builtin_part(realm, VM_INTRINSIC_RESOURCE_PART, resource_source, sizeof(resource_source) - 1U, &part);
	if (error != 0)
		return error;
	error = js_builtin_part_value(part, which, value);
	if (error != 0)
		return error;

	/* Succeeded: the constructor. */
	return 0;
}
