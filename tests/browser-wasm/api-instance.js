// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// WebAssembly.Instance, the Exported Functions, functions of scripts imported
// by a module and the conversion of values, run by "browser --js" with
// BROWSER_WASM=1.  Each check prints "ok GROUP name" or "not ok GROUP name
// why"; the last line is "DONE".

function report(group, name, passed, why) {
	print((passed ? 'ok ' : 'not ok ') + group + ' ' + name + (passed ? '' : ' -- ' + why));
}

function is(group, name, got, want) {
	var passed = Object.is(got, want);
	report(group, name, passed, passed ? '' : 'got ' + show(got) + ' want ' + show(want));
}

// A value as text, even an object with no prototype.
function show(value) {
	return typeof value === 'object' && value !== null ? Object.prototype.toString.call(value) : String(value);
}

function same(group, name, got, want) {
	var passed = got.length === want.length;
	for (var i = 0; passed && i < want.length; i++)
		passed = Object.is(got[i], want[i]);
	report(group, name, passed, passed ? '' : 'got ' + got.map(show).join() + ' want ' + want.map(show).join());
}

function throws(group, name, run, type, message) {
	try {
		run();
	} catch (error) {
		var passed = error instanceof type && (message === undefined || error.message === message);
		report(group, name, passed, 'got ' + String(error && error.name) + ': ' + String(error && error.message));
		return;
	}
	report(group, name, false, 'nothing was thrown');
}

function descriptor(group, name, object, key, writable, enumerable, configurable) {
	var found = Object.getOwnPropertyDescriptor(object, key);
	var passed = found !== undefined && found.writable === writable && found.enumerable === enumerable && found.configurable === configurable;
	report(group, name, passed, found === undefined ? 'no property' : [found.writable, found.enumerable, found.configurable].join());
}

// The bytes of a module, written here.
function leb(value) {
	var bytes = [];
	do {
		var byte = value & 127;
		value = Math.floor(value / 128);
		if (value !== 0)
			byte |= 128;
		bytes.push(byte);
	} while (value !== 0);
	return bytes;
}

function name(string) {
	var bytes = [];
	for (var i = 0; i < string.length; i++)
		bytes.push(string.charCodeAt(i));
	return leb(bytes.length).concat(bytes);
}

function section(id, payload) {
	return [id].concat(leb(payload.length), payload);
}

function list(items) {
	var bytes = leb(items.length);
	for (var i = 0; i < items.length; i++)
		bytes = bytes.concat(items[i]);
	return bytes;
}

var I32 = 0x7f, I64 = 0x7e, F32 = 0x7d, F64 = 0x7c, FUNCREF = 0x70, EXTERNREF = 0x6f;
var FUNC = 0, TABLE = 1, MEMORY = 2, GLOBAL = 3, TAG = 4;

// A module of parts: types [[params, results]], imports [[module, name, kind, desc]], funcs [[type, code]],
// tables [[minimum]], memory minimum, tags [type], globals [[type, init, mutable]], exports [[name, kind, index]], start,
// data [[offset, bytes]].
function build(parts) {
	var bytes = [0, 97, 115, 109, 1, 0, 0, 0];
	if (parts.types)
		bytes = bytes.concat(section(1, list(parts.types.map(function (t) {
			return [0x60].concat(list(t[0].map(function (b) { return [b]; })), list(t[1].map(function (b) { return [b]; })));
		}))));
	if (parts.imports)
		bytes = bytes.concat(section(2, list(parts.imports.map(function (entry) {
			return name(entry[0]).concat(name(entry[1]), [entry[2]], entry[3]);
		}))));
	if (parts.funcs)
		bytes = bytes.concat(section(3, list(parts.funcs.map(function (f) { return leb(f[0]); }))));
	if (parts.tables)
		bytes = bytes.concat(section(4, list(parts.tables.map(function (t) { return [FUNCREF, 0].concat(leb(t[0])); }))));
	if (parts.memory !== undefined)
		bytes = bytes.concat(section(5, list([[0].concat(leb(parts.memory))])));
	if (parts.tags)
		bytes = bytes.concat(section(13, list(parts.tags.map(function (t) { return [0].concat(leb(t)); }))));
	if (parts.globals)
		bytes = bytes.concat(section(6, list(parts.globals.map(function (g) { return [g[0], g[2] ? 1 : 0].concat(g[1], [0x0b]); }))));
	if (parts.exports)
		bytes = bytes.concat(section(7, list(parts.exports.map(function (e) { return name(e[0]).concat([e[1]], leb(e[2])); }))));
	if (parts.start !== undefined)
		bytes = bytes.concat(section(8, leb(parts.start)));
	if (parts.elements)
		bytes = bytes.concat(section(9, list(parts.elements.map(function (e) { return [0, 0x41, e[0], 0x0b].concat(list(e[1].map(function (f) { return leb(f); }))); }))));
	if (parts.funcs)
		bytes = bytes.concat(section(10, list(parts.funcs.map(function (f) {
			var body = [0].concat(f[1], [0x0b]);
			return leb(body.length).concat(body);
		}))));
	if (parts.data)
		bytes = bytes.concat(section(11, list(parts.data.map(function (d) { return [0, 0x41].concat(leb(d[0]), [0x0b], leb(d[1].length), d[1]); }))));
	return new Uint8Array(bytes);
}

function get(index) {
	return [0x20].concat(leb(index));
}

function call(index) {
	return [0x10].concat(leb(index));
}

function instance(parts, imports) {
	return new WebAssembly.Instance(new WebAssembly.Module(build(parts)), imports);
}

var W = WebAssembly;
var TYPES = [I32, I64, F32, F64, EXTERNREF, FUNCREF];
var TYPE_NAMES = ['i32', 'i64', 'f32', 'f64', 'ext', 'func'];

// Functions that give back their argument, one of each type, and the bits of the floats.
function identities() {
	var types = TYPES.map(function (t) { return [[t], [t]]; });
	types.push([[F32], [I32]], [[F64], [I64]]);
	var funcs = TYPES.map(function (t, i) { return [i, get(0)]; });
	funcs.push([TYPES.length, get(0).concat([0xbc])], [TYPES.length + 1, get(0).concat([0xbd])]);
	var exports = TYPE_NAMES.map(function (n, i) { return [n, FUNC, i]; });
	exports.push(['bits32', FUNC, TYPES.length], ['bits64', FUNC, TYPES.length + 1]);
	return instance({ types: types, funcs: funcs, exports: exports }).exports;
}

// A module that imports m.f of a type and exports it ("raw") and a function that calls it ("f").
function importing(params, results, fn) {
	var forward = [];
	for (var i = 0; i < params.length; i++)
		forward = forward.concat(get(i));
	return instance({
		types: [[params, results]],
		imports: [['m', 'f', FUNC, [0]]],
		funcs: [[0, forward.concat(call(0))]],
		exports: [['raw', FUNC, 0], ['f', FUNC, 1]]
	}, { m: { f: fn } }).exports;
}

var plain = build({ types: [[[], []]], funcs: [[0, []]] });
var module = new W.Module(plain);

// 1: the constructor.
descriptor(1, 'Instance', W, 'Instance', true, false, true);
is(1, 'length', W.Instance.length, 1);
descriptor(1, 'prototype', W.Instance, 'prototype', false, false, false);
descriptor(1, 'tag', W.Instance.prototype, Symbol.toStringTag, false, false, true);
is(1, 'tag value', W.Instance.prototype[Symbol.toStringTag], 'WebAssembly.Instance');
is(1, 'to string', String(new W.Instance(module)), '[object WebAssembly.Instance]');

// 2: the arguments, checked in order.
throws(2, 'no new', function () { W.Instance(module); }, TypeError, "WebAssembly.Instance(): WebAssembly.Instance must be invoked with 'new'");
throws(2, 'no module', function () { new W.Instance(); }, TypeError, 'WebAssembly.Instance(): Argument 0 must be a WebAssembly.Module');
throws(2, 'not a module', function () { new W.Instance({}, 1); }, TypeError, 'WebAssembly.Instance(): Argument 0 must be a WebAssembly.Module');
throws(2, 'number imports', function () { new W.Instance(module, 1); }, TypeError, 'WebAssembly.Instance(): Argument 1 must be an object');
throws(2, 'null imports', function () { new W.Instance(module, null); }, TypeError, 'WebAssembly.Instance(): Argument 1 must be an object');
is(2, 'function imports', String(new W.Instance(module, function () {})), '[object WebAssembly.Instance]');
is(2, 'undefined imports', String(new W.Instance(module, undefined)), '[object WebAssembly.Instance]');

class Child extends W.Instance {}
var child = new Child(module);
report(2, 'subclass', child instanceof Child && child instanceof W.Instance && typeof child.exports === 'object', 'not a subclass instance');

// 3: a module with imports needs the object.
var needs = new W.Module(build({ types: [[[], []]], imports: [['m', 'f', FUNC, [0]]] }));
throws(3, 'no imports', function () { new W.Instance(needs); }, TypeError, 'WebAssembly.Instance(): Imports argument must be present and must be an object');

// 4: the order the imports are read in; every one before the instance is made.
var two = build({ types: [[[], []]], imports: [['m', 'a', FUNC, [0]], ['m', 'b', FUNC, [0]]], start: 0 });
var log = [];
var started = 0;
var members = {
	get a() { log.push('m.a'); return function () { started++; }; },
	get b() { log.push('m.b'); return function () {}; }
};
new W.Instance(new W.Module(two), { get m() { log.push('m'); return members; } });
same(4, 'order', log, ['m', 'm.a', 'm', 'm.b']);
is(4, 'start ran', started, 1);
throws(4, 'missing module', function () { new W.Instance(needs, {}); }, TypeError, 'WebAssembly.Instance(): Import #0 "m": module is not an object or function');
throws(4, 'number module', function () { new W.Instance(needs, { m: 1 }); }, TypeError, 'WebAssembly.Instance(): Import #0 "m": module is not an object or function');
throws(4, 'null module', function () { new W.Instance(needs, { m: null }); }, TypeError, 'WebAssembly.Instance(): Import #0 "m": module is not an object or function');
started = 0;
throws(4, 'second not callable', function () { new W.Instance(new W.Module(two), { m: { a: function () { started++; }, b: 1 } }); }, W.LinkError,
    'WebAssembly.Instance(): Import #1 "m" "b": function import requires a callable');
is(4, 'no start on a failed read', started, 0);
var thrown = {};
try {
	new W.Instance(needs, { m: { get f() { throw thrown; } } });
	report(4, 'getter throws', false, 'nothing was thrown');
} catch (error) {
	is(4, 'getter throws', error, thrown);
}

// 5: functions, and the types they must have.
throws(5, 'undefined', function () { new W.Instance(needs, { m: {} }); }, W.LinkError, 'WebAssembly.Instance(): Import #0 "m" "f": function import requires a callable');
throws(5, 'number', function () { new W.Instance(needs, { m: { f: 1 } }); }, W.LinkError, 'WebAssembly.Instance(): Import #0 "m" "f": function import requires a callable');
var one = instance({ types: [[[], [I32]]], funcs: [[0, [0x41, 1]]], exports: [['one', FUNC, 0]] }).exports.one;
throws(5, 'wrong type', function () { new W.Instance(needs, { m: { f: one } }); }, W.LinkError, 'WebAssembly.Instance(): Import #0 "m" "f": imported function does not match the expected type');
var link;
try {
	new W.Instance(needs, { m: { f: 1 } });
} catch (error) {
	link = error;
}
report(5, 'LinkError class', link instanceof W.LinkError && link instanceof Error && link.name === 'LinkError' && !Object.prototype.hasOwnProperty.call(link, 'name'), 'got ' + link);
throws(5, 'global import', function () { instance({ imports: [['m', 'g', GLOBAL, [I32, 0]]] }, { m: { g: '1' } }); }, W.LinkError,
    'WebAssembly.Instance(): Import #0 "m" "g": global import must be a number, valid Wasm reference, or WebAssembly.Global object');
var imported = importing([], [I32], one);
is(5, 'exported function reexported', imported.raw, one);
is(5, 'exported function called', imported.f(), 1);

// 6: the exports accessor.
var values = instance({ types: [[[], [I32]]], funcs: [[0, [0x41, 7]]], exports: [['seven', FUNC, 0]] });
var accessor = Object.getOwnPropertyDescriptor(W.Instance.prototype, 'exports');
report(6, 'accessor', accessor.enumerable && accessor.configurable && accessor.set === undefined && typeof accessor.get === 'function', 'wrong descriptor');
is(6, 'same object', values.exports, values.exports);
throws(6, 'receiver', function () { accessor.get.call({}); }, TypeError, 'WebAssembly.Instance.exports(): Receiver is not a WebAssembly.Instance');
throws(6, 'prototype receiver', function () { return W.Instance.prototype.exports; }, TypeError, 'WebAssembly.Instance.exports(): Receiver is not a WebAssembly.Instance');

// 7: the exports object.
var ordered = instance({ types: [[[], []]], funcs: [[0, []]], exports: [['z', FUNC, 0], ['a', FUNC, 0]] }).exports;
is(7, 'no prototype', Object.getPrototypeOf(ordered), null);
same(7, 'order', Object.getOwnPropertyNames(ordered), ['z', 'a']);
descriptor(7, 'property', ordered, 'z', false, true, false);
report(7, 'not extensible', !Object.isExtensible(ordered) && Object.isFrozen(ordered), 'extensible');

// 8: names that are numbers.
var numbered = instance({ types: [[[], [I32]]], funcs: [[0, [0x41, 3]]], exports: [['0', FUNC, 0], ['x', FUNC, 0]] }).exports;
is(8, 'index', numbered[0](), 3);
same(8, 'keys', Object.keys(numbered), ['0', 'x']);

// 9: a memory, a table and a global: one object each, with its kind.
var stores = instance({
	tables: [[1]], memory: 1, globals: [[I32, [0x41, 5]]],
	exports: [['mem', MEMORY, 0], ['mem2', MEMORY, 0], ['tab', TABLE, 0], ['glob', GLOBAL, 0], ['glob2', GLOBAL, 0]]
}).exports;
is(9, 'memory', String(stores.mem), '[object WebAssembly.Memory]');
is(9, 'table', String(stores.tab), '[object WebAssembly.Table]');
is(9, 'global', String(stores.glob), '[object WebAssembly.Global]');
is(9, 'memory one', stores.mem, stores.mem2);
is(9, 'global one', stores.glob, stores.glob2);

// 10: a memory that cannot be had.
throws(10, 'memory', function () { instance({ memory: 32769 }); }, RangeError, 'WebAssembly.Instance(): Out of memory: Cannot allocate Wasm memory for new instance');
is(10, 'after', String(instance({ memory: 1 })), '[object WebAssembly.Instance]');

// 11: an Exported Function.
var pair = instance({ types: [[[I32, I32], [I32]]], funcs: [[0, get(0).concat(get(1), [0x6a])], [0, get(0)]], exports: [['add', FUNC, 0], ['g', FUNC, 1]] }).exports;
is(11, 'name', pair.g.name, '1');
is(11, 'length', pair.add.length, 2);
is(11, 'prototype', Object.getPrototypeOf(pair.add), Function.prototype);
is(11, 'no prototype property', 'prototype' in pair.add, false);
throws(11, 'new', function () { new pair.add(); }, TypeError);
is(11, 'source', String(pair.g), 'function 1() { [native code] }');

// 12: one function for one function of WebAssembly's, wherever it is seen.
var seen = instance({
	types: [[[], [I32]], [[], [FUNCREF]]],
	funcs: [[0, [0x41, 5]], [1, [0xd2, 0]]],
	tables: [[1]],
	elements: [[0, [0]]],
	exports: [['a', FUNC, 0], ['b', FUNC, 0], ['ref', FUNC, 1]]
}).exports;
is(12, 'two names', seen.a, seen.b);
is(12, 'from a result', seen.ref(), seen.a);
for (var i = 0; i < 100; i++)
	seen.a['p' + i] = i;
is(12, 'after it grew', seen.ref(), seen.a);
is(12, 'properties kept', seen.ref().p99, 99);

// 13: an imported function exported again.
var source = function () {};
var again = importing([], [], source);
report(13, 'script function', again.raw !== source && typeof again.raw === 'function' && again.raw.name === '0', 'got ' + again.raw.name);
var twice = importing([], [], again.raw);
is(13, 'exported one', twice.raw, again.raw);

// 14: calls: missing and extra arguments, the results and this.
is(14, 'missing', pair.add(2), 2);
is(14, 'extra', pair.add(2, 3, 4), 5);
is(14, 'this', pair.add.call({}, 1, 1), 2);
var none = instance({ types: [[[], []]], funcs: [[0, []]], exports: [['v', FUNC, 0]] }).exports;
is(14, 'no result', none.v(), undefined);
var mixedType = [[I32, EXTERNREF, I64, F64], [F64, I64, EXTERNREF, I32]];
var mixed = instance({ types: [mixedType], funcs: [[0, get(3).concat(get(2), get(1), get(0))]], exports: [['m', FUNC, 0]] }).exports;
var object = {};
var swapped = mixed.m(1, object, 2n, 3.5);
report(14, 'array', Array.isArray(swapped), 'not an array');
same(14, 'mixed', swapped, [3.5, 2n, object, 1]);

// 14: more than eight arguments and results.
var manyParams = [I32, EXTERNREF, I32, EXTERNREF, I32, EXTERNREF, I32, EXTERNREF, I64, F32];
var reverse = [];
for (var j = manyParams.length - 1; j >= 0; j--)
	reverse = reverse.concat(get(j));
var many = instance({ types: [[manyParams, manyParams.slice().reverse()]], funcs: [[0, reverse]], exports: [['r', FUNC, 0]] }).exports;
var objects = [{}, {}, {}, {}];
same(14, 'ten', many.r(1, objects[0], 2, objects[1], 3, objects[2], 4, objects[3], 5n, 0.5), [0.5, 5n, objects[3], 4, objects[2], 3, objects[1], 2, objects[0], 1]);
var manyImport = importing(manyParams, manyParams, function () { return Array.prototype.slice.call(arguments); });
same(14, 'ten imported', manyImport.f(1, objects[0], 2, objects[1], 3, objects[2], 4, objects[3], 5n, 0.5), [1, objects[0], 2, objects[1], 3, objects[2], 4, objects[3], 5n, 0.5]);

// 15: a script's function called from WebAssembly.
var receiver = 'unset';
var strict = importing([], [], function () { 'use strict'; receiver = this; });
strict.f();
is(15, 'this undefined', receiver, undefined);
var seenArguments;
var args = importing([I32, I64, F32, F64, EXTERNREF], [], function () { seenArguments = Array.prototype.slice.call(arguments); });
args.f(-1, -2n, 0.1, -0, object);
same(15, 'arguments', seenArguments, [-1, -2n, Math.fround(0.1), -0, object]);
var error = new RangeError('hey');
var throwing = importing([], [], function () { throw error; });
try {
	throwing.f();
	report(15, 'throws', false, 'nothing was thrown');
} catch (caught) {
	is(15, 'throws', caught, error);
}
throws(15, 'raw throws', function () { throwing.raw(); }, RangeError, 'hey');

// 16: the results of a script's function.
var reads = 0;
var ignored = importing([], [], function () { return { valueOf: function () { reads++; return 1; } }; });
is(16, 'no result value', ignored.f(), undefined);
is(16, 'no result not read', reads, 0);
is(16, 'one', importing([], [I32], function () { return { valueOf: function () { return 5; } }; }).f(), 5);
function several(value) {
	return importing([], [I32, F64], function () { return value(); }).f;
}
same(16, 'array', several(function () { return [1, 2.5]; })(), [1, 2.5]);
same(16, 'set', several(function () { return new Set([1, 2.5]); })(), [1, 2.5]);
same(16, 'generator', several(function () { return (function* () { yield '3'; yield true; })(); })(), [3, 1]);
throws(16, 'short', several(function () { return [1]; }), TypeError, 'multi-return length mismatch');
throws(16, 'long', several(function () { return [1, 2, 3]; }), TypeError, 'multi-return length mismatch');
throws(16, 'not iterable', several(function () { return 1; }), TypeError);
throws(16, 'undefined', several(function () { return undefined; }), TypeError);
throws(16, 'throws midway', several(function () { return (function* () { yield 1; throw new SyntaxError('midway'); })(); }), SyntaxError, 'midway');
var references = importing([], [EXTERNREF, I32, FUNCREF], function () { return [object, 9, one]; }).f();
same(16, 'references', references, [object, 9, one]);
throws(16, 'bad funcref', importing([], [FUNCREF], function () { return source; }).f, TypeError, 'type incompatibility when transforming from/to JS');

// Conversions, each type at its edges.
var id = identities();
same('i32', 'edges', [id.i32(2 ** 32 + 7), id.i32(-1), id.i32(NaN), id.i32('12'), id.i32(9.9), id.i32(2 ** 31), id.i32()], [7, -1, 0, 12, 9, -(2 ** 31), 0]);
throws('i32', 'bigint', function () { id.i32(1n); }, TypeError);
throws('i32', 'symbol', function () { id.i32(Symbol('s')); }, TypeError);
same('i64', 'edges', [id.i64(2n ** 64n - 1n), id.i64('12'), id.i64(2n ** 63n), id.i64(-5n), id.i64(true)], [-1n, 12n, -(2n ** 63n), -5n, 1n]);
throws('i64', 'number', function () { id.i64(1); }, TypeError);
throws('i64', 'undefined', function () { id.i64(); }, TypeError);
throws('i64', 'bad string', function () { id.i64('x'); }, SyntaxError);
same('f32', 'edges', [id.f32(0.1), id.f32(1e40), id.f32(-0), id.f32(NaN), id.f32()], [Math.fround(0.1), Infinity, -0, NaN, NaN]);
is('f32', 'nan bits', id.bits32(NaN), 0x7fc00000);
same('f64', 'edges', [id.f64(-0), id.f64(0.1), id.f64(-Infinity), id.f64('2.5')], [-0, 0.1, -Infinity, 2.5]);
is('f64', 'nan bits', id.bits64(NaN), 0x7ff8000000000000n);
var symbol = Symbol('e');
same('ext', 'values', [id.ext(object), id.ext(undefined), id.ext(null), id.ext(symbol), id.ext()], [object, undefined, null, symbol, undefined]);
same('func', 'values', [id.func(null), id.func(one), id.func(id.func)], [null, one, id.func]);
throws('func', 'script function', function () { id.func(function () { return 1; }); }, TypeError, 'type incompatibility when transforming from/to JS');
throws('func', 'undefined', function () { id.func(); }, TypeError, 'type incompatibility when transforming from/to JS');
throws('func', 'bound', function () { id.func(one.bind(null)); }, TypeError, 'type incompatibility when transforming from/to JS');

// A conversion that calls the same function and allocates.
var deep = pair.add({ valueOf: function () {
	var kept = [];
	for (var k = 0; k < 20000; k++)
		kept.push({ k: k, text: 'x' + k });
	return pair.add(kept[19999].k, 1);
} }, { valueOf: function () { return pair.add(2, 3); } });
is('reentry', 'valueOf', deep, 20000 + 5);

// Traps throw RuntimeError without a heading.
var traps = instance({ types: [[[], []]], funcs: [[0, [0x00]]], exports: [['u', FUNC, 0]] }).exports;
throws('trap', 'unreachable', function () { traps.u(); }, W.RuntimeError, 'unreachable');
throws('trap', 'data out of bounds', function () { instance({ memory: 1, data: [[65535, [1, 2]]] }); }, W.RuntimeError,
    'WebAssembly.Instance(): data segment 0 is out of bounds (offset 65535, length 2, memory size 65536)');
throws('trap', 'element out of bounds', function () { instance({ types: [[[], []]], funcs: [[0, []]], tables: [[1]], elements: [[1, [0]]] }); }, W.RuntimeError,
    'WebAssembly.Instance(): table index is out of bounds');
throws('trap', 'start', function () { instance({ types: [[[], []]], funcs: [[0, [0x00]]], start: 0 }); }, W.RuntimeError, 'unreachable');

// JavaScript and WebAssembly calling each other to the end of the stack, then again.
var down;
var levels = 0;
var recursing = importing([I32], [I32], function (n) { levels++; return down(n + 1); });
down = recursing.f;
throws('recursion', 'endless', function () { down(0); }, RangeError);
report('recursion', 'nested first', levels > 100, 'only ' + levels + ' levels');
var limit = 100;
var bounded = importing([I32], [I32], function (n) { return n < limit ? bounded.f(n + 1) : n; });
is('recursion', 'nested', bounded.f(0), 100);
limit = 1000;
throws('recursion', 'nested a thousand times', function () { bounded.f(0); }, RangeError);
is('recursion', 'after', pair.add(1, 2), 3);
limit = 100;
is('recursion', 'nested after', bounded.f(0), 100);

// 17: imports of globals, memories and tables.
var WRONG_GLOBAL = 'global import must be a number, valid Wasm reference, or WebAssembly.Global object';
var WRONG_FUNCTION = 'function-typed object must be null (if nullable) or a Wasm function object';
var MUTABLE = 'imported mutable global must be a WebAssembly.Global object';

// A module that imports m.g, a global of a type, and exports it and a function that reads it.
function globalUser(type, mutable) {
	return build({
		types: [[[], [type]]],
		imports: [['m', 'g', GLOBAL, [type, mutable ? 1 : 0]]],
		funcs: [[0, [0x23, 0]]],
		exports: [['read', FUNC, 0], ['g', GLOBAL, 0]]
	});
}

function useGlobal(type, value, mutable) {
	return new W.Instance(new W.Module(globalUser(type, mutable)), { m: { g: value } }).exports;
}

function refuses(name, type, value, text, mutable) {
	throws(17, name, function () { useGlobal(type, value, mutable); }, W.LinkError, 'WebAssembly.Instance(): Import #0 "m" "g": ' + text);
}

is(17, 'i32 number', useGlobal(I32, 7).read(), 7);
is(17, 'i32 wraps', useGlobal(I32, 8589934593.5).read(), 1);
is(17, 'i64 bigint', useGlobal(I64, 2n ** 64n + 5n).read(), 5n);
is(17, 'f32 number', useGlobal(F32, 0.1).read(), Math.fround(0.1));
is(17, 'f64 number', useGlobal(F64, 0.1).read(), 0.1);
is(17, 'f64 int', useGlobal(F64, 3).read(), 3);
is(17, 'externref number', useGlobal(EXTERNREF, 1).read(), 1);
is(17, 'externref undefined', useGlobal(EXTERNREF, undefined).read(), undefined);
is(17, 'externref null', useGlobal(EXTERNREF, null).read(), null);
is(17, 'externref object', useGlobal(EXTERNREF, object).read(), object);
is(17, 'funcref null', useGlobal(FUNCREF, null).read(), null);
is(17, 'funcref function', useGlobal(FUNCREF, one).read(), one);
refuses('i32 string', I32, '1', WRONG_GLOBAL);
refuses('i32 undefined', I32, undefined, WRONG_GLOBAL);
refuses('i32 null', I32, null, WRONG_GLOBAL);
refuses('i32 bigint', I32, 1n, WRONG_GLOBAL);
refuses('i32 boxed', I32, new Number(1), WRONG_GLOBAL);
refuses('i64 number', I64, 1, WRONG_GLOBAL);
refuses('i64 string', I64, '1', WRONG_GLOBAL);
refuses('f32 bigint', F32, 1n, WRONG_GLOBAL);
refuses('f64 object', F64, {}, WRONG_GLOBAL);
var converted = 0;
refuses('no conversion', I32, { valueOf: function () { converted++; return 1; } }, WRONG_GLOBAL);
is(17, 'valueOf not run', converted, 0);
refuses('funcref number', FUNCREF, 1, WRONG_FUNCTION);
refuses('funcref undefined', FUNCREF, undefined, WRONG_FUNCTION);
refuses('funcref script function', FUNCREF, function () {}, WRONG_FUNCTION);
refuses('mutable number', I32, 1, MUTABLE, true);
refuses('mutable externref', EXTERNREF, object, MUTABLE, true);
refuses('mutable funcref', FUNCREF, null, MUTABLE, true);

// A global made of a number is a new one at every instance, the same object within one.
var madeA = useGlobal(I32, 7);
var madeB = useGlobal(I32, 7);
report(17, 'number global object', madeA.g !== madeB.g && String(madeA.g) === '[object WebAssembly.Global]', 'not a new global');
is(17, 'number global one object', madeA.g, madeA.g);

// A global object is taken as it is, whatever its value's type would say.
var owner = instance({
	types: [[[], [I32]], [[I32], []]],
	funcs: [[0, [0x23, 1]], [1, [0x20, 0, 0x24, 1]]],
	globals: [[I32, [0x41, 5]], [I32, [0x41, 6], true]],
	exports: [['c', GLOBAL, 0], ['m', GLOBAL, 1], ['readM', FUNC, 0], ['writeM', FUNC, 1]]
}).exports;
var taken = useGlobal(I32, owner.c);
is(17, 'global value', taken.read(), 5);
is(17, 'global same object', taken.g, owner.c);
var shared = new W.Instance(new W.Module(build({
	types: [[[I32], []]],
	imports: [['m', 'g', GLOBAL, [I32, 1]]],
	funcs: [[0, [0x20, 0, 0x24, 0]]],
	exports: [['set', FUNC, 0]]
})), { m: { g: owner.m } }).exports;
shared.set(42);
is(17, 'mutable shared', owner.readM(), 42);
refuses('const for mutable', I32, owner.c, 'imported global does not match the expected mutability', true);
refuses('mutable for const', I32, owner.m, 'imported global does not match the expected mutability');
refuses('wrong global type', F32, owner.c, 'imported global does not match the expected type');
refuses('global for externref', EXTERNREF, owner.c, 'imported global does not match the expected type');

// A memory shared between two instances.
var exporter = instance({ types: [[[], [I32]]], memory: 1, funcs: [[0, [0x41, 0, 0x28, 2, 0]]], exports: [['mem', MEMORY, 0], ['load', FUNC, 0]] }).exports;
function memoryUser(limits, memory) {
	return new W.Instance(new W.Module(build({
		types: [[[], []]],
		imports: [['m', 'mem', MEMORY, limits]],
		funcs: [[0, [0x41, 0, 0x41, 42, 0x36, 2, 0]]],
		exports: [['store', FUNC, 0], ['mem', MEMORY, 0]]
	})), { m: { mem: memory } }).exports;
}
var using = memoryUser([0, 1], exporter.mem);
using.store();
is(17, 'memory shared', exporter.load(), 42);
is(17, 'memory same object', using.mem, exporter.mem);
var WRONG_MEMORY = 'WebAssembly.Instance(): Import #0 "m" "mem": memory import must be a WebAssembly.Memory object';
[undefined, null, 1, {}, one, owner.c].forEach(function (value, i) {
	throws(17, 'not a memory ' + i, function () { memoryUser([0, 1], value); }, W.LinkError, WRONG_MEMORY);
});
throws(17, 'memory too small', function () { memoryUser([0, 2], exporter.mem); }, W.LinkError,
    'WebAssembly.Instance(): Import #0 "m" "mem": memory import has 1 pages which is smaller than the declared initial of 2');

// A table shared between two instances, filled by one and called by the other.
var tabled = instance({
	types: [[[], [I32]], [[I32], [I32]]],
	tables: [[2]],
	funcs: [[1, [0x20, 0, 0x11, 0, 0]]],
	exports: [['tab', TABLE, 0], ['call', FUNC, 0]]
}).exports;
function tableUser(minimum, table) {
	return new W.Instance(new W.Module(build({
		types: [[[], [I32]], [[I32], [I32]]],
		imports: [['m', 't', TABLE, [FUNCREF, 0, minimum]]],
		funcs: [[0, [0x41, 9]], [1, [0x20, 0, 0x11, 0, 0]]],
		exports: [['call', FUNC, 1], ['tab', TABLE, 0]],
		elements: [[1, [0]]]
	})), { m: { t: table } }).exports;
}
var tableUsing = tableUser(2, tabled.tab);
is(17, 'table called', tableUsing.call(1), 9);
is(17, 'table called by its owner', tabled.call(1), 9);
is(17, 'table same object', tableUsing.tab, tabled.tab);
var WRONG_TABLE = 'WebAssembly.Instance(): Import #0 "m" "t": table import requires a WebAssembly.Table';
[undefined, null, 1, {}, one, exporter.mem].forEach(function (value, i) {
	throws(17, 'not a table ' + i, function () { tableUser(2, value); }, W.LinkError, WRONG_TABLE);
});
throws(17, 'table too small', function () { tableUser(3, tabled.tab); }, W.LinkError,
    'WebAssembly.Instance(): table import 0 is smaller than initial 3, got 2');

// A value that is refused stops the reading there, in the module's order.
var reading = [];
throws(17, 'stops at the refused', function () {
	new W.Instance(new W.Module(build({ types: [[[], []]], imports: [['m', 'g', GLOBAL, [I32, 0]], ['m', 'f', FUNC, [0]]] })),
	    { m: { get g() { reading.push('g'); return {}; }, get f() { reading.push('f'); return one; } } });
}, W.LinkError, 'WebAssembly.Instance(): Import #0 "m" "g": ' + WRONG_GLOBAL);
same(17, 'read order', reading, ['g']);

// A tag is one object, imported and exported as the same; each instance's own are others.
function tagging() {
	return instance({
		types: [[[I32], []], [[EXTERNREF], []]],
		tags: [0, 1],
		exports: [['t', TAG, 0], ['t2', TAG, 0], ['e', TAG, 1]]
	}).exports;
}
var tags = tagging();
is(9, 'a tag is an object', typeof tags.t, 'object');
is(9, 'tag one', tags.t, tags.t2);
report(9, 'two tags', tags.t !== tags.e, 'the same object');
report(9, 'each instance\'s own', tagging().t !== tags.t, 'the same object');
function tagUser(tag) {
	return instance({
		types: [[[I32], []]],
		imports: [['m', 't', TAG, [0, 0]]],
		exports: [['t', TAG, 0]]
	}, { m: { t: tag } }).exports;
}
is(17, 'tag reexported', tagUser(tags.t).t, tags.t);
var WRONG_TAG = 'WebAssembly.Instance(): Import #0 "m" "t": tag import requires a WebAssembly.Tag';
[undefined, null, 1, {}, one, exporter.mem].forEach(function (value, i) {
	throws(17, 'not a tag ' + i, function () { tagUser(value); }, W.LinkError, WRONG_TAG);
});
throws(17, 'tag of another type', function () { tagUser(tags.e); }, W.LinkError,
    'WebAssembly.Instance(): Import #0 "m" "t": imported tag does not match the expected type');

print('DONE');
