// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// WebAssembly.compile and WebAssembly.instantiate, run by "browser --js" with
// BROWSER_WASM=1.  Each check prints "ok GROUP name" or "not ok GROUP name
// why"; the last line is "DONE".  One rejection is left to no handler, which
// the program tells once as uncaught.

function report(group, name, passed, why) {
	print((passed ? 'ok ' : 'not ok ') + group + ' ' + name + (passed ? '' : ' -- ' + why));
}

function is(group, name, got, want) {
	var passed = Object.is(got, want);
	report(group, name, passed, passed ? '' : 'got ' + String(got) + ' want ' + String(want));
}

var W = WebAssembly;
var COMPILE = 'WebAssembly.compile(): ';
var INSTANTIATE = 'WebAssembly.instantiate(): ';

// Waits for a promise to reject and checks the class and, when given, the whole message.
function rejects(group, name, promise, type, message) {
	return promise.then(function (value) {
		report(group, name, false, 'resolved with ' + String(value));
	}, function (error) {
		var passed = error instanceof type && (message === undefined || error.message === message);
		report(group, name, passed, 'got ' + String(error && error.name) + ': ' + String(error && error.message));
	});
}

// A module of parts, written as bytes: a type [] -> [] (0) and [] -> [i32] (1).
function section(id, payload) {
	return [id, payload.length].concat(payload);
}

function module(sections) {
	var bytes = [0, 97, 115, 109, 1, 0, 0, 0];
	for (var i = 0; i < sections.length; i++)
		bytes = bytes.concat(sections[i]);
	return new Uint8Array(bytes);
}

var TYPES = section(1, [2, 0x60, 0, 0, 0x60, 0, 1, 0x7f]);
// (import "m" "f" (func (type 0)))
var IMPORT_F = section(2, [1, 1, 109, 1, 102, 0, 0]);
// A function of type 1 that answers 7, exported as "seven".
var SEVEN = [section(3, [1, 1]), section(7, [1, 5, 115, 101, 118, 101, 110, 0, 0]), section(10, [1, 4, 0, 0x41, 7, 0x0b])];

var empty = module([]);
var seven = module([TYPES].concat(SEVEN));
var needs = module([TYPES, IMPORT_F]);
var starts = module([TYPES, IMPORT_F, section(8, [0])]);
var trapping = module([TYPES, section(3, [1, 0]), section(8, [0]), section(10, [1, 3, 0, 0x00, 0x0b])]);
var broken = new Uint8Array([1, 2, 3, 4]);
var badBody = module([TYPES, section(3, [1, 1]), section(10, [1, 2, 0, 0x0b])]);
var outside = module([section(5, [1, 0, 1]), section(11, [1, 0, 0x41, 0xff, 0xff, 3, 0x0b, 2, 1, 2])]);
var huge = module([section(5, [1, 0, 0x81, 0x80, 2])]);

function own(group, name, object, key) {
	var found = Object.getOwnPropertyDescriptor(object, key);
	var passed = found !== undefined && found.writable && found.enumerable && found.configurable;
	report(group, name, passed, found === undefined ? 'no property' : [found.writable, found.enumerable, found.configurable].join());
}

async function main() {
	// 10: the two functions.
	['compile', 'instantiate'].forEach(function (name) {
		own(10, name + ' property', W, name);
		is(10, name + ' length', W[name].length, 1);
		is(10, name + ' name', W[name].name, name);
	});
	var thrown = 'nothing';
	try {
		var none = [W.compile(), W.compile(1), W.instantiate(), W.instantiate(1)];
		is(10, 'promises', none.every(function (p) { return p instanceof Promise; }), true);
		none.forEach(function (p) { p.catch(function () {}); });
	} catch (error) {
		thrown = error.name;
	}
	is(10, 'no throw', thrown, 'nothing');
	is(10, 'this compile', (await W.compile.call(5, seven)) instanceof W.Module, true);
	is(10, 'this instantiate', (await W.instantiate.call(undefined, seven)).instance.exports.seven(), 7);

	// 11 and 12: compile.
	var order = [];
	var promise = W.compile(seven);
	promise.then(function () { order.push('compile'); });
	await Promise.resolve().then(function () { order.push('tick'); });
	is(11, 'decided before it returns', order.join(), 'compile,tick');
	var buffer = new Uint8Array(seven);
	var copied = W.compile(buffer);
	buffer.fill(0);
	var made = await copied;
	is(11, 'copied', new W.Instance(made).exports.seven(), 7);
	is(11, 'module prototype', Object.getPrototypeOf(made), W.Module.prototype);
	is(11, 'array buffer', (await W.compile(seven.buffer.slice(0))) instanceof W.Module, true);
	await rejects(12, 'no bytes argument', W.compile(), TypeError, COMPILE + 'Argument 0 must be a buffer source');
	await rejects(12, 'number', W.compile(1), TypeError, COMPILE + 'Argument 0 must be a buffer source');
	await rejects(12, 'module given', W.compile(made), TypeError, COMPILE + 'Argument 0 must be a buffer source');
	await rejects(12, 'empty', W.compile(new Uint8Array(0)), W.CompileError, COMPILE + 'BufferSource argument is empty');
	await rejects(12, 'magic', W.compile(broken), W.CompileError, COMPILE + 'expected magic word 00 61 73 6d, found 01 02 03 04 @+0');

	// 13 and 14: instantiate's forms and arguments.
	var instance = await W.instantiate(made);
	is(13, 'module form', instance instanceof W.Instance, true);
	is(13, 'module form result', instance.exports.seven(), 7);
	var pair = await W.instantiate(seven);
	is(13, 'plain object', Object.getPrototypeOf(pair), Object.prototype);
	is(13, 'order', Object.keys(pair).join(), 'module,instance');
	own(13, 'module property', pair, 'module');
	own(13, 'instance property', pair, 'instance');
	is(13, 'pair module', pair.module instanceof W.Module, true);
	is(13, 'pair instance', pair.instance.exports.seven(), 7);
	is(13, 'undefined imports', (await W.instantiate(made, undefined)) instanceof W.Instance, true);
	is(13, 'function imports', (await W.instantiate(made, function () {})) instanceof W.Instance, true);
	var argument = 'Argument 0 must be a buffer source or a WebAssembly.Module object';
	await rejects(14, 'no argument', W.instantiate(), TypeError, INSTANTIATE + argument);
	await rejects(14, 'number', W.instantiate(1), TypeError, INSTANTIATE + argument);
	await rejects(14, 'object', W.instantiate({}), TypeError, INSTANTIATE + argument);
	await rejects(14, 'argument 0 first', W.instantiate(1, 1), TypeError, INSTANTIATE + argument);
	await rejects(14, 'bytes and number', W.instantiate(seven, 1), TypeError, INSTANTIATE + 'Argument 1 must be an object');
	await rejects(14, 'module and number', W.instantiate(made, 1), TypeError, INSTANTIATE + 'Argument 1 must be an object');
	await rejects(14, 'module and null', W.instantiate(made, null), TypeError, INSTANTIATE + 'Argument 1 must be an object');
	await rejects(14, 'argument 1 before bytes', W.instantiate(broken, 1), TypeError, INSTANTIATE + 'Argument 1 must be an object');

	// 15: imports of a module given as bytes are read in a microtask.
	var log = [];
	var imports = { get m() { log.push('m'); return { get f() { log.push('f'); return function () { log.push('start'); }; } }; } };
	var asked = W.instantiate(starts, imports);
	is(15, 'nothing read at return', log.join(), '');
	await asked;
	is(15, 'read and started', log.join(), 'm,f,start');
	var wiped = new Uint8Array(starts);
	var waiting = W.instantiate(wiped, { m: { f: function () {} } });
	wiped.fill(0);
	is(15, 'copied', (await waiting).instance instanceof W.Instance, true);

	// 16: imports of a Module are read while it is called, the rest later, and once.
	var startsModule = await W.compile(starts);
	log.length = 0;
	asked = W.instantiate(startsModule, imports);
	is(16, 'read at return', log.join(), 'm,f');
	is(16, 'instance form', (await asked) instanceof W.Instance, true);
	is(16, 'started once', log.join(), 'm,f,start');

	// 17: what is wrong rejects, with the function's name; what a script threw is the reason itself.
	var needsModule = await W.compile(needs);
	await rejects(17, 'no imports', W.instantiate(needs), TypeError, INSTANTIATE + 'Imports argument must be present and must be an object');
	await rejects(17, 'no imports module', W.instantiate(needsModule), TypeError,
	    INSTANTIATE + 'Imports argument must be present and must be an object');
	await rejects(17, 'bad module', W.instantiate(needs, { m: 1 }), TypeError, INSTANTIATE + 'Import #0 "m": module is not an object or function');
	await rejects(17, 'bad module of a Module', W.instantiate(needsModule, { m: 1 }), TypeError,
	    INSTANTIATE + 'Import #0 "m": module is not an object or function');
	await rejects(17, 'link', W.instantiate(needs, { m: { f: 1 } }), W.LinkError,
	    INSTANTIATE + 'Import #0 "m" "f": function import requires a callable');
	await rejects(17, 'link of a Module', W.instantiate(needsModule, { m: { f: 1 } }), W.LinkError,
	    INSTANTIATE + 'Import #0 "m" "f": function import requires a callable');
	await rejects(17, 'compile', W.instantiate(broken), W.CompileError,
	    INSTANTIATE + 'expected magic word 00 61 73 6d, found 01 02 03 04 @+0');
	// The message of a bad function body is that of new Module under this function's name.
	var said = '';
	try {
		new W.Module(badBody);
	} catch (error) {
		said = error.message.slice('WebAssembly.Module(): '.length);
	}
	await rejects(17, 'bad body', W.instantiate(badBody), W.CompileError, INSTANTIATE + said);
	await rejects(12, 'bad body compile', W.compile(badBody), W.CompileError, COMPILE + said);
	await rejects(17, 'data outside', W.instantiate(outside), W.RuntimeError,
	    INSTANTIATE + 'data segment 0 is out of bounds (offset 65535, length 2, memory size 65536)');
	await rejects(17, 'memory', W.instantiate(huge), RangeError, INSTANTIATE + 'Out of memory: Cannot allocate Wasm memory for new instance');
	await rejects(17, 'trap', W.instantiate(trapping), W.RuntimeError, 'unreachable');
	var reason = {};
	await W.instantiate(needs, { m: { get f() { throw reason; } } }).catch(function (error) { is(17, 'getter throws', error, reason); });
	await W.instantiate(needsModule, { get m() { throw reason; } }).catch(function (error) { is(17, 'getter throws of a Module', error, reason); });
	await W.instantiate(starts, { m: { f: function () { throw reason; } } }).catch(function (error) { is(17, 'start throws', error, reason); });
	await W.instantiate(startsModule, { m: { f: function () { throw reason; } } }).catch(function (error) {
		is(17, 'start throws of a Module', error, reason);
	});

	// 18: a then a script replaced is not looked at, and many are settled in their order.
	var original = Promise.prototype.then;
	var replaced = 0;
	Promise.prototype.then = function () { replaced++; };
	var first = W.instantiate(seven);
	var second = W.instantiate(made);
	var third = W.compile(seven);
	var results = [];
	original.call(first, function (value) { results.push(value.instance.exports.seven()); });
	original.call(second, function (value) { results.push(value.exports.seven()); });
	original.call(third, function (value) { results.push(value instanceof W.Module); });
	Promise.prototype.then = original;
	await first;
	await second;
	is(18, 'then replaced', replaced, 0);
	is(18, 'results', results.slice().sort().join(), '7,7,true');
	var settled = [];
	var all = [];
	for (var i = 0; i < 100; i++) {
		(function (n) {
			all.push(W.instantiate(made).then(function () { settled.push(n); }));
		})(i);
	}
	await Promise.all(all);
	is(18, 'a hundred', settled.length, 100);
	is(18, 'in order', settled.every(function (n, at) { return n === at; }), true);
	var inner;
	await W.instantiate(starts, { m: { f: function () { inner = W.instantiate(seven); } } });
	is(18, 'asked by a start', (await inner).instance.exports.seven(), 7);

	// 19: a rejection nobody takes is told once.
	W.instantiate(needs, { m: {} });
	await null;
	await null;
	report(19, 'left', true, '');
	print('DONE');
}

main().catch(function (error) {
	print('not ok main -- ' + error.name + ': ' + error.message);
});
