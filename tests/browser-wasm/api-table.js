// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// WebAssembly.Table, run by "browser --js" with BROWSER_WASM=1.  Each check
// prints "ok GROUP name" or "not ok GROUP name why"; the last line is "DONE".
// The groups 1 to 13 are the rules of the constructor, length, get, set and
// grow; "call", "share", "during", "reenter", "keep" and "subclass" are what a
// page does with a table.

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
var HEAD = 'WebAssembly.Table(): ';
var GET = 'WebAssembly.Table.get(): ';
var SET = 'WebAssembly.Table.set(): ';
var GROW = 'WebAssembly.Table.grow(): ';
var FN = 'function-typed object must be null (if nullable) or a Wasm function object';
var INIT = HEAD + 'Argument 2 must be undefined or a value of type compatible with the type of the new table: ' + FN + '.';

function make(descriptorObject) {
	return new W.Table(descriptorObject);
}

function funcs(count) {
	return make({ element: 'anyfunc', initial: count });
}

function refs(count, value) {
	return new W.Table({ element: 'externref', initial: count }, value);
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
		new W.Table({ element: 'externref', initial: 1000 }, junk);
	}
}

// The shape of the class.
descriptor(1, 'Table', W, 'Table', true, false, true);
is(1, 'length', W.Table.length, 1);
is(1, 'name', W.Table.name, 'Table');
is(1, 'names', Object.getOwnPropertyNames(W.Table.prototype).join(), 'constructor,length,grow,set,get');
['grow', 'set', 'get'].forEach(function (key) {
	descriptor(1, key, W.Table.prototype, key, true, true, true);
	is(1, key + ' length', W.Table.prototype[key].length, 1);
});
var lengthed = Object.getOwnPropertyDescriptor(W.Table.prototype, 'length');
report(1, 'length accessor', lengthed.enumerable && lengthed.configurable && lengthed.set === undefined, 'not an enumerable getter');
is(1, 'tag', W.Table.prototype[Symbol.toStringTag], 'WebAssembly.Table');
is(1, 'to string', String(funcs(0)), '[object WebAssembly.Table]');
throws(1, 'no new', function () { W.Table({ element: 'anyfunc', initial: 1 }); }, TypeError, HEAD + "WebAssembly.Table must be invoked with 'new'");

// The argument is an object.
[[], [1], [null], ['x'], [undefined], [true]].forEach(function (args, i) {
	throws(2, 'not an object ' + i, function () { Reflect.construct(W.Table, args); }, TypeError, HEAD + 'Argument 0 must be a table descriptor');
});
var functionDescriptor = function () {};
functionDescriptor.element = 'anyfunc';
functionDescriptor.initial = 2;
is(2, 'a function', make(functionDescriptor).length, 2);

// The order the members are read and converted in.
var log = [];
var read = {
	get element() { log.push('get element'); return { toString: function () { log.push('element string'); return 'anyfunc'; } }; },
	get address() { log.push('get address'); return undefined; },
	get initial() { log.push('get initial'); return { valueOf: function () { log.push('initial value'); return 1; } }; },
	get maximum() { log.push('get maximum'); return { valueOf: function () { log.push('maximum value'); return 2; } }; }
};
make(new Proxy(read, { has: function () { log.push('has'); return true; } }));
is(3, 'order', log.join(), 'get element,element string,get address,get initial,initial value,get maximum,maximum value');
log = [];
throws(3, 'element stops', function () {
	make({ get element() { log.push('element'); return 'i32'; }, get initial() { log.push('initial'); return 1; } });
}, TypeError);
is(3, 'initial not read', log.join(), 'element');

// The element and the address.
is(4, 'anyfunc', funcs(1).get(0), null);
is(4, 'externref', refs(1).get(0), undefined);
var kindText = HEAD + "Descriptor property 'element' must be a WebAssembly reference type";
['funcref', 'x', 'anyfunc\0', undefined].forEach(function (element, i) {
	throws(4, 'not a type ' + i, function () { make({ element: element, initial: 0 }); }, TypeError, kindText);
});
throws(4, 'missing', function () { make({ initial: 0 }); }, TypeError, kindText);
throws(4, 'symbol', function () { make({ element: Symbol(), initial: 0 }); }, TypeError);
is(4, 'i32', make({ element: 'anyfunc', address: 'i32', initial: 1 }).length, 1);
throws(4, 'i64', function () { make({ element: 'anyfunc', address: 'i64', initial: 1 }); }, TypeError,
    HEAD + "Unknown address type 'i64'; pass 'i32'");

// The counts.
function counted(initial, maximum) {
	var descriptorObject = { element: 'anyfunc', initial: initial };
	if (maximum !== undefined)
		descriptorObject.maximum = maximum;
	return make(descriptorObject);
}
throws(5, 'no initial', function () { make({ element: 'anyfunc' }); }, TypeError, HEAD + "Property 'initial' is required");
throws(5, 'negative', function () { counted(-1); }, TypeError, HEAD + "Property 'initial' must be non-negative");
throws(5, 'too large', function () { counted(10000001); }, RangeError,
    HEAD + "Property 'initial': value 10000001 is above the upper bound 10000000");
is(5, 'the most', counted(10000000).length, 10000000);
is(5, 'the largest maximum', counted(1, 4294967295).length, 1);
throws(5, 'maximum out of range', function () { counted(0, 4294967296); }, TypeError,
    HEAD + "Property 'maximum' must be in the unsigned long range");
throws(5, 'below', function () { counted(10, 9); }, RangeError, HEAD + "Property 'maximum': value 9 is below the lower bound 10");

// The prototype of new.target, read after the descriptor and before init.
log = [];
var target = new Proxy(function () {}, { get: function (t, key) { if (key === 'prototype') log.push('prototype'); return t[key]; } });
throws(6, 'bad init', function () {
	Reflect.construct(W.Table, [{ element: 'anyfunc', get initial() { log.push('initial'); return 0; } }, {}], target);
}, TypeError, INIT);
is(6, 'order', log.join(), 'initial,prototype');

// What an item starts as.
is(7, 'anyfunc without', funcs(2).get(1), null);
is(7, 'anyfunc undefined', new W.Table({ element: 'anyfunc', initial: 1 }, undefined).get(0), null);
is(7, 'anyfunc null', new W.Table({ element: 'anyfunc', initial: 1 }, null).get(0), null);
is(7, 'externref without', refs(1).get(0), undefined);
is(7, 'externref undefined', refs(1, undefined).get(0), undefined);
is(7, 'externref null', refs(1, null).get(0), null);
var object = {};
is(7, 'externref object', refs(3, object).get(2), object);
var seven = answering(7);
var sevens = new W.Table({ element: 'anyfunc', initial: 3 }, seven);
is(7, 'anyfunc function', sevens.get(0), seven);
is(7, 'and each', sevens.get(2), seven);

// An init that does not fit.
[{}, 37, 'x', true, function () {}].forEach(function (value, i) {
	throws(8, 'bad init ' + i, function () { new W.Table({ element: 'anyfunc', initial: 1 }, value); }, TypeError, INIT);
});
throws(8, 'the limits first', function () { new W.Table({ element: 'anyfunc', initial: 3, maximum: 2 }, 37); }, RangeError);

// Tables of the largest size, made and let go.
(function () {
	var failed = 0;
	for (var i = 0; i < 5; i++) {
		try {
			counted(10000000);
		} catch (error) {
			failed++;
		}
	}
	is(9, 'none failed', failed, 0);
})();

// length.
is(10, 'of 0', funcs(0).length, 0);
is(10, 'of 5', funcs(5).length, 5);
var lengthGet = lengthed.get;
is(10, 'name', lengthGet.name, 'get length');
throws(10, 'receiver', function () { lengthGet.call({}); }, TypeError, 'WebAssembly.Table.length(): Receiver is not a WebAssembly.Table');
throws(10, 'the prototype', function () { return W.Table.prototype.length; }, TypeError,
    'WebAssembly.Table.length(): Receiver is not a WebAssembly.Table');

// get.
throws(11, 'past the end', function () { funcs(1).get(1); }, RangeError, GET + 'invalid address 1 in funcref table of size 1');
throws(11, 'externref past the end', function () { refs(0).get(0); }, RangeError, GET + 'invalid address 0 in externref table of size 0');
throws(11, 'none', function () { funcs(1).get(); }, TypeError, GET + 'Argument 0 must be convertible to a valid number');
throws(11, 'negative', function () { funcs(1).get(-1); }, TypeError, GET + 'Argument 0 must be non-negative');
log = [];
throws(11, 'receiver', function () {
	W.Table.prototype.get.call({}, { valueOf: function () { log.push('converted'); return 0; } });
}, TypeError, GET + 'Receiver is not a WebAssembly.Table');
is(11, 'argument untouched', log.length, 0);
var held = funcs(2);
held.set(1, seven);
is(11, 'the same function', held.get(1), seven);
is(11, 'and again', held.get(1), held.get(1));
is(11, 'rounded', held.get(1.9), seven);

// set.
var one = funcs(1);
is(12, 'returns undefined', one.set(0, seven), undefined);
is(12, 'written', one.get(0), seven);
one.set(0);
is(12, 'without a value', one.get(0), null);
one.set(0, seven);
one.set(0, null);
is(12, 'null', one.get(0), null);
throws(12, 'undefined', function () { one.set(0, undefined); }, TypeError, SET + 'Argument 1 is invalid for table: ' + FN);
throws(12, 'object', function () { one.set(0, {}); }, TypeError, SET + 'Argument 1 is invalid for table: ' + FN);
throws(12, 'a script function', function () { one.set(0, function () {}); }, TypeError, SET + 'Argument 1 is invalid for table: ' + FN);
throws(12, 'the range first', function () { one.set(5, {}); }, RangeError, SET + 'invalid address 5 in funcref table of size 1');
log = [];
throws(12, 'the index first', function () {
	one.set({ valueOf: function () { log.push('index'); return 0; } }, {});
}, TypeError);
is(12, 'converted once', log.join(), 'index');
throws(12, 'receiver', function () { W.Table.prototype.set.call({}, 0, null); }, TypeError, SET + 'Receiver is not a WebAssembly.Table');
var things = refs(1, object);
things.set(0);
is(12, 'externref without', things.get(0), undefined);
things.set(0, 37);
is(12, 'externref number', things.get(0), 37);
things.set(0, undefined);
is(12, 'externref undefined', things.get(0), undefined);

// grow.
var growing = funcs(2);
is(13, 'before', growing.grow(3), 2);
is(13, 'after', growing.length, 5);
is(13, 'the new ones', growing.get(4), null);
is(13, 'by nothing', growing.grow(0), 5);
is(13, 'with a function', growing.grow(2, seven), 5);
is(13, 'the value', growing.get(6), seven);
throws(13, 'anyfunc undefined', function () { growing.grow(1, undefined); }, TypeError, GROW + 'Argument 1 is invalid: ' + FN);
throws(13, 'anyfunc object', function () { growing.grow(1, {}); }, TypeError, GROW + 'Argument 1 is invalid: ' + FN);
is(13, 'unchanged', growing.length, 7);
var capped = counted(1, 3);
throws(13, 'past the maximum', function () { capped.grow(5); }, RangeError, GROW + 'failed to grow table by 5');
is(13, 'kept', capped.length, 1);
throws(13, 'the value before the growth', function () { capped.grow(5, {}); }, TypeError, GROW + 'Argument 1 is invalid: ' + FN);
throws(13, 'too many', function () { funcs(1).grow(10000000); }, RangeError, GROW + 'failed to grow table by 10000000');
var externs = refs(0);
externs.grow(2);
is(13, 'externref default', externs.get(1), undefined);
externs.grow(1, object);
is(13, 'externref value', externs.get(2), object);
throws(13, 'none', function () { externs.grow(); }, TypeError, GROW + 'Argument 0 must be convertible to a valid number');
throws(13, 'receiver', function () { W.Table.prototype.grow.call({}, 1); }, TypeError, GROW + 'Receiver is not a WebAssembly.Table');

// call: a function a script sets is what call_indirect calls.
var TABLE_IMPORT = [['m', 't', TABLE, [FUNCREF, 0, 2]]];
function caller(table) {
	return instance({
		types: [[[], [I32]], [[I32], [I32]]],
		imports: TABLE_IMPORT,
		funcs: [[1, [0x20, 0, 0x11, 0, 0]]],
		exports: [['run', FUNC, 0]]
	}, { m: { t: table } }).exports;
}
var calls = funcs(2);
var run = caller(calls).run;
calls.set(0, seven);
is('call', 'the function set', run(0), 7);
calls.set(1, answering(9));
is('call', 'another module', run(1), 9);
calls.set(0, null);
throws('call', 'null', function () { run(0); }, W.RuntimeError, 'null function');

// share: one table imported by two instances and seen by scripts.
var shared = make({ element: 'externref', initial: 1 });
var ref_types = [[[EXTERNREF], []], [[], [EXTERNREF]]];
function referencing() {
	return instance({
		types: ref_types,
		imports: [['m', 't', TABLE, [EXTERNREF, 0, 1]]],
		funcs: [[0, [0x41, 0, 0x20, 0, 0x26, 0]], [1, [0x41, 0, 0x25, 0]]],
		exports: [['put', FUNC, 0], ['take', FUNC, 1], ['t', TABLE, 0]]
	}, { m: { t: shared } }).exports;
}
var writer = referencing();
var reader = referencing();
is('share', 'the same object', writer.t, shared);
is('share', 'and the other', reader.t, shared);
writer.put(object);
is('share', 'the other instance', reader.take(), object);
is('share', 'and the script', shared.get(0), object);
shared.set(0, 'from a script');
is('share', 'the script to Wasm', reader.take(), 'from a script');

// during: a growth and a write during a call are seen after it.
var later = make({ element: 'externref', initial: 1 });
var mark = {};
var during = instance({
	types: [[[], []], [[], [EXTERNREF]]],
	imports: [['m', 'f', FUNC, [0]], ['m', 't', TABLE, [EXTERNREF, 0, 1]]],
	funcs: [[1, [0x10, 0, 0x41, 0xe8, 0x07, 0x25, 0]]],
	exports: [['run', FUNC, 1]]
}, { m: { f: function () { later.grow(1000); later.set(1000, mark); churn(5); }, t: later } }).exports;
is('during', 'the new item', during.run(), mark);
is('during', 'its size', later.length, 1001);

// reenter: a conversion that grows the same table.
var again = refs(1, 'a');
is('reenter', 'get', again.get({ valueOf: function () { again.grow(1, 'b'); churn(3); return 1; } }), 'b');
again.set({ valueOf: function () { again.grow(1, 'c'); churn(3); return 2; } }, 'd');
is('reenter', 'set', again.get(2), 'd');
is('reenter', 'grow', again.grow({ valueOf: function () { again.grow(1); churn(3); return 1; } }, 'e'), 4);
is('reenter', 'the size', again.length, 5);
is('reenter', 'the value', again.get(4), 'e');
var value = {};
var moving = funcs(1);
var moved = { toString: function () { return 'anyfunc'; } };
is('reenter', 'a moved value', new W.Table({ element: moved, initial: { valueOf: function () { churn(3); return 1; } } }, seven).get(0), seven);

// keep: what only a table holds stays, and functions alone keep their instance.
var many = make({ element: 'externref', initial: 1000 });
(function () {
	for (var i = 0; i < 1000; i++)
		many.set(i, i % 2 ? 'text ' + i : { index: i });
})();
var onlyFunctions = funcs(1);
(function () {
	onlyFunctions.set(0, answering(41));
})();
var byWasm = caller(funcs(2));
(function () {
	var target = funcs(2);
	target.set(0, answering(5));
	byWasm = caller(target);
})();
churn(100);
var wrong = 0;
for (var i = 0; i < 1000; i++) {
	var item = many.get(i);
	if (i % 2 ? item !== 'text ' + i : item.index !== i)
		wrong++;
}
is('keep', 'the objects and strings', wrong, 0);
is('keep', 'a function alone', onlyFunctions.get(0)(), 41);
is('keep', 'a function through Wasm', byWasm.run(0), 5);

// subclass.
class Child extends W.Table {}
var child = new Child({ element: 'anyfunc', initial: 1 });
report('subclass', 'instance', child instanceof Child && child instanceof W.Table && child.length === 1, 'not a subclass instance');
var newTarget = function () {};
newTarget.prototype = 3;
is('subclass', 'not an object', Object.getPrototypeOf(Reflect.construct(W.Table, [{ element: 'anyfunc', initial: 0 }], newTarget)), W.Table.prototype);

print('DONE');
