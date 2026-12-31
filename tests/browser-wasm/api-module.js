// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The WebAssembly object, the Module class, WebAssembly.validate and the error
// classes, run by "browser --js" with BROWSER_WASM=1.  Each check prints
// "ok GROUP name" or "not ok GROUP name why"; the last line is "DONE".

function report(group, name, passed, why) {
	print((passed ? 'ok ' : 'not ok ') + group + ' ' + name + (passed ? '' : ' -- ' + why));
}

function is(group, name, got, want) {
	report(group, name, Object.is(got, want), 'got ' + String(got) + ' want ' + String(want));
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

function text(string) {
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

function module() {
	var bytes = [0, 97, 115, 109, 1, 0, 0, 0];
	for (var i = 0; i < arguments.length; i++)
		bytes = bytes.concat(arguments[i]);
	return new Uint8Array(bytes);
}

var W = WebAssembly;
var empty = module();

// A module that imports one of each kind and exports one of each, in another order; the name of the global is not ASCII.
var full = module(
	section(1, list([[0x60, 0, 0]])),
	section(2, list([
		text('m').concat(text('f'), [0, 0]),
		text('m').concat(text('t'), [1, 0x70, 0, 1]),
		text('n').concat(text('mem'), [2, 0, 1]),
		text('m').concat([2, 0xc3, 0xa9], [3, 0x7f, 0])
	])),
	section(7, list([
		[2, 0xc3, 0xa9, 3, 0],
		text('func').concat([0, 0]),
		text('table').concat([1, 0]),
		text('memory').concat([2, 0])
	]))
);

// The WebAssembly object.
(function () {
	descriptor(2, 'the global property', globalThis, 'WebAssembly', true, false, true);
	is(3, 'the same object each time', WebAssembly, WebAssembly);
	is(4, 'its prototype', Object.getPrototypeOf(W), Object.prototype);
	is(4, 'its tag', String(W), '[object WebAssembly]');
	descriptor(4, 'the tag', W, Symbol.toStringTag, false, false, true);
	['Module', 'Table', 'Global', 'CompileError', 'LinkError', 'RuntimeError'].forEach(function (name) {
		descriptor(5, name, W, name, true, false, true);
	});
	is(5, 'the order of the namespace', Object.getOwnPropertyNames(W).join(),
	    'compile,validate,instantiate,Module,Instance,Table,Memory,Global,Tag,JSTag,Exception,CompileError,LinkError,RuntimeError');
	descriptor(6, 'validate', W, 'validate', true, true, true);
	is(6, 'validate.length', W.validate.length, 1);
	['exports', 'imports', 'customSections'].forEach(function (name) {
		descriptor(7, name, W.Module, name, true, true, true);
	});
	is(7, 'exports.length', W.Module.exports.length, 1);
	is(7, 'imports.length', W.Module.imports.length, 1);
	is(7, 'customSections.length', W.Module.customSections.length, 2);
	is(8, 'Module.length', W.Module.length, 1);
	is(8, 'Module.name', W.Module.name, 'Module');
	descriptor(8, 'Module.prototype', W.Module, 'prototype', false, false, false);
	is(8, 'its constructor', W.Module.prototype.constructor, W.Module);
	is(8, 'its tag', W.Module.prototype[Symbol.toStringTag], 'WebAssembly.Module');
	descriptor(8, 'the tag', W.Module.prototype, Symbol.toStringTag, false, false, true);
	is(8, 'an instance', Object.prototype.toString.call(new W.Module(empty)), '[object WebAssembly.Module]');
})();

// The bytes a Module takes.
(function () {
	var bytes = module(section(0, text('a').concat([1, 2, 3])));
	var padded = new Uint8Array(bytes.length + 8);
	padded.set(bytes, 4);
	var sources = [
		['ArrayBuffer', bytes.slice().buffer],
		['typed array', bytes.slice()],
		['DataView', new DataView(bytes.slice().buffer)],
		['a view of a part', padded.subarray(4, 4 + bytes.length)],
		['a DataView of a part', new DataView(padded.buffer, 4, bytes.length)]
	];
	sources.forEach(function (source) {
		var found = W.Module.customSections(new W.Module(source[1]), 'a');
		is(9, source[0], new Uint8Array(found[0]).join(), '1,2,3');
	});

	var mutable = bytes.slice();
	var made = new W.Module(mutable);
	mutable.fill(0);
	is(9, 'written over afterwards', new Uint8Array(W.Module.customSections(made, 'a')[0]).join(), '1,2,3');

	var moved = bytes.slice();
	var other = new W.Module(moved.buffer);
	moved.buffer.transfer();
	is(9, 'detached afterwards', new Uint8Array(W.Module.customSections(other, 'a')[0]).join(), '1,2,3');
})();

// Bytes that are no module.
(function () {
	var bad = new Uint8Array([0, 97, 115, 109, 2, 0, 0, 0]);
	var message;
	try {
		new W.Module(bad);
	} catch (error) {
		message = error.message;
		is(10, 'a CompileError', error instanceof W.CompileError, true);
		is(10, 'its name', error.name, 'CompileError');
		is(10, 'no own name', Object.prototype.hasOwnProperty.call(error, 'name'), false);
		is(10, 'the head of the message', message.indexOf('WebAssembly.Module(): '), 0);
		is(10, 'the place', / @\+\d+$/.test(message), true);
	}
	is(10, 'was thrown', message !== undefined, true);

	// A function of no result where one of i32 is declared.
	var body = module(section(1, list([[0x60, 0, 1, 0x7f]])), section(3, list([[0]])), section(10, list([[2, 0, 0x0b]])));
	throws(10, 'a function that does not check', function () { new W.Module(body); }, W.CompileError);
	try {
		new W.Module(body);
	} catch (error) {
		is(10, 'which function', error.message.indexOf('WebAssembly.Module(): Compiling function #0 failed: '), 0);
	}
	var second = module(section(1, list([[0x60, 0, 1, 0x7f]])), section(2, list([text('m').concat(text('f'), [0, 0])])),
	    section(3, list([[0]])), section(10, list([[2, 0, 0x0b]])));
	try {
		new W.Module(second);
	} catch (error) {
		is(10, 'imports are counted', error.message.indexOf('WebAssembly.Module(): Compiling function #1 failed: '), 0);
	}

	// Fewer bytes than the header.
	throws(10, 'no magic', function () { new W.Module(new Uint8Array([0, 97, 115])); }, W.CompileError,
	    'WebAssembly.Module(): expected 4 bytes, fell off end @+0');
	throws(10, 'no version', function () { new W.Module(new Uint8Array([0, 97, 115, 109, 1])); }, W.CompileError,
	    'WebAssembly.Module(): expected 4 bytes, fell off end @+4');

	throws(10, 'a table past the limit', function () { new W.Module(module(section(4, list([[0x70, 0].concat(leb(10000001))])))); }, W.CompileError);
	try {
		new W.Module(module(section(4, list([[0x70, 0].concat(leb(10000001))]))));
	} catch (error) {
		is(10, 'the text of the table limit', error.message.indexOf('WebAssembly.Module(): initial table size (10000001 elements) is larger than implementation limit (10000000 elements) @+'), 0);
	}
	try {
		new W.Module(module(section(5, list([[0].concat(leb(65537))]))));
	} catch (error) {
		is(10, 'the text of the memory limit', error.message.indexOf('WebAssembly.Module(): initial memory size (65537 pages) is larger than implementation limit (65536 pages) @+'), 0);
	}

	var none = 'WebAssembly.Module(): BufferSource argument is empty';
	throws(11, 'an empty view', function () { new W.Module(new Uint8Array()); }, W.CompileError, none);
	throws(11, 'an empty buffer', function () { new W.Module(new ArrayBuffer(0)); }, W.CompileError, none);
	var detached = new Uint8Array(8);
	detached.buffer.transfer();
	throws(11, 'a detached buffer', function () { new W.Module(detached.buffer); }, W.CompileError, none);
	throws(11, 'a view of a detached buffer', function () { new W.Module(detached); }, W.CompileError, none);

	var wrong = 'WebAssembly.Module(): Argument 0 must be a buffer source';
	[undefined, null, 1, 'x', [], {}].forEach(function (value) {
		throws(12, String(value), function () { new W.Module(value); }, TypeError, wrong);
	});
	throws(12, 'no argument', function () { new W.Module(); }, TypeError, wrong);
	throws(13, 'without new', function () { W.Module(empty); }, TypeError, 'WebAssembly.Module(): WebAssembly.Module must be invoked with \'new\'');
})();

// Classes that extend Module.
(function () {
	class Child extends W.Module {}
	var made = new Child(empty);
	is(14, 'instanceof', made instanceof Child && made instanceof W.Module, true);
	is(14, 'its prototype', Object.getPrototypeOf(made), Child.prototype);
	is(14, 'exports of it', W.Module.exports(made).length, 0);

	var reads = 0;
	var proto = { marked: true };
	var target = function () {}.bind(null);
	Object.defineProperty(target, 'prototype', { get: function () { reads++; return proto; }, configurable: true });
	var other = Reflect.construct(W.Module, [empty], target);
	is(14, 'the prototype of new.target', Object.getPrototypeOf(other), proto);
	is(14, 'read once', reads, 1);
	throws(14, 'a wrong argument', function () { Reflect.construct(W.Module, [1], target); }, TypeError);
	throws(14, 'bytes that are no module', function () { Reflect.construct(W.Module, [new Uint8Array(8)], target); }, W.CompileError);
	is(14, 'not read for those', reads, 1);

	Object.defineProperty(target, 'prototype', { get: function () { return 1; }, configurable: true });
	is(14, 'a prototype that is no object', Object.getPrototypeOf(Reflect.construct(W.Module, [empty], target)), W.Module.prototype);
})();

// A module too large.
(function () {
	var large = new Uint8Array(67108865);
	var message = 'WebAssembly.Module(): buffer source exceeds maximum size of 67108864 (is 67108865)';
	throws(15, 'by one byte', function () { new W.Module(large); }, RangeError, message);
	throws(15, 'by validate', function () { W.validate(large); }, RangeError, 'WebAssembly.validate(): buffer source exceeds maximum size of 67108864 (is 67108865)');
})();

// What a module exports and imports.
(function () {
	var made = new W.Module(full);
	var exported = W.Module.exports(made);
	is(16, 'an array', Array.isArray(exported), true);
	is(16, 'in the module\'s order', exported.map(function (e) { return e.name + ':' + e.kind; }).join(), 'é:global,func:function,table:table,memory:memory');
	is(16, 'the members', Object.keys(exported[0]).join(), 'name,kind');
	is(16, 'a plain object', Object.getPrototypeOf(exported[0]), Object.prototype);
	descriptor(16, 'a member', exported[0], 'kind', true, true, true);
	is(16, 'a new array each time', W.Module.exports(made) === exported, false);
	is(16, 'new objects each time', W.Module.exports(made)[0] === exported[0], false);
	is(16, 'none', W.Module.exports(new W.Module(empty)).length, 0);

	var imported = W.Module.imports(made);
	is(17, 'in the module\'s order', imported.map(function (e) { return e.module + '.' + e.name + ':' + e.kind; }).join(), 'm.f:function,m.t:table,n.mem:memory,m.é:global');
	is(17, 'the members', Object.keys(imported[0]).join(), 'module,name,kind');
	is(17, 'none', W.Module.imports(new W.Module(empty)).length, 0);
})();

// A module's tags, imported and defined.
(function () {
	var tagged = module(
		section(1, list([[0x60, 1, 0x7f, 0]])),
		section(2, list([text('m').concat(text('t'), [4, 0, 0])])),
		section(13, list([[0, 0]])),
		section(7, list([text('t').concat([4, 0]), text('u').concat([4, 1])]))
	);
	var made = new W.Module(tagged);
	is(16, 'tags', W.Module.exports(made).map(function (e) { return e.name + ':' + e.kind; }).join(), 't:tag,u:tag');
	is(17, 'a tag imported', JSON.stringify(W.Module.imports(made)), '[{"module":"m","name":"t","kind":"tag"}]');
	is(20, 'a module of tags', W.validate(tagged), true);
	var result = module(section(1, list([[0x60, 0, 1, 0x7f]])), section(13, list([[0, 0]])));
	is(20, 'a tag of a type with a result', W.validate(result), false);
	throws(20, 'compiled, a tag of a type with a result', function () { new W.Module(result); }, W.CompileError);
})();

// Custom sections.
(function () {
	var bytes = module(
		section(0, text('name').concat([1, 2])),
		section(0, text('other').concat([9])),
		section(0, text('name').concat([3, 4, 5])),
		section(0, text('').concat([6])),
		section(0, [3, 0xef, 0xbf, 0xbd, 7])
	);
	var made = new W.Module(bytes);
	var found = W.Module.customSections(made, 'name');
	is(18, 'both of the name', found.map(function (b) { return new Uint8Array(b).join(); }).join('|'), '1,2|3,4,5');
	is(18, 'ArrayBuffers', found[0] instanceof ArrayBuffer, true);
	new Uint8Array(found[0])[0] = 100;
	is(18, 'a copy each time', new Uint8Array(W.Module.customSections(made, 'name')[0])[0], 1);
	is(18, 'none of the name', W.Module.customSections(made, 'missing').length, 0);
	is(18, 'an empty name', new Uint8Array(W.Module.customSections(made, '')[0]).join(), '6');
	is(18, 'the name through toString', W.Module.customSections(made, { toString: function () { return 'other'; } }).length, 1);
	is(18, 'a surrogate alone is not the replacement character', W.Module.customSections(made, '\ud800').length, 0);
	is(18, 'the replacement character', W.Module.customSections(made, '\ufffd').length, 1);
	var required = 'WebAssembly.Module.customSections(): Argument 1 is required';
	throws(18, 'no name', function () { W.Module.customSections(made); }, TypeError, required);
	throws(18, 'an undefined name', function () { W.Module.customSections(made, undefined); }, TypeError, required);
	throws(18, 'a symbol', function () { W.Module.customSections(made, Symbol()); }, TypeError);
	throws(18, 'argument 0 first', function () { W.Module.customSections({}); }, TypeError, 'WebAssembly.Module.customSections(): Argument 0 must be a WebAssembly.Module');

	['exports', 'imports', 'customSections'].forEach(function (name) {
		var message = 'WebAssembly.Module.' + name + '(): Argument 0 must be a WebAssembly.Module';
		[undefined, {}, 1, empty, W.Module.prototype].forEach(function (value) {
			throws(19, name, function () { W.Module[name](value, 'x'); }, TypeError, message);
		});
		throws(19, name + ' without arguments', function () { W.Module[name](); }, TypeError, message);
	});
})();

// validate.
(function () {
	is(20, 'a module', W.validate(empty), true);
	is(20, 'a module of each kind', W.validate(full), true);
	is(20, 'a DataView', W.validate(new DataView(empty.buffer)), true);
	is(20, 'bytes that are no module', W.validate(new Uint8Array(3)), false);
	is(20, 'empty', W.validate(new Uint8Array()), false);
	is(20, 'a table past the limit', W.validate(module(section(4, list([[0x70, 0].concat(leb(10000001))])))), false);
	var wrong = 'WebAssembly.validate(): Argument 0 must be a buffer source';
	throws(20, 'no argument', function () { W.validate(); }, TypeError, wrong);
	throws(20, 'a number', function () { W.validate(1); }, TypeError, wrong);
})();

// The error classes.
(function () {
	['CompileError', 'LinkError', 'RuntimeError'].forEach(function (name) {
		var Kind = W[name];
		is(21, name + ' inherits Error', Object.getPrototypeOf(Kind), Error);
		is(21, name + ' prototype inherits Error.prototype', Object.getPrototypeOf(Kind.prototype), Error.prototype);
		is(21, name + ' length', Kind.length, 1);
		is(21, name + ' name', Kind.prototype.name, name);
		is(21, name + ' message', Kind.prototype.message, '');
		is(21, name + ' constructor', Kind.prototype.constructor, Kind);
		is(21, name + ' no tag', Symbol.toStringTag in Kind.prototype, false);
		var made = new Kind('text', { cause: 'why' });
		is(21, name + ' instance', made instanceof Kind && made instanceof Error, true);
		is(21, name + ' cause', made.cause, 'why');
		is(21, name + ' own message', made.message, 'text');
		is(21, name + ' own stack', Object.prototype.hasOwnProperty.call(made, 'stack'), true);
		is(21, name + ' stack head', made.stack.split('\n')[0], name + ': text');
		is(21, name + ' without new', Kind('x') instanceof Kind, true);
		is(21, name + ' as a string', String(made), name + ': text');
		is(21, name + ' class of objects', Object.prototype.toString.call(made), '[object Error]');
	});
})();

print('DONE');
