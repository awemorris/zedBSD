// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// WebAssembly.Global, run by "browser --js" with BROWSER_WASM=1.  Each check
// prints "ok GROUP name" or "not ok GROUP name why"; the last line is "DONE".
// The groups 14 to 25 are the rules of the constructor, value and valueOf;
// "share", "during", "reenter", "keep" and "subclass" are what a page does with
// a global.

function report(group, name, passed, why) {
	print((passed ? 'ok ' : 'not ok ') + group + ' ' + name + (passed ? '' : ' -- ' + why));
}

// A value as text, even an object with no prototype.
function show(value) {
	return typeof value === 'object' && value !== null ? Object.prototype.toString.call(value) : String(value);
}

function is(group, name, got, want) {
	var passed = Object.is(got, want);
	report(group, name, passed, passed ? '' : 'got ' + show(got) + ' want ' + show(want));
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
var FUNC = 0, TABLE = 1, GLOBAL = 3;

// A module of parts: types [[params, results]], imports [[module, name, kind, desc]], funcs [[type, code]],
// exports [[name, kind, index]], elements [[offset, function indices]].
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
	if (parts.exports)
		bytes = bytes.concat(section(7, list(parts.exports.map(function (e) { return name(e[0]).concat([e[1]], leb(e[2])); }))));
	if (parts.funcs)
		bytes = bytes.concat(section(10, list(parts.funcs.map(function (f) {
			var body = [0].concat(f[1], [0x0b]);
			return leb(body.length).concat(body);
		}))));
	return new Uint8Array(bytes);
}

function instance(parts, imports) {
	return new WebAssembly.Instance(new WebAssembly.Module(build(parts)), imports);
}

var W = WebAssembly;
var HEAD = 'WebAssembly.Global(): ';
var SETHEAD = 'set WebAssembly.Global.value: ';
var FN = 'function-typed object must be null (if nullable) or a Wasm function object';
var BAD_TYPE = HEAD + "Descriptor property 'value' must be a WebAssembly type";

function make(type, value, mutable) {
	var descriptorObject = { value: type, mutable: mutable };
	if (arguments.length < 2)
		return new W.Global(descriptorObject);
	return new W.Global(descriptorObject, value);
}

function mutable(type, value) {
	var descriptorObject = { value: type, mutable: true };
	if (arguments.length < 2)
		return new W.Global(descriptorObject);
	return new W.Global(descriptorObject, value);
}

// A function of WebAssembly's that answers a number.
function answering(number) {
	return instance({
		types: [[[], [I32]]],
		funcs: [[0, [0x41].concat(leb(number))]],
		exports: [['f', FUNC, 0]]
	}).exports.f;
}

// Makes garbage, so that the collector runs and moves what it moves.
function churn(rounds) {
	for (var round = 0; round < rounds; round++) {
		var junk = [];
		for (var j = 0; j < 200; j++)
			junk.push({ round: round, text: 'x' + j });
		new W.Global({ value: 'externref' }, junk);
	}
}

var proto = W.Global.prototype;
var valueProperty = Object.getOwnPropertyDescriptor(proto, 'value');
var seven = answering(7);
var object = {};

// The shape of the class.
descriptor(14, 'Global', W, 'Global', true, false, true);
is(14, 'length', W.Global.length, 1);
is(14, 'name', W.Global.name, 'Global');
is(14, 'names', Object.getOwnPropertyNames(proto).join(), 'constructor,valueOf,value');
is(14, 'tag', proto[Symbol.toStringTag], 'WebAssembly.Global');
is(14, 'to string', String(make('i32')), '[object WebAssembly.Global]');
throws(14, 'no new', function () { W.Global({ value: 'i32' }); }, TypeError, HEAD + "WebAssembly.Global must be invoked with 'new'");
[[], [1], [null], ['x'], [undefined], [true]].forEach(function (args, i) {
	throws(14, 'not an object ' + i, function () { Reflect.construct(W.Global, args); }, TypeError, HEAD + 'Argument 0 must be a global descriptor');
});

// The order the members are read and converted in.
var log = [];
new W.Global({
	get value() { log.push('get value'); return { toString: function () { log.push('value string'); return 'f64'; } }; },
	get mutable() { log.push('get mutable'); return { valueOf: function () { log.push('mutable value'); return false; } }; }
}, { valueOf: function () { log.push('init value'); return 1; } });
is(15, 'order', log.join(), 'get mutable,get value,value string,init value');
throws(15, 'mutable is a boolean', function () { make('i32', 0, 0).value = 1; }, TypeError);
is(15, 'mutable from the prototype', (function () {
	var g = new W.Global(Object.create({ mutable: true, value: 'i32' }));
	g.value = 2;
	return g.value;
})(), 2);

// The types.
['i32', 'i64', 'f32', 'f64', 'externref', 'anyfunc'].forEach(function (type) {
	report(16, type, make(type) instanceof W.Global, 'not made');
});
throws(16, 'v128', function () { make('v128'); }, TypeError, HEAD + "A global of type 'v128' cannot be created in JavaScript");
['funcref', 'i16', 'i32\0', 'x', undefined].forEach(function (type, i) {
	throws(16, 'not a type ' + i, function () { make(type); }, TypeError, BAD_TYPE);
});
throws(16, 'missing', function () { new W.Global({}); }, TypeError, BAD_TYPE);
throws(16, 'symbol', function () { make(Symbol()); }, TypeError);

// The prototype is read before the value is converted.
log = [];
var target = new Proxy(function () {}, { get: function (t, key) { if (key === 'prototype') log.push('prototype'); return t[key]; } });
Reflect.construct(W.Global, [{ value: 'i32' }, { valueOf: function () { log.push('converted'); return 1; } }], target);
is(17, 'order', log.join(), 'prototype,converted');

// The defaults of numbers.
is(18, 'i32', make('i32').value, 0);
is(18, 'i64', make('i64').value, 0n);
is(18, 'f32', make('f32').value, 0);
is(18, 'f64', make('f64').value, 0);
is(18, 'i32 undefined', make('i32', undefined).value, 0);
is(18, 'f64 undefined', make('f64', undefined).value, 0);
is(18, 'i64 undefined', make('i64', undefined).value, 0n);

// The conversions of numbers.
is(19, 'a string', make('i32', '3').value, 3);
is(19, 'i32 wraps', make('i32', 4294967297).value, 1);
is(19, 'null', make('i32', null).value, 0);
is(19, 'f32', make('f32', 0.1).value, Math.fround(0.1));
is(19, 'f64 NaN', make('f64', NaN).value, NaN);
is(19, 'i64', make('i64', 2n ** 63n).value, -(2n ** 63n));
is(19, 'i64 true', make('i64', true).value, 1n);
throws(19, 'i64 number', function () { make('i64', 1); }, TypeError);
throws(19, 'i64 null', function () { make('i64', null); }, TypeError);
throws(19, 'i32 bigint', function () { make('i32', 1n); }, TypeError);

// externref takes anything.
is(20, 'object', make('externref', object).value, object);
is(20, 'none', make('externref').value, undefined);
is(20, 'null', make('externref', null).value, null);
is(20, 'undefined', make('externref', undefined).value, undefined);

// anyfunc takes a function of WebAssembly's or a null.
is(21, 'none', make('anyfunc').value, null);
is(21, 'null', make('anyfunc', null).value, null);
is(21, 'a function', make('anyfunc', seven).value, seven);
[undefined, {}, 1, function () {}].forEach(function (value, i) {
	throws(21, 'refused ' + i, function () { make('anyfunc', value); }, TypeError, HEAD + FN);
});

// valueOf.
descriptor(22, 'valueOf', proto, 'valueOf', true, true, true);
is(22, 'its length', proto.valueOf.length, 0);
is(22, 'its value', make('i32', 5).valueOf(), 5);
is(22, 'adds', make('i32', 5) + 1, 6);
throws(22, 'receiver', function () { proto.valueOf.call({}); }, TypeError, 'WebAssembly.Global.valueOf(): Receiver is not a WebAssembly.Global');

// The getter.
report(23, 'accessor', valueProperty.enumerable && valueProperty.configurable && typeof valueProperty.set === 'function', 'no accessor');
is(23, 'getter name', valueProperty.get.name, 'get value');
is(23, 'setter name', valueProperty.set.name, 'set value');
is(23, 'setter length', valueProperty.set.length, 1);
throws(23, 'receiver', function () { valueProperty.get.call({}); }, TypeError, 'get WebAssembly.Global.value: Receiver is not a WebAssembly.Global');
throws(23, 'the prototype', function () { return proto.value; }, TypeError, 'get WebAssembly.Global.value: Receiver is not a WebAssembly.Global');

// The setter.
throws(24, 'receiver', function () { valueProperty.set.call({}, 1); }, TypeError, SETHEAD + 'Receiver is not a WebAssembly.Global');
log = [];
throws(24, 'immutable', function () {
	make('i32').value = { valueOf: function () { log.push('converted'); return 1; } };
}, TypeError, SETHEAD + "Can't set the value of an immutable global.");
is(24, 'nothing converted', log.length, 0);
var written = mutable('i32', 1);
is(24, 'setter returns', valueProperty.set.call(written, 8), undefined);
is(24, 'written', written.value, 8);
var written64 = mutable('i64');
written64.value = 123n;
is(24, 'i64', written64.value, 123n);
throws(24, 'i64 number', function () { written64.value = 4; }, TypeError);
is(24, 'kept', written64.value, 123n);
var writtenFunction = mutable('anyfunc');
writtenFunction.value = seven;
is(24, 'a function', writtenFunction.value, seven);
throws(24, 'bad function', function () { writtenFunction.value = {}; }, TypeError, SETHEAD + FN);
is(24, 'still it', writtenFunction.value, seven);

// The setter of undefined.
[['i32', 0], ['f32', NaN], ['f64', NaN]].forEach(function (row) {
	var g = mutable(row[0], 1);
	g.value = undefined;
	is(25, row[0], g.value, row[1]);
	g.value = 1;
	valueProperty.set.call(g);
	is(25, row[0] + ' no argument', g.value, row[1]);
});
throws(25, 'i64', function () { mutable('i64').value = undefined; }, TypeError);
var any = mutable('externref', object);
any.value = undefined;
is(25, 'externref', any.value, undefined);
throws(25, 'anyfunc', function () { mutable('anyfunc').value = undefined; }, TypeError, SETHEAD + FN);

// share: one global imported by two instances and seen by scripts.
function counting(type, g) {
	return instance({
		types: [[[], []], [[], [type]]],
		imports: [['m', 'g', GLOBAL, [type, 1]]],
		funcs: [[0, [0x23, 0, 0x41, 1, 0x6a, 0x24, 0]], [1, [0x23, 0]]],
		exports: [['step', FUNC, 0], ['read', FUNC, 1], ['g', GLOBAL, 0]]
	}, { m: { g: g } }).exports;
}
var given = mutable('i32', 10);
var first = counting(I32, given);
var second = counting(I32, given);
is('share', 'the same object', first.g, given);
first.step();
is('share', 'the other instance', second.read(), 11);
is('share', 'and the script', given.value, 11);
given.value = 40;
is('share', 'the script to Wasm', first.read(), 40);
var refGiven = mutable('externref');
var keeper = instance({
	types: [[[EXTERNREF], []], [[], [EXTERNREF]]],
	imports: [['m', 'g', GLOBAL, [EXTERNREF, 1]]],
	funcs: [[0, [0x20, 0, 0x24, 0]], [1, [0x23, 0]]],
	exports: [['put', FUNC, 0], ['take', FUNC, 1], ['g', GLOBAL, 0]]
}, { m: { g: refGiven } }).exports;
keeper.put(object);
is('share', 'a reference', refGiven.value, object);
refGiven.value = 'text';
is('share', 'and back', keeper.take(), 'text');
is('share', 'the same reference object', keeper.g, refGiven);

// during: a write during a call is what the code reads after it.
var changed = mutable('i32', 1);
var during = instance({
	types: [[[], []], [[], [I32]]],
	imports: [['m', 'f', FUNC, [0]], ['m', 'g', GLOBAL, [I32, 1]]],
	funcs: [[1, [0x10, 0, 0x23, 0]]],
	exports: [['run', FUNC, 1]]
}, { m: { f: function () { changed.value = 99; }, g: changed } }).exports;
is('during', 'the write', during.run(), 99);

// reenter: a conversion that writes the same global; the later write stays.
var twice = mutable('i32', 0);
twice.value = { valueOf: function () { twice.value = 5; churn(3); return 9; } };
is('reenter', 'the later write', twice.value, 9);
var twiceReference = mutable('externref', 'a');
churn(1);
is('reenter', 'a moved reference', new W.Global({ value: 'externref' }, { index: 1 }).value.index, 1);

// keep: what only a global holds stays, and a function alone keeps its instance.
var holders = [];
(function () {
	for (var i = 0; i < 200; i++)
		holders.push(mutable('externref', i % 2 ? 'text ' + i : { index: i }));
})();
var functionHolder = mutable('anyfunc');
(function () {
	functionHolder.value = answering(41);
})();
churn(100);
var wrong = 0;
for (var i = 0; i < 200; i++) {
	var item = holders[i].value;
	if (i % 2 ? item !== 'text ' + i : item.index !== i)
		wrong++;
}
is('keep', 'the objects and strings', wrong, 0);
is('keep', 'a function alone', functionHolder.value(), 41);

// subclass.
class Child extends W.Global {}
var child = new Child({ value: 'i32', mutable: false }, 3);
report('subclass', 'instance', child instanceof Child && child instanceof W.Global && child.value === 3, 'not a subclass instance');
var newTarget = function () {};
newTarget.prototype = 3;
is('subclass', 'not an object', Object.getPrototypeOf(Reflect.construct(W.Global, [{ value: 'i32' }], newTarget)), proto);

print('DONE');
