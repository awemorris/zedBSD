// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// WebAssembly.Tag and WebAssembly.JSTag, run by "browser --js" with
// BROWSER_WASM=1.  Each check prints "ok GROUP name" or "not ok GROUP name
// why"; the last line is "DONE".  The groups are 1 the names, 2 the class,
// 3 JSTag, 4 what the constructor refuses, 5 what it reads and makes, 6 a tag
// across a module's imports and exports and 7 a class that extends Tag.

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

// The bytes of a module: a section of items, and a module of sections.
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

function sec(id, items) {
	var payload = leb(items.length);
	for (var i = 0; i < items.length; i++)
		payload = payload.concat(items[i]);
	return [id].concat(leb(payload.length), payload);
}

function mod() {
	var bytes = [0, 97, 115, 109, 1, 0, 0, 0];
	for (var i = 0; i < arguments.length; i++)
		bytes = bytes.concat(arguments[i]);
	return new Uint8Array(bytes);
}

// A function type of parameters, with no results.
function ty(parameters) {
	return [0x60].concat(leb(parameters.length), parameters, [0]);
}

var I32 = 0x7f, FUNCREF = 0x70, EXTERNREF = 0x6f;

// The module that imports m.t, a tag of the parameters, and exports it as t.
function reexport(parameters) {
	return mod(sec(1, [ty(parameters)]), sec(2, [[1, 109, 1, 116, 4, 0, 0]]), sec(7, [[1, 116, 4, 0]]));
}

function instance(bytes, tag) {
	return new WebAssembly.Instance(new WebAssembly.Module(bytes), { m: { t: tag } });
}

var W = WebAssembly;
var who = 'WebAssembly.Tag(): ';
var link = 'WebAssembly.Instance(): Import #0 "m" "t": ';

// 1: the names, in order.
var names = Object.getOwnPropertyNames(W);
var from = names.indexOf('Module');
is(1, 'order', names.slice(from, from + 11).join(),
    'Module,Instance,Table,Memory,Global,Tag,JSTag,Exception,CompileError,LinkError,RuntimeError');

// 2: the class.
descriptor(2, 'Tag property', W, 'Tag', true, false, true);
is(2, 'Tag length', W.Tag.length, 1);
is(2, 'Tag name', W.Tag.name, 'Tag');
is(2, 'Tag own names', Object.getOwnPropertyNames(W.Tag).sort().join(), 'length,name,prototype');
is(2, 'prototype names', Object.getOwnPropertyNames(W.Tag.prototype).join(), 'constructor');
is(2, 'prototype chain', Object.getPrototypeOf(W.Tag.prototype), Object.prototype);
is(2, 'toString', String(new W.Tag({ parameters: [] })), '[object WebAssembly.Tag]');
is(2, 'no type', typeof W.Tag.prototype.type, 'undefined');

// 3: JSTag, one tag of whatever a script throws.
var found = Object.getOwnPropertyDescriptor(W, 'JSTag');
is(3, 'attributes', [found.writable, found.enumerable, found.configurable, typeof found.get].join(), 'false,false,true,undefined');
is(3, 'keys', Object.keys(found).join(), 'value,writable,enumerable,configurable');
is(3, 'value', String(found.value), '[object WebAssembly.Tag]');
is(3, 'same', W.JSTag === W.JSTag, true);
is(3, 'instanceof', W.JSTag instanceof W.Tag, true);
is(3, 'prototype', Object.getPrototypeOf(W.JSTag), W.Tag.prototype);

// 4: what the constructor refuses.
throws(4, 'without new', function () { W.Tag({ parameters: [] }); }, TypeError, who + "WebAssembly.Tag must be invoked with 'new'");
throws(4, 'no argument', function () { new W.Tag(); }, TypeError, who + 'Argument 0 must be a tag type');
throws(4, 'a number', function () { new W.Tag(1); }, TypeError, who + 'Argument 0 must be a tag type');
var missing = who + "Argument 0 must be a tag type with 'parameters'";
throws(4, 'no parameters', function () { new W.Tag({}); }, TypeError, missing);
throws(4, 'parameters 1', function () { new W.Tag({ parameters: 1 }); }, TypeError, missing);
throws(4, 'parameters null', function () { new W.Tag({ parameters: null }); }, TypeError, missing);
throws(4, 'parameters a string', function () { new W.Tag({ parameters: 'ab' }); }, TypeError, missing);
var value = who + 'Argument 0 parameter type at index #0 must be a value type';
throws(4, 'bad type', function () { new W.Tag({ parameters: ['x'] }); }, TypeError, value);
throws(4, 'funcref', function () { new W.Tag({ parameters: ['funcref'] }); }, TypeError, value);
throws(4, 'second type', function () { new W.Tag({ parameters: ['i32', 'x'] }); }, TypeError,
    who + 'Argument 0 parameter type at index #1 must be a value type');
var length = who + "Argument 0 contains parameters without 'length'";
throws(4, 'a Set', function () { new W.Tag({ parameters: new Set(['i32']) }); }, TypeError, length);
var refused = [undefined, null, -1, 1.5, NaN, true, '1.0', '01', '', ' 1 ', '0x1', Math.pow(2, 32) - 1, Math.pow(2, 32)];
for (var i = 0; i < refused.length; i++) {
	(function (given) {
		throws(4, 'length ' + JSON.stringify(given) + ' ' + String(given), function () { new W.Tag({ parameters: { length: given, 0: 'i32' } }); },
		    TypeError, length);
	})(refused[i]);
}
throws(4, 'too many', function () { new W.Tag({ parameters: new Array(1001).fill('i32') }); }, TypeError, who + 'Argument 0 contains too many parameters');
throws(4, 'far too many', function () { new W.Tag({ parameters: { length: Math.pow(2, 32) - 2 } }); }, TypeError,
    who + 'Argument 0 contains too many parameters');
throws(4, 'a thrown getter', function () { new W.Tag({ get parameters() { throw new RangeError('mine'); } }); }, RangeError, 'mine');

// 5: what it reads and makes.
var types = ['i32', 'i64', 'f32', 'f64', 'externref', 'anyfunc', 'exnref', 'v128'];
for (var j = 0; j < types.length; j++)
	is(5, types[j], new W.Tag({ parameters: [types[j]] }) instanceof W.Tag, true);
is(5, 'no parameters', new W.Tag({ parameters: [] }) instanceof W.Tag, true);
is(5, '1000 parameters', new W.Tag({ parameters: new Array(1000).fill('i32') }) instanceof W.Tag, true);
is(5, 'array-like', new W.Tag({ parameters: { length: 1, 0: 'i32' } }) instanceof W.Tag, true);
is(5, 'length -0', new W.Tag({ parameters: { length: -0 } }) instanceof W.Tag, true);
is(5, 'length 1n', new W.Tag({ parameters: { length: 1n, 0: 'i32' } }) instanceof W.Tag, true);
var described = function () {};
described.parameters = [];
is(5, 'a function', new W.Tag(described) instanceof W.Tag, true);
var log = [];
var watched = new Proxy(['i32', { toString: function () { log.push('str'); return 'i64'; } }],
    { get: function (target, key) { log.push('get:' + String(key)); return target[key]; } });
new W.Tag({ parameters: watched });
is(5, 'order of reads', log.join(' '), 'get:length get:0 get:1 str');

// 6: a tag across a module's imports and exports.
var one = new W.Tag({ parameters: ['i32'] });
is(6, 'import and export', instance(reexport([I32]), one).exports.t, one);
is(6, 'import JSTag', instance(reexport([EXTERNREF]), W.JSTag).exports.t, W.JSTag);
throws(6, 'other type', function () { instance(reexport([]), one); }, W.LinkError, link + 'imported tag does not match the expected type');
throws(6, 'JSTag as funcref', function () { instance(reexport([FUNCREF]), W.JSTag); }, W.LinkError,
    link + 'imported tag does not match the expected type');
throws(6, 'not a tag', function () { instance(reexport([]), {}); }, W.LinkError, link + 'tag import requires a WebAssembly.Tag');
throws(6, 'a v128 tag', function () { instance(reexport([I32]), new W.Tag({ parameters: ['v128'] })); }, W.LinkError,
    link + 'imported tag does not match the expected type');

// 7: a class that extends Tag, whose prototype its tags have.
var Sub = class extends W.Tag {};
var own = new Sub({ parameters: [] });
is(7, 'prototype', Object.getPrototypeOf(own), Sub.prototype);
is(7, 'a Tag', own instanceof W.Tag, true);
is(7, 'works', new W.Exception(own, []).is(own), true);

print('DONE');
