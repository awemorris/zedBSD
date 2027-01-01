// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The calls of WebAssembly in the place of a return (return_call and
// return_call_indirect), run by "browser --js" with BROWSER_WASM=1.  Each check
// prints "ok GROUP name" or "not ok GROUP name why"; the last line is "DONE".
// The groups are "loop" millions of calls to itself, "share" millions between
// two instances, "value" references and several results, "import" a function of
// a script, "try" a call under a try block, "outer" what a caller's try catches,
// "error" the modules refused, and "stack" a frame with no room left.

function report(group, name, passed, why) {
	print((passed ? 'ok ' : 'not ok ') + group + ' ' + name + (passed ? '' : ' -- ' + why));
}

// A value as text, even an object with no prototype.
function show(value) {
	if (typeof value === 'bigint')
		return value + 'n';
	if (Array.isArray(value))
		return '[' + value.map(show).join(', ') + ']';
	return typeof value === 'object' && value !== null ? Object.prototype.toString.call(value) : String(value);
}

function is(group, name, run, want) {
	var got;
	try {
		got = run();
	} catch (error) {
		report(group, name, false, 'threw ' + describe(error));
		return;
	}
	report(group, name, Object.is(got, want), 'got ' + show(got) + ' want ' + show(want));
}

// What was thrown, as text.
function describe(error) {
	if (typeof error !== 'object' || error === null)
		return 'thrown ' + show(error);
	if (error instanceof W.Exception)
		return 'an exception of a tag';
	return String(error.name) + ': ' + String(error.message);
}

// The thrown value must be an error of a class whose message is exactly the text.
function errs(group, name, run, type, message) {
	try {
		run();
	} catch (error) {
		report(group, name, error instanceof type && error.message === message, describe(error));
		return;
	}
	report(group, name, false, 'nothing was thrown');
}

// The thrown value must be the very value given.
function rethrows(group, name, run, want) {
	try {
		run();
	} catch (error) {
		report(group, name, Object.is(error, want), describe(error));
		return;
	}
	report(group, name, false, 'nothing was thrown');
}

var W = WebAssembly;
var I = 0x7f, ER = 0x6f, XR = 0x69, V = 0x40;

// Bytes of an unsigned and of a signed number.
function leb(out, n) {
	do {
		var byte = n % 128;
		n = Math.floor(n / 128);
		if (n)
			byte |= 128;
		out.push(byte);
	} while (n);
	return out;
}
function sleb(out, n) {
	for (;;) {
		var byte = n & 127;
		n >>= 7;
		if ((n === 0 && !(byte & 64)) || (n === -1 && (byte & 64))) {
			out.push(byte);
			return out;
		}
		out.push(byte | 128);
	}
}
function append(out, more) {
	for (var i = 0; i < more.length; i++)
		out.push(more[i]);
	return out;
}
function code() {
	var out = [];
	for (var i = 0; i < arguments.length; i++)
		append(out, arguments[i]);
	return out;
}

// The instructions.
var END = [0x0b], RETURN = [0x0f], EQZ = [0x45], SUB = [0x6b], ADD64 = [0x7c];
function number(n) { return sleb([0x41], n); }
function number64(n) { return sleb([0x42], n); }
function get(i) { return leb([0x20], i); }
function call(f) { return leb([0x10], f); }
function thrown(t) { return leb([0x08], t); }
function tail(f) { return leb([0x12], f); }
function tailThrough(type, table) { return leb(leb([0x13], type), table); }
function opening(op, type) { return type === V || type > 0x3f ? [op, type] : sleb([op], type); }
function block(type) { return opening(0x02, type); }
function ifThen(type) { return opening(0x04, type); }
function tried(type) { return opening(0x06, type); }
var CATCH_ALL = [0x19];
function caughtBy(tag) { return leb([0x07], tag); }
// A try_table whose one clause catches everything to the label.
function triedAll(label) { return code([0x1f, V, 0x01, 0x02], leb([], label)); }

// A module from its parts; a function's locals are runs of [count, type].
function str(s) {
	var out = leb([], s.length);
	for (var i = 0; i < s.length; i++)
		out.push(s.charCodeAt(i));
	return out;
}
function section(out, id, items) {
	if (items.length === 0)
		return;
	var payload = leb([], items.length);
	items.forEach(function (item) { append(payload, item); });
	out.push(id);
	leb(out, payload.length);
	append(out, payload);
}
function bytes(spec) {
	var out = [0, 97, 115, 109, 1, 0, 0, 0];
	section(out, 1, (spec.types || []).map(function (t) {
		var item = [0x60];
		append(leb(item, t[0].length), t[0]);
		append(leb(item, t[1].length), t[1]);
		return item;
	}));
	section(out, 2, (spec.imports || []).map(function (i) {
		var item = code(str('m'), str(i[0]));
		if (i[1] === 'func')
			return leb(code(item, [0]), i[2]);
		if (i[1] === 'table')
			return code(item, [1, 0x70, 0, i[2]]);
		return leb(code(item, [4, 0]), i[2]);
	}));
	var functions = spec.functions || [];
	section(out, 3, functions.map(function (f) { return leb([], f.type); }));
	section(out, 4, (spec.tables || []).map(function (t) { return [0x70, 0, t]; }));
	section(out, 13, (spec.tags || []).map(function (t) { return leb([0], t); }));
	section(out, 7, (spec.exports || []).map(function (e) {
		var kinds = { func: 0, table: 1, tag: 4 };
		return leb(code(str(e[0]), [kinds[e[1]]]), e[2]);
	}));
	section(out, 9, (spec.elements || []).map(function (e) { return code([0], number(e[0]), END, [1, e[1]]); }));
	section(out, 10, functions.map(function (f) {
		var locals = f.locals || [];
		var item = leb([], locals.length);
		locals.forEach(function (run) { leb(item, run[0]).push(run[1]); });
		append(item, f.body);
		item.push(0x0b);
		var sized = leb([], item.length);
		append(sized, item);
		return sized;
	}));
	return new Uint8Array(out);
}
function compiled(spec) { return new W.Module(bytes(spec)); }
function build(spec, imports) { return new W.Instance(compiled(spec), { m: imports || {} }).exports; }

// if (n == 0) return 5; then n - 1 is left for the call that follows.
var COUNT = code(get(0), EQZ, ifThen(V), number(5), RETURN, END, get(0), number(1), SUB);

// Millions of calls to itself, directly and through a table.
var direct = build({ types: [[[I], [I]]], functions: [{ type: 0, body: code(COUNT, tail(0)) }], exports: [['g', 'func', 0]] });
is('loop', 'return_call ten million times', function () { return direct.g(1e7); }, 5);
var through = build({ types: [[[I], [I]]], functions: [{ type: 0, body: code(COUNT, number(0), tailThrough(0, 0)) }],
	tables: [1], elements: [[0, 0]], exports: [['g', 'func', 0]] });
is('loop', 'return_call_indirect ten million times', function () { return through.g(1e7); }, 5);

// Two instances that call each other through a table of both.
var table = new W.Table({ element: 'anyfunc', initial: 2 });
function half(own, other, answer) {
	var body = code(get(0), EQZ, ifThen(V), number(answer), RETURN, END, get(0), number(1), SUB, number(other), tailThrough(0, 0));
	return build({ types: [[[I], [I]]], imports: [['t', 'table', 2]], functions: [{ type: 0, body: body }],
		elements: [[own, 0]], exports: [['g', 'func', 0]] }, { t: table });
}
var first = half(0, 1, 1);
half(1, 0, 2);
is('share', 'a million calls, the last in the first instance', function () { return first.g(1e6); }, 1);
is('share', 'a million and one calls, the last in the second', function () { return first.g(1e6 + 1); }, 2);

// A reference and two numbers carried through a million calls.
var carry = build({ types: [[[ER, I, 0x7e], [ER, 0x7e]]], functions: [{ type: 0, body: code(
	get(1), EQZ, ifThen(V), get(0), get(2), RETURN, END,
	get(0), get(1), number(1), SUB, get(2), number64(2), ADD64, tail(0)) }], exports: [['g', 'func', 0]] });
var object = { name: 'carried' };
var carried = carry.g(object, 1e6, 0n);
is('value', 'the reference', function () { return carried[0]; }, object);
is('value', 'the sum', function () { return carried[1]; }, 2000000n);

// A function of a script.
var imported = build({ types: [[[I], [I]]], imports: [['f', 'func', 0]], functions: [{ type: 0, body: code(get(0), tail(0)) }],
	exports: [['g', 'func', 1]] }, { f: function (x) { return x + 1; } });
is('import', 'return_call of an imported function', function () { return imported.g(6); }, 7);
var sentinel = { name: 'sentinel' };
var throwing = build({ types: [[[], []]], imports: [['f', 'func', 0]], functions: [{ type: 0, body: tail(0) }],
	exports: [['g', 'func', 1]] }, { f: function () { throw sentinel; } });
rethrows('import', 'what it throws passes through', function () { return throwing.g(); }, sentinel);

// A call in the place of a return leaves the try blocks of the function it replaces.
var thrower = { types: [[[], [I]], [[I], []]], tags: [1] };
var under = build({ types: [[[], [I]]], imports: [['f', 'func', 0]], functions: [
	{ type: 0, body: code(tried(I), tail(0), CATCH_ALL, number(9), END) },
], exports: [['g', 'func', 1]] }, { f: function () { throw 5; } });
rethrows('try', 'a try does not catch what the callee throws', function () { return under.g(); }, 5);
var underTable = build({ types: [[[], [I]]], imports: [['f', 'func', 0]], functions: [
	{ type: 0, body: code(block(V), triedAll(0), tail(0), END, END, number(9)) },
], exports: [['g', 'func', 1]] }, { f: function () { throw 5; } });
rethrows('try', 'a try_table does not catch what the callee throws', function () { return underTable.g(); }, 5);

// The caller of the replaced function still catches.
var tagged = build({ types: thrower.types, tags: thrower.tags, functions: [
	{ type: 0, body: code(number(3), thrown(0)) },
	{ type: 0, body: code(tried(I), tail(0), CATCH_ALL, number(9), END) },
	{ type: 0, body: code(tried(I), call(1), caughtBy(0), END) },
], exports: [['g', 'func', 1], ['k', 'func', 2], ['t', 'tag', 0]] });
is('outer', 'the caller catches the tag the callee threw', function () { return tagged.k(); }, 3);
is('outer', 'a script catches it', function () {
	try {
		tagged.g();
	} catch (error) {
		return error instanceof W.Exception && error.getArg(tagged.t, 0);
	}
	return 'nothing was thrown';
}, 3);

// The callee's results must be the function's.
errs('error', 'return_call of other results', function () {
	compiled({ types: [[[], [I]], [[], []]], functions: [{ type: 0, body: tail(1) }, { type: 1, body: [] }] });
}, W.CompileError, 'WebAssembly.Module(): Compiling function #0 failed: return_call: tail call type error @+28');
is('error', 'return_call_indirect of other results', function () {
	try {
		compiled({ types: [[[], [I]], [[], []]], functions: [{ type: 0, body: code(number(0), tailThrough(1, 0)) }], tables: [1] });
	} catch (error) {
		return error instanceof W.CompileError && error.message.indexOf('return_call_indirect: tail call type error') >= 0;
	}
	return 'nothing was thrown';
}, true);

// From a deep stack, a call into a function of 200 arguments and 49000 locals
// finds no room; one of the same arguments without the locals does.  rec(n)
// calls itself n times, then last() calls big with 200 constants in the place
// of its return.  A try of wasm does not catch a stack that ran out.
var many = [];
var constants = [];
for (var i = 0; i < 200; i++) {
	many.push(I);
	append(constants, number(i));
}
function deep(locals) {
	return build({ types: [[[I], [I]], [[], [I]], [many, [I]]], functions: [
		{ type: 0, body: code(get(0), ifThen(V), get(0), number(1), SUB, call(0), RETURN, END, call(1)) },
		{ type: 1, body: code(constants, tail(2)) },
		{ type: 2, locals: locals, body: get(199) },
		{ type: 0, body: code(block(V), triedAll(0), get(0), call(0), RETURN, END, END, number(-1)) },
	], exports: [['rec', 'func', 0], ['guard', 'func', 3]] });
}
var room = deep([]);
var none = deep([[49000, I]]);
is('stack', 'the calls themselves fit', function () { return room.rec(22000); }, 199);
is('stack', 'the large frame fits near the start', function () { return none.rec(10); }, 199);
errs('stack', 'no room for the large frame', function () { none.rec(22000); }, RangeError, 'Maximum call stack size exceeded');
errs('stack', 'a try of wasm does not catch it', function () { none.guard(22000); }, RangeError, 'Maximum call stack size exceeded');

print('DONE');
