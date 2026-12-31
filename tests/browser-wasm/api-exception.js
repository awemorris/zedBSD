// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// WebAssembly.Exception, run by "browser --js" with BROWSER_WASM=1.  Each
// check prints "ok GROUP name" or "not ok GROUP name why"; the last line is
// "DONE".  The groups are 1 the class, 2 what the constructor refuses, 3 the
// values it takes, 4 is, 5 getArg, 6 the order of what is read, 7 stack, 8 a
// throw through WebAssembly and 9 a class that extends Exception.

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

var W = WebAssembly;
var made = 'WebAssembly.Exception(): ';
var isWho = 'WebAssembly.Exception.is(): ';
var argWho = 'WebAssembly.Exception.getArg(): ';

var T0 = new W.Tag({ parameters: [] });
var T1 = new W.Tag({ parameters: ['i32'] });
var T2 = new W.Tag({ parameters: ['i32', 'externref'] });
function of(type) {
	return new W.Tag({ parameters: [type] });
}

// A module that exports f, which answers 7, and g, which calls the import m.f.
var calling = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0, 1, 8, 2, 0x60, 0, 1, 0x7f, 0x60, 0, 0,
	2, 7, 1, 1, 109, 1, 102, 0, 1, 3, 3, 2, 0, 1, 7, 9, 2, 1, 102, 0, 1, 1, 103, 0, 2,
	10, 11, 2, 4, 0, 0x41, 7, 0x0b, 4, 0, 0x10, 0, 0x0b]);
var thrower = { value: undefined };
var callers = new W.Instance(new W.Module(calling), { m: { f: function () { throw thrower.value; } } }).exports;

// 1: the class.
descriptor(1, 'Exception property', W, 'Exception', true, false, true);
is(1, 'length', W.Exception.length, 2);
is(1, 'own names', Object.getOwnPropertyNames(W.Exception).sort().join(), 'length,name,prototype');
is(1, 'prototype names', Object.getOwnPropertyNames(W.Exception.prototype).join(), 'constructor,getArg,is,stack');
is(1, 'prototype chain', Object.getPrototypeOf(W.Exception.prototype), Object.prototype);
is(1, 'is length', W.Exception.prototype.is.length, 1);
is(1, 'getArg length', W.Exception.prototype.getArg.length, 2);
descriptor(1, 'is property', W.Exception.prototype, 'is', true, true, true);
descriptor(1, 'getArg property', W.Exception.prototype, 'getArg', true, true, true);
var E1 = new W.Exception(T1, [7]);
is(1, 'toString', String(E1), '[object WebAssembly.Exception]');
is(1, 'no own names', Object.getOwnPropertyNames(E1).join(), '');
is(1, 'not an Error', E1 instanceof Error, false);
if (typeof Error.isError === 'function')
	is(1, 'isError', Error.isError(E1), false);
is(1, 'no message', E1.message, undefined);

// 2: what the constructor refuses.
throws(2, 'without new', function () { W.Exception(T0, []); }, TypeError, made + "WebAssembly.Exception must be invoked with 'new'");
var tagged = made + 'Argument 0 must be a WebAssembly tag';
throws(2, 'no argument', function () { new W.Exception(); }, TypeError, tagged);
throws(2, 'a number', function () { new W.Exception(1); }, TypeError, tagged);
throws(2, 'a number and values', function () { new W.Exception(1, []); }, TypeError, tagged);
var iterable = made + 'Exception values must be an iterable object';
throws(2, 'no values', function () { new W.Exception(T0); }, TypeError, iterable);
throws(2, 'values 1', function () { new W.Exception(T0, 1); }, TypeError, iterable);
throws(2, 'values a string', function () { new W.Exception(T0, ''); }, TypeError, iterable);
var unlong = made + 'Exception values argument has no length';
throws(2, 'values a Set', function () { new W.Exception(T1, new Set([5])); }, TypeError, unlong);
throws(2, 'length null', function () { new W.Exception(T0, { length: null }); }, TypeError, unlong);
throws(2, 'length -1', function () { new W.Exception(T0, { length: -1 }); }, TypeError, unlong);
var count = made + 'Number of exception values does not match signature length';
throws(2, 'too few', function () { new W.Exception(T1, []); }, TypeError, count);
throws(2, 'too many', function () { new W.Exception(T1, [1, 2]); }, TypeError, count);
var options = made + 'Argument 2 is not an object';
throws(2, 'options 1', function () { new W.Exception(T0, [], 1); }, TypeError, options);
throws(2, 'options a string', function () { new W.Exception(T0, [], 'x'); }, TypeError, options);
var js = made + 'Argument 0 cannot be WebAssembly.JSTag';
throws(2, 'JSTag', function () { new W.Exception(W.JSTag, [{}]); }, TypeError, js);
throws(2, 'JSTag without values', function () { new W.Exception(W.JSTag); }, TypeError, js);
var funcref = made + 'function-typed object must be null (if nullable) or a Wasm function object';
throws(2, 'anyfunc an object', function () { new W.Exception(of('anyfunc'), [{}]); }, TypeError, funcref);
throws(2, 'anyfunc a script function', function () { new W.Exception(of('anyfunc'), [function () {}]); }, TypeError, funcref);
throws(2, 'anyfunc undefined', function () { new W.Exception(of('anyfunc'), [undefined]); }, TypeError, funcref);
throws(2, 'v128', function () { new W.Exception(of('v128'), [1]); }, TypeError, made + 'Invalid type v128');
throws(2, 'v128 missing', function () { new W.Exception(of('v128'), { length: 1 }); }, TypeError, made + 'Invalid type v128');
throws(2, 'exnref null', function () { new W.Exception(of('exnref'), [null]); }, TypeError, made + 'invalid type (ref null exn)');
throws(2, 'exnref 5', function () { new W.Exception(of('exnref'), [5]); }, TypeError, made + 'invalid type (ref exn)');
throws(2, 'exnref undefined', function () { new W.Exception(of('exnref'), [undefined]); }, TypeError, made + 'invalid type (ref exn)');
throws(2, 'i64 a number', function () { new W.Exception(of('i64'), [1]); }, TypeError);
throws(2, 'i32 a BigInt', function () { new W.Exception(T1, [1n]); }, TypeError);

// 3: the values it takes.
is(3, 'no values', new W.Exception(T0, []) instanceof W.Exception, true);
is(3, 'a function of values', new W.Exception(T0, function () {}) instanceof W.Exception, true);
is(3, 'options null', new W.Exception(T0, [], null) instanceof W.Exception, true);
is(3, 'options undefined', new W.Exception(T0, [], undefined) instanceof W.Exception, true);
is(3, 'options a function', new W.Exception(T0, [], function () {}) instanceof W.Exception, true);
is(3, 'i32 of a string', new W.Exception(T1, ['7']).getArg(T1, 0), 7);
is(3, 'array-like', new W.Exception(T1, { length: 1, 0: 5 }).getArg(T1, 0), 5);
is(3, 'length a string', new W.Exception(T1, { length: '1', 0: 5 }).getArg(T1, 0), 5);
var wide = of('i64');
is(3, 'i64', new W.Exception(wide, [-5n]).getArg(wide, 0), -5n);
var single = of('f32');
is(3, 'f32', new W.Exception(single, [0.1]).getArg(single, 0), Math.fround(0.1));
var double = of('f64');
is(3, 'f64', new W.Exception(double, [-0]).getArg(double, 0), -0);
is(3, 'f64 NaN', new W.Exception(double, [NaN]).getArg(double, 0), NaN);
var held = of('anyfunc');
is(3, 'anyfunc null', new W.Exception(held, [null]).getArg(held, 0), null);
is(3, 'anyfunc a function', new W.Exception(held, [callers.f]).getArg(held, 0), callers.f);
var object = {};
var any = of('externref');
is(3, 'externref an object', new W.Exception(any, [object]).getArg(any, 0), object);
is(3, 'externref undefined', new W.Exception(any, [undefined]).getArg(any, 0), undefined);
is(3, 'externref null', new W.Exception(any, [null]).getArg(any, 0), null);
var mixed = new W.Tag({ parameters: ['i32', 'externref', 'i64', 'externref', 'f64'] });
var carried = new W.Exception(mixed, [1, object, 2n, 'three', 4.5]);
is(3, 'mixed 0', carried.getArg(mixed, 0), 1);
is(3, 'mixed 1', carried.getArg(mixed, 1), object);
is(3, 'mixed 2', carried.getArg(mixed, 2), 2n);
is(3, 'mixed 3', carried.getArg(mixed, 3), 'three');
is(3, 'mixed 4', carried.getArg(mixed, 4), 4.5);
var many = new W.Tag({ parameters: new Array(1000).fill('externref') });
var values = [];
for (var i = 0; i < 1000; i++)
	values.push({ at: i });
var full = new W.Exception(many, values);
is(3, '1000 values', full.getArg(many, 999) === values[999] && full.getArg(many, 0) === values[0], true);

// 4: is.
is(4, 'same tag', E1.is(T1), true);
is(4, 'other tag of the type', E1.is(of('i32')), false);
is(4, 'JSTag', E1.is(W.JSTag), false);
var tag = isWho + 'Argument 0 must be a WebAssembly.Tag';
var receiver = isWho + 'Receiver is not a WebAssembly.Exception';
throws(4, 'no argument', function () { E1.is(); }, TypeError, tag);
throws(4, 'a number', function () { E1.is(1); }, TypeError, tag);
throws(4, 'receiver', function () { W.Exception.prototype.is.call({}, T1); }, TypeError, receiver);
throws(4, 'receiver and argument', function () { W.Exception.prototype.is.call({}, 1); }, TypeError, receiver);
throws(4, 'receiver a tag', function () { W.Exception.prototype.is.call(T1, T1); }, TypeError, receiver);

// 5: getArg.
var argTag = argWho + 'Argument 0 must be a WebAssembly.Tag';
throws(5, 'no argument', function () { E1.getArg(); }, TypeError, argTag);
throws(5, 'a number', function () { E1.getArg(1); }, TypeError, argTag);
throws(5, 'a number and index', function () { E1.getArg(1, 0); }, TypeError, argTag);
throws(5, 'receiver', function () { W.Exception.prototype.getArg.call({}, T1, 0); }, TypeError, argWho + 'Receiver is not a WebAssembly.Exception');
var number = argWho + 'Index must be convertible to a valid number';
throws(5, 'no index', function () { E1.getArg(T1); }, TypeError, number);
throws(5, 'index NaN', function () { E1.getArg(T1, NaN); }, TypeError, number);
throws(5, 'index x', function () { E1.getArg(T1, 'x'); }, TypeError, number);
throws(5, 'index Infinity', function () { E1.getArg(T1, Infinity); }, TypeError, number);
throws(5, 'index -1', function () { E1.getArg(T1, -1); }, TypeError, argWho + 'Index must be non-negative');
throws(5, 'index -0.5', function () { E1.getArg(T1, -0.5); }, TypeError, argWho + 'Index must be non-negative');
throws(5, 'index 2**32', function () { E1.getArg(T1, Math.pow(2, 32)); }, TypeError, argWho + 'Index must be in the unsigned long range');
throws(5, 'index BigInt', function () { E1.getArg(T1, 0n); }, TypeError);
throws(5, 'index 1', function () { E1.getArg(T1, 1); }, RangeError, argWho + 'Index out of range');
throws(5, 'none', function () { new W.Exception(T0, []).getArg(T0, 0); }, RangeError, argWho + 'Index out of range');
throws(5, 'other tag', function () { E1.getArg(T2, 0); }, TypeError, argWho + 'First argument does not match the exception tag');
is(5, 'index a string', E1.getArg(T1, '0'), 7);
is(5, 'index a fraction', E1.getArg(T1, 0.9), 7);
is(5, 'index -0', E1.getArg(T1, -0), 7);

// 6: the order of what is read, with what ran in brackets.
var log = [];
function converted(n, x) {
	return { valueOf: function () { log.push('conv' + n); return x; } };
}
function watched(array) {
	return new Proxy(array, { get: function (target, key) { log.push('get:' + String(key)); return target[key]; } });
}
function traced() {
	return { get traceStack() { log.push('traceStack'); return true; } };
}
function order(name, run, want) {
	var said = 'made';
	log = [];
	try {
		run();
	} catch (error) {
		said = error.message;
	}
	is(6, name, said + ' [' + log.join(' ') + ']', want);
}
var two = new W.Tag({ parameters: ['i32', 'i64'] });
order('construct', function () { new W.Exception(two, watched([converted(0, 1), converted(1, 2n)]), traced()); },
    'made [get:length get:0 conv0 get:1 conv1 traceStack]');
order('bad options', function () { new W.Exception(two, watched([converted(0, 1), converted(1, 2n)]), 1); },
    options + ' [get:length get:0 conv0 get:1 conv1]');
order('bad count', function () { new W.Exception(two, watched([converted(0, 1)]), traced()); }, count + ' [get:length]');
order('new.target', function () {
	var F = new Proxy(W.Exception, { get: function (target, key) { log.push('nt:' + String(key)); return target[key]; } });
	Reflect.construct(W.Exception, [two, watched([converted(0, 1), converted(1, 2n)]), traced()], F);
}, 'made [nt:prototype get:length get:0 conv0 get:1 conv1 traceStack]');
var E2 = new W.Exception(two, [1, 2n]);
order('index before tag', function () { E2.getArg(T0, converted(0, -1)); }, argWho + 'Index must be non-negative [conv0]');
order('index object', function () { E2.getArg(two, converted(0, 1)); }, 'made [conv0]');
order('receiver first', function () { W.Exception.prototype.getArg.call({}, 1, converted(0, 0)); },
    argWho + 'Receiver is not a WebAssembly.Exception []');

// 7: stack.
var stack = Object.getOwnPropertyDescriptor(W.Exception.prototype, 'stack');
is(7, 'accessor', [stack.enumerable, stack.configurable, typeof stack.get].join(), 'true,true,function');
is(7, 'no setter', stack.set, undefined);
is(7, 'undefined', E1.stack, undefined);
throws(7, 'receiver', function () { stack.get.call({}); }, TypeError, 'WebAssembly.Exception.stack(): Receiver is not a WebAssembly.Exception');
var assigned = new W.Exception(T0, []);
assigned.stack = 5;
is(7, 'assignment', assigned.stack, undefined);
is(7, 'traceStack falsy', Object.getOwnPropertyNames(new W.Exception(T0, [], { traceStack: 0 })).join(), '');
var shown = new W.Exception(T0, [], { traceStack: true });
var own = Object.getOwnPropertyDescriptor(shown, 'stack');
is(7, 'own', Object.getOwnPropertyNames(shown).join(), 'stack');
is(7, 'own attributes', [own.enumerable, own.configurable].join(), 'false,true');
is(7, 'own text', typeof shown.stack, 'string');
is(7, 'own first line', String(shown.stack).split('\n')[0], 'Error');

// 8: a throw through WebAssembly keeps the object.
thrower.value = new W.Exception(T1, [3]);
var caught = 'nothing';
try {
	callers.g();
} catch (error) {
	caught = error;
}
is(8, 'same object', caught, thrower.value);
is(8, 'its value', caught.getArg(T1, 0), 3);

// 9: a class that extends Exception, whose prototype its exceptions have.
var Sub = class extends W.Exception {};
var sub = new Sub(T1, [9]);
is(9, 'prototype', Object.getPrototypeOf(sub), Sub.prototype);
is(9, 'works', sub.is(T1) && sub.getArg(T1, 0) === 9, true);

print('DONE');
