// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// WebAssembly.Memory and memory.buffer, run by "browser --js" with
// BROWSER_WASM=1.  Each check prints "ok GROUP name" or "not ok GROUP name
// why"; the last line is "DONE".  The groups 1 to 19 are the rules of the
// constructor, grow and buffer; "share", "stale", "convert", "outlive",
// "large" and "many" are what a page does with the bytes.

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

var I32 = 0x7f;
var FUNC = 0, MEMORY = 2;

// A module of parts: types [[params, results]], imports [[module, name, kind, desc]], funcs [[type, code]],
// memory [minimum] or [minimum, maximum], exports [[name, kind, index]].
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
	if (parts.memory) {
		var limits = [0].concat(leb(parts.memory[0]));
		if (parts.memory.length > 1)
			limits = [1].concat(leb(parts.memory[0]), leb(parts.memory[1]));
		bytes = bytes.concat(section(5, list([limits])));
	}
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
var HEAD = 'WebAssembly.Memory(): ';
var GROW = 'WebAssembly.Memory.grow(): ';
var PAGE = 65536;

function make(descriptorObject) {
	return new W.Memory(descriptorObject);
}

function bytes(memory) {
	return new Uint8Array(memory.buffer);
}

// 1: without new, and the shape of the class.
descriptor(1, 'Memory', W, 'Memory', true, false, true);
is(1, 'length', W.Memory.length, 1);
is(1, 'name', W.Memory.name, 'Memory');
is(1, 'names', Object.getOwnPropertyNames(W.Memory.prototype).join(), 'constructor,grow,buffer');
descriptor(1, 'grow', W.Memory.prototype, 'grow', true, true, true);
is(1, 'grow length', W.Memory.prototype.grow.length, 1);
var buffered = Object.getOwnPropertyDescriptor(W.Memory.prototype, 'buffer');
report(1, 'buffer', buffered.enumerable && buffered.configurable && buffered.set === undefined, 'not an enumerable getter');
is(1, 'tag', W.Memory.prototype[Symbol.toStringTag], 'WebAssembly.Memory');
is(1, 'to string', String(make({ initial: 0 })), '[object WebAssembly.Memory]');
is(1, 'the order of the namespace', Object.getOwnPropertyNames(W).join(),
    'compile,validate,instantiate,Module,Instance,Table,Memory,Global,Tag,JSTag,Exception,CompileError,LinkError,RuntimeError');
throws(1, 'no new', function () { W.Memory({ initial: 1 }); }, TypeError, HEAD + "WebAssembly.Memory must be invoked with 'new'");

// 2: the argument is an object.
[[], [1], [null], ['x'], [undefined], [true]].forEach(function (args, i) {
	throws(2, 'not an object ' + i, function () { Reflect.construct(W.Memory, args); }, TypeError, HEAD + 'Argument 0 must be a memory descriptor');
});
var functionDescriptor = function () {};
functionDescriptor.initial = 1;
is(2, 'a function', make(functionDescriptor).buffer.byteLength, PAGE);

// 3: the order the members are read and converted in, and in is not used.
var log = [];
var read = {
	get address() { log.push('get address'); return undefined; },
	get initial() { log.push('get initial'); return { valueOf: function () { log.push('initial value'); return 1; } }; },
	get maximum() { log.push('get maximum'); return { valueOf: function () { log.push('maximum value'); return 2; } }; },
	get shared() { log.push('get shared'); return false; },
	get minimum() { log.push('get minimum'); return 1; }
};
make(new Proxy(read, { has: function () { log.push('has'); return true; } }));
is(3, 'order', log.join(), 'get address,get initial,initial value,get maximum,maximum value,get shared');
log = [];
throws(3, 'initial stops', function () {
	make({ get initial() { log.push('initial'); return -1; }, get maximum() { log.push('maximum'); return 1; } });
}, TypeError);
is(3, 'maximum not read', log.join(), 'initial');

// 4: address.
is(4, 'i32', make({ address: 'i32', initial: 1 }).buffer.byteLength, PAGE);
is(4, 'undefined', make({ address: undefined, initial: 1 }).buffer.byteLength, PAGE);
throws(4, 'i64', function () { make({ address: 'i64', initial: 1 }); }, TypeError, HEAD + "Unknown address type 'i64'; pass 'i32'");
throws(4, 'other', function () { make({ address: 'x', initial: 1 }); }, TypeError, HEAD + "Unknown address type 'x'; pass 'i32'");
throws(4, 'long', function () { make({ address: 'abcdefghijklmnopqrstuvwxyz0123456789', initial: 1 }); }, TypeError,
    HEAD + "Unknown address type 'abcdefghijklmnopqrstuvwxyz012345'; pass 'i32'");
throws(4, 'not ASCII', function () { make({ address: '\u00e9', initial: 1 }); }, TypeError, HEAD + "Unknown address type '??'; pass 'i32'");
throws(4, 'a number', function () { make({ address: 1, initial: 1 }); }, TypeError, HEAD + "Unknown address type '1'; pass 'i32'");
throws(4, 'a symbol', function () { make({ address: Symbol(), initial: 1 }); }, TypeError);

// 5: initial is required; minimum is not looked at.
throws(5, 'missing', function () { make({}); }, TypeError, HEAD + "Property 'initial' is required");
throws(5, 'undefined', function () { make({ initial: undefined }); }, TypeError, HEAD + "Property 'initial' is required");
throws(5, 'minimum', function () { make({ minimum: 1 }); }, TypeError, HEAD + "Property 'initial' is required");
is(5, 'both', make({ initial: 1, minimum: 5 }).buffer.byteLength, PAGE);

// 6: the conversion of initial and maximum.
var valid = "Property 'initial' must be convertible to a valid number";
[NaN, Infinity, -Infinity].forEach(function (value) {
	throws(6, 'initial ' + value, function () { make({ initial: value }); }, TypeError, HEAD + valid);
});
throws(6, 'negative', function () { make({ initial: -1 }); }, TypeError, HEAD + "Property 'initial' must be non-negative");
throws(6, 'too large for a long', function () { make({ initial: 4294967296 }); }, TypeError,
    HEAD + "Property 'initial' must be in the unsigned long range");
is(6, 'rounded', make({ initial: 1.9 }).buffer.byteLength, PAGE);
is(6, 'null', make({ initial: null }).buffer.byteLength, 0);
is(6, 'minus a half', make({ initial: -0.5 }).buffer.byteLength, 0);
is(6, 'a string', make({ initial: '2' }).buffer.byteLength, 2 * PAGE);
throws(6, 'bigint', function () { make({ initial: 1n }); }, TypeError);
throws(6, 'symbol', function () { make({ initial: Symbol() }); }, TypeError);
throws(6, 'maximum negative', function () { make({ initial: 0, maximum: -1 }); }, TypeError,
    HEAD + "Property 'maximum' must be non-negative");
throws(6, 'maximum not a number', function () { make({ initial: 0, maximum: {} }); }, TypeError,
    HEAD + "Property 'maximum' must be convertible to a valid number");
is(6, 'maximum undefined', make({ initial: 1, maximum: undefined }).grow(2), 1);
throws(6, 'maximum null', function () { make({ initial: 0, maximum: null }).grow(1); }, RangeError, GROW + 'Maximum memory size exceeded');

// 7: the bounds.
throws(7, 'initial', function () { make({ initial: 65537 }); }, RangeError,
    HEAD + "Property 'initial': value 65537 is above the upper bound 65536");
throws(7, 'maximum', function () { make({ initial: 0, maximum: 65537 }); }, RangeError,
    HEAD + "Property 'maximum': value 65537 is above the upper bound 65536");
is(7, 'maximum at the bound', make({ initial: 0, maximum: 65536 }).buffer.byteLength, 0);

// 8: maximum below initial.
throws(8, 'below', function () { make({ initial: 10, maximum: 9 }); }, RangeError,
    HEAD + "Property 'maximum': value 9 is below the lower bound 10");
is(8, 'equal', make({ initial: 10, maximum: 10 }).buffer.byteLength, 10 * PAGE);

// 9: shared.
throws(9, 'no maximum', function () { make({ initial: 1, shared: true }); }, TypeError,
    HEAD + 'If shared is true, maximum property should be defined.');
throws(9, 'with maximum', function () { make({ initial: 1, maximum: 2, shared: 1 }); }, TypeError, HEAD + 'shared memories are not supported');
is(9, 'false', make({ initial: 1, shared: false }).buffer.byteLength, PAGE);

// 10: the prototype of new.target, read after the descriptor.
class Child extends W.Memory {}
var child = new Child({ initial: 1 });
report(10, 'subclass', child instanceof Child && child instanceof W.Memory && child.buffer.byteLength === PAGE, 'not a subclass instance');
var newTarget = function () {};
newTarget.prototype = 3;
is(10, 'not an object', Object.getPrototypeOf(Reflect.construct(W.Memory, [{ initial: 0 }], newTarget)), W.Memory.prototype);
log = [];
var target = new Proxy(function () {}, { get: function (t, key) { if (key === 'prototype') log.push('prototype'); return t[key]; } });
Reflect.construct(W.Memory, [{ get initial() { log.push('initial'); return 0; } }], target);
is(10, 'order', log.join(), 'initial,prototype');

// 11: what cannot be made.
throws(11, 'too many pages', function () { make({ initial: 32769 }); }, RangeError, HEAD + 'could not allocate memory');

// 12: grow of something else, before the argument.
log = [];
throws(12, 'receiver', function () {
	W.Memory.prototype.grow.call({}, { valueOf: function () { log.push('converted'); return 1; } });
}, TypeError, GROW + 'Receiver is not a WebAssembly.Memory');
is(12, 'argument untouched', log.length, 0);
throws(12, 'the prototype', function () { W.Memory.prototype.grow(1); }, TypeError, GROW + 'Receiver is not a WebAssembly.Memory');

// 13: the conversion of delta.
var one = make({ initial: 1 });
throws(13, 'none', function () { one.grow(); }, TypeError, GROW + 'Argument 0 must be convertible to a valid number');
throws(13, 'NaN', function () { one.grow(NaN); }, TypeError, GROW + 'Argument 0 must be convertible to a valid number');
throws(13, 'negative', function () { one.grow(-1); }, TypeError, GROW + 'Argument 0 must be non-negative');
throws(13, 'too large', function () { one.grow(Math.pow(2, 32)); }, TypeError, GROW + 'Argument 0 must be in the unsigned long range');
is(13, 'rounded', one.grow(1.5), 1);
is(13, 'grown', one.buffer.byteLength, 2 * PAGE);

// 14: beyond the maximum, and beyond what can be had; nothing changes.
var limited = make({ initial: 1, maximum: 2 });
var kept = limited.buffer;
throws(14, 'declared', function () { limited.grow(5); }, RangeError, GROW + 'Maximum memory size exceeded');
is(14, 'the same buffer', limited.buffer, kept);
is(14, 'its size', kept.byteLength, PAGE);
var free = make({ initial: 0 });
var freeBuffer = free.buffer;
throws(14, 'unable', function () { free.grow(65536); }, RangeError, GROW + 'Unable to grow instance memory');
throws(14, 'above all', function () { free.grow(65537); }, RangeError, GROW + 'Maximum memory size exceeded');
is(14, 'kept', free.buffer, freeBuffer);

// 15: success answers the pages before; growing by nothing detaches too.
var growing = make({ initial: 1 });
var first = growing.buffer;
is(15, 'by nothing', growing.grow(0), 1);
is(15, 'the old one detached', first.detached, true);
is(15, 'the old one empty', first.byteLength, 0);
var second = growing.buffer;
report(15, 'a new one', second !== first && second.byteLength === PAGE, 'the old buffer came back');
is(15, 'by two', growing.grow(2), 1);
is(15, 'the second detached', second.detached, true);
is(15, 'its size', growing.buffer.byteLength, 3 * PAGE);
var own = instance({
	types: [[[], [I32]]],
	funcs: [[0, [0x41, 0, 0x40, 0]], [0, [0x41, 1, 0x40, 0]]],
	memory: [1, 1],
	exports: [['zero', FUNC, 0], ['one', FUNC, 1], ['memory', MEMORY, 0]]
}).exports;
var inside = own.memory.buffer;
is(15, 'Wasm refused', own.one(), -1);
is(15, 'a refusal keeps it', own.memory.buffer, inside);
is(15, 'Wasm by nothing', own.zero(), 1);
is(15, 'Wasm detaches', inside.detached, true);
report(15, 'Wasm new one', own.memory.buffer !== inside, 'the old buffer came back');

// 16: buffer of something else.
var getter = Object.getOwnPropertyDescriptor(W.Memory.prototype, 'buffer').get;
throws(16, 'receiver', function () { getter.call({}); }, TypeError, 'WebAssembly.Memory.buffer: Receiver is not a WebAssembly.Memory');
throws(16, 'the prototype', function () { return W.Memory.prototype.buffer; }, TypeError,
    'WebAssembly.Memory.buffer: Receiver is not a WebAssembly.Memory');

// 17: one buffer of all the bytes until it grows.
var whole = make({ initial: 2 });
var held = whole.buffer;
is(17, 'the same object', whole.buffer, held);
is(17, 'an ArrayBuffer', held instanceof ArrayBuffer, true);
is(17, 'its size', held.byteLength, 2 * PAGE);
is(17, 'fixed', held.resizable, false);
is(17, 'not frozen', Object.isFrozen(held), false);
held.own = 1;
is(17, 'a property', whole.buffer.own, 1);
var none = make({ initial: 0, maximum: 0 });
is(17, 'no page at all', none.buffer.byteLength, 0);
is(17, 'the same empty one', none.buffer, none.buffer);

// 18: a script cannot take it away.
var cannot = 'ArrayBuffer is not detachable and could not be cloned.';
throws(18, 'transfer', function () { held.transfer(); }, TypeError, cannot);
throws(18, 'transferToFixedLength', function () { held.transferToFixedLength(); }, TypeError, cannot);
throws(18, 'transfer with a length', function () { held.transfer(10); }, TypeError, cannot);
is(18, 'kept', held.byteLength, 2 * PAGE);
is(18, 'not detached', held.detached, false);

// 19: it is copied like any other when it is only read.
is(19, 'slice', new Uint8Array(held.slice(0, 2)).length, 2);

// share: Wasm and JavaScript read and write the same bytes.
var reads = [0x20, 0, 0x2d, 0, 0];
var writes = [0x20, 0, 0x20, 1, 0x3a, 0, 0];
var accessors = [[[I32], [I32]], [[I32, I32], []]];
var exporting = instance({
	types: accessors,
	funcs: [[0, reads], [1, writes]],
	memory: [1],
	exports: [['memory', MEMORY, 0], ['load', FUNC, 0], ['store', FUNC, 1]]
}).exports;
var view = bytes(exporting.memory);
view[100] = 42;
is('share', 'JavaScript to Wasm', exporting.load(100), 42);
exporting.store(101, 7);
is('share', 'Wasm to JavaScript', view[101], 7);
var given = make({ initial: 1 });
var importing = instance({
	types: accessors,
	imports: [['m', 'memory', MEMORY, [0, 1]]],
	funcs: [[0, reads], [1, writes]],
	exports: [['load', FUNC, 0], ['store', FUNC, 1], ['m', MEMORY, 0]]
}, { m: { memory: given } }).exports;
is('share', 'the same object', importing.m, given);
bytes(given)[3] = 9;
is('share', 'an imported memory', importing.load(3), 9);
importing.store(4, 8);
is('share', 'and back', bytes(given)[4], 8);
var twice = instance({
	types: accessors,
	imports: [['m', 'memory', MEMORY, [0, 1]]],
	funcs: [[0, reads], [1, writes]],
	exports: [['memory', MEMORY, 0]]
}, { m: { memory: exporting.memory } }).exports;
is('share', 'an exported memory imported', twice.memory, exporting.memory);

// stale: a growth during a call leaves no way to the old buffer.
function stale(how) {
	var made;
	var old;
	var module = {
		types: [[[], []], [[], [I32]]],
		imports: [['env', 'f', FUNC, [0]]],
		funcs: [
			// run: calls f, then loads from the second page.
			[1, [0x10, 0, 0x41, 0x80, 0x80, 0x04, 0x2d, 0, 0]],
			// grow: memory.grow of one page.
			[1, [0x41, 1, 0x40, 0]]
		],
		memory: [1],
		exports: [['memory', MEMORY, 0], ['run', FUNC, 1], ['grow', FUNC, 2]]
	};
	made = instance(module, { env: { f: function () {
		old = bytes(made.memory);
		old[5] = 33;
		if (how === 'script')
			made.memory.grow(1);
		else
			made.grow();
	} } }).exports;
	is('stale', how + ' load of the new page', made.run(), 0);
	is('stale', how + ' old view empty', old.length, 0);
	is('stale', how + ' old read', old[5], undefined);
	old[5] = 66;
	is('stale', how + ' old write', bytes(made.memory)[5], 33);
	is('stale', how + ' new size', made.memory.buffer.byteLength, 2 * PAGE);
}
stale('script');
stale('wasm');

// convert: a conversion that grows the memory while a method of a view runs.
function converted(name, run) {
	var memory = make({ initial: 1 });
	var start = bytes(memory);
	start[0] = 7;
	var grow = function (value) { return { valueOf: function () { memory.grow(1); return value; } }; };
	try {
		run(start, memory, grow);
	} catch (error) {
		report('convert', name + ' refused', error instanceof TypeError || error instanceof RangeError, String(error));
	}
	is('convert', name + ' detached', start.length, 0);
	is('convert', name + ' bytes kept', bytes(memory)[0], 7);
	is('convert', name + ' size', memory.buffer.byteLength, 2 * PAGE);
}
converted('fill', function (start, memory, grow) { start.fill(grow(1)); });
converted('fill from', function (start, memory, grow) { start.fill(1, grow(0)); });
converted('set', function (start, memory, grow) { start.set({ length: 1, 0: grow(1) }); });
converted('copyWithin', function (start, memory, grow) { start.copyWithin(1, grow(0)); });
converted('slice', function (start, memory, grow) { start.slice(grow(0)); });
converted('subarray', function (start, memory, grow) { start.subarray(grow(0)); });
converted('DataView offset', function (start, memory, grow) { new DataView(start.buffer).setInt32(grow(0), 1); });
converted('DataView value', function (start, memory, grow) { new DataView(start.buffer).setInt32(0, grow(1)); });
converted('Atomics index', function (start, memory, grow) { Atomics.store(start, grow(0), 1); });
converted('Atomics value', function (start, memory, grow) { Atomics.store(start, 0, grow(1)); });
converted('sort', function (start, memory, grow) {
	var grown = false;
	start.sort(function (a, b) {
		if (!grown) {
			grown = true;
			memory.grow(1);
		}
		return a - b;
	});
});
converted('indexOf', function (start, memory, grow) { start.indexOf(0, grow(0)); });

// outlive: the buffer alone keeps the bytes after its memory and instance are gone.
function onlyBuffer() {
	var memory = make({ initial: 1 });
	var buffer = memory.buffer;
	new Uint8Array(buffer)[PAGE - 1] = 91;
	return buffer;
}
function onlyBufferOfInstance() {
	var made = instance({ memory: [1], exports: [['memory', MEMORY, 0]] }).exports;
	var buffer = made.memory.buffer;
	new Uint8Array(buffer)[123] = 45;
	return buffer;
}
var alone = onlyBuffer();
var ofInstance = onlyBufferOfInstance();
for (var round = 0; round < 300; round++) {
	var other = make({ initial: 16 });
	new Uint8Array(other.buffer)[0] = round;
	var junk = [];
	for (var j = 0; j < 100; j++)
		junk.push({ round: round, text: 'x' + j });
}
is('outlive', 'size', alone.byteLength, PAGE);
is('outlive', 'bytes', new Uint8Array(alone)[PAGE - 1], 91);
is('outlive', 'size of an instance memory', ofInstance.byteLength, PAGE);
is('outlive', 'bytes of an instance memory', new Uint8Array(ofInstance)[123], 45);

// large: 2 GiB of bytes.
(function () {
	var memory;
	try {
		memory = make({ initial: 32768 });
	} catch (error) {
		print('SKIP large ' + error.message);
		return;
	}
	var buffer = memory.buffer;
	is('large', 'size', buffer.byteLength, 2147483648);
	var all = new Uint8Array(buffer);
	is('large', 'view length', all.length, 2147483648);
	all[2147483647] = 77;
	is('large', 'last by index', all[2147483647], 77);
	is('large', 'last by a view of it', new Uint8Array(buffer, 2147483647)[0], 77);
	is('large', 'a DataView', new DataView(buffer).getUint8(2147483647), 77);
	throws('large', 'no more', function () { memory.grow(1); }, RangeError, GROW + 'Unable to grow instance memory');
	is('large', 'kept', memory.buffer, buffer);
})();

// many: memories of no page, made and let go.
(function () {
	var last;
	var failed = 0;
	for (var i = 0; i < 20000; i++) {
		try {
			last = make({ initial: 0 });
		} catch (error) {
			failed++;
		}
	}
	is('many', 'none failed', failed, 0);
	is('many', 'the last grows', last.grow(1), 0);
	is('many', 'its size', last.buffer.byteLength, PAGE);
})();

print('DONE');
