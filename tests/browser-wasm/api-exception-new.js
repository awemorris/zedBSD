// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The newer form of WebAssembly's exceptions (exnref, try_table and throw_ref),
// run by "browser --js" with BROWSER_WASM=1.  Each check prints "ok GROUP name"
// or "not ok GROUP name why"; the last line is "DONE".  The groups are "types"
// where exnref may stand, "null" the throw_ref of a null, "catch" the four
// clauses and their labels, "order" clauses and nested blocks, "label" a label
// that is the function or a loop, "value" what a caught value is, "mix" the two
// forms in one function, "border" functions whose types scripts cannot call,
// "object" the Global and Table of exnref, "import" an imported global of
// exnref, "share" instances that share exnref, and "gc" references kept in a
// table and a global while memory is collected.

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
var END = [0x0b], DROP = [0x1a], ADD = [0x6a], LT = [0x48], IS_NULL = [0xd1], NULL = [0xd0, XR];
var RETURN = [0x0f], THROW_REF = [0x0a], ELSE = [0x05];
function number(n) { return sleb([0x41], n); }
function get(i) { return leb([0x20], i); }
function set(i) { return leb([0x21], i); }
function globalGet(i) { return leb([0x23], i); }
function globalSet(i) { return leb([0x24], i); }
function tableGet(t) { return leb([0x25], t); }
function tableSet(t) { return leb([0x26], t); }
function tableInit(segment, table) { return leb(leb([0xfc, 0x0c], segment), table); }
function call(f) { return leb([0x10], f); }
function thrown(t) { return leb([0x08], t); }
function br(l) { return leb([0x0c], l); }
function brIf(l) { return leb([0x0d], l); }
function select(type) { return [0x1c, 0x01, type]; }
function opening(op, type) { return type === V || type > 0x3f ? [op, type] : sleb([op], type); }
function block(type) { return opening(0x02, type); }
function loop(type) { return opening(0x03, type); }
function ifThen(type) { return opening(0x04, type); }

// The clauses of a try_table, and the try_table itself.
function caught(tag, label) { return leb(leb([0x00], tag), label); }
function caughtRef(tag, label) { return leb(leb([0x01], tag), label); }
function caughtAll(label) { return leb([0x02], label); }
function caughtAllRef(label) { return leb([0x03], label); }
function tried(type, clauses) {
	var out = opening(0x1f, type);
	leb(out, clauses.length);
	clauses.forEach(function (clause) { append(out, clause); });
	return out;
}

// A module from its parts.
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
			return code(item, [1, i[2], 0, 0]);
		if (i[1] === 'global')
			return code(item, [3, i[2], i[3]]);
		return leb(code(item, [4, 0]), i[2]);
	}));
	var functions = spec.functions || [];
	section(out, 3, functions.map(function (f) { return leb([], f.type); }));
	section(out, 4, (spec.tables || []).map(function (t) { return [t[0], 0, t[1]]; }));
	section(out, 13, (spec.tags || []).map(function (t) { return leb([0], t); }));
	section(out, 6, (spec.globals || []).map(function (g) { return code([g[0], g[1]], g[2], END); }));
	section(out, 7, (spec.exports || []).map(function (e) {
		var kinds = { func: 0, table: 1, global: 3, tag: 4 };
		return leb(code(str(e[0]), [kinds[e[1]]]), e[2]);
	}));
	section(out, 9, spec.elements || []);
	section(out, 10, functions.map(function (f) {
		var item = [];
		var locals = f.locals || [];
		leb(item, locals.length);
		locals.forEach(function (type) { item.push(1, type); });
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

var T0 = new W.Tag({ parameters: ['i32'] });
var T1 = new W.Tag({ parameters: [] });
var TP = new W.Tag({ parameters: ['i32', 'externref'] });
var current = { value: undefined };
var calls = { count: 0 };
function raise() {
	calls.count++;
	if (current.value !== undefined)
		throw current.value.value;
}
function raising(value) { current.value = { value: value }; }
function quiet() { current.value = undefined; }

// The types of most modules below.
var types = [
	[[], []],			// 0
	[[], [I]],			// 1
	[[I], []],			// 2
	[[I], [I]],			// 3
	[[], [I, XR]],			// 4
	[[], [I, ER, XR]],		// 5
	[[XR], [XR]],			// 6
	[[], [XR]],			// 7
	[[I, ER], []],			// 8
];
var imports = [['g', 'func', 0], ['t0', 'tag', 2], ['t1', 'tag', 0], ['tp', 'tag', 8]];
var values = { g: raise, t0: T0, t1: T1, tp: TP };

// One exported function (index 1) over the imports, with extra functions after it.
function one(type, locals, body, extra) {
	var functions = [{ type: type, locals: locals, body: body }].concat(extra || []);
	return build({ types: types, imports: imports, functions: functions, exports: [['f', 'func', 1]] }, values).f;
}

// types: where exnref may stand.
var everywhere = build({
	types: types,
	imports: imports,
	functions: [
		{ type: 1, locals: [XR, XR], body: code(
		    NULL, set(0), get(0), call(2), set(1), get(1), IS_NULL,
		    block(XR), NULL, END, IS_NULL, ADD,
		    NULL, NULL, number(1), select(XR), IS_NULL, ADD,
		    number(0), get(1), tableSet(0), number(0), tableGet(0), IS_NULL, ADD,
		    globalGet(0), IS_NULL, ADD, NULL, globalSet(0),
		    number(0), number(0), number(1), tableInit(0, 0), number(0), tableGet(0), IS_NULL, ADD) },
		{ type: 6, body: get(0) },
	],
	tables: [[XR, 1]],
	globals: [[XR, 1, NULL]],
	elements: [code([0x05, XR, 1], NULL, END)],
	exports: [['run', 'func', 1]],
}, values);
is('types', 'local, block, select, table, global, element and call', function () { return everywhere.run(); }, 6);

// null: throw_ref of a null traps, and no clause takes the trap.
var nulls = one(1, [], code(block(V), tried(V, [caughtAll(0)]), NULL, THROW_REF, END, END, number(1)));
errs('null', 'throw_ref of a null', nulls, W.RuntimeError, 'rethrowing null value');
errs('null', 'a trap is not caught', one(1, [], code(block(V), tried(V, [caughtAll(0)]), [0x00], END, END, number(1))), W.RuntimeError, 'unreachable');

// catch: the four clauses, their values and labels.
var taken = one(1, [], code(block(I), tried(V, [caught(0, 0)]), call(0), END, number(9), END));
quiet();
is('catch', 'no throw', taken, 9);
raising(new W.Exception(T0, [5]));
is('catch', 'catch gives the value', taken, 5);
var taking = one(1, [], code(block(4), tried(V, [caughtRef(0, 0)]), call(0), END, number(9), NULL, END, IS_NULL, ADD));
is('catch', 'catch_ref gives the value and the exception', taking, 5);
quiet();
is('catch', 'catch_ref without a throw', taking, 10);
var all = one(1, [], code(block(V), tried(V, [caughtAll(0)]), call(0), END, number(1), RETURN, END, number(2)));
is('catch', 'catch_all without a throw', all, 1);
raising(7);
is('catch', 'catch_all', all, 2);
var allRef = one(1, [], code(block(XR), tried(V, [caughtAllRef(0)]), call(0), END, NULL, END, IS_NULL));
is('catch', 'catch_all_ref gives the exception', allRef, 0);
quiet();
is('catch', 'catch_all_ref without a throw', allRef, 1);
var outer = one(1, [], code(block(I), block(V), tried(V, [caught(0, 1)]), call(0), END, END, number(100), END));
is('catch', 'a label counts outside the try_table, not thrown', outer, 100);
raising(new W.Exception(T0, [5]));
is('catch', 'a label counts outside the try_table', outer, 5);

// The values of a tag with a reference, and the exception after them.
var held = { a: 1 };
var pairs = one(1, [], code(block(5), tried(V, [caughtRef(2, 0)]), call(0), END, number(0), [0xd0, ER], NULL, END,
    DROP, DROP));
raising(new W.Exception(TP, [3, held]));
is('catch', 'two values then the exception', pairs, 3);
var second = build({
	types: types.concat([[[], [ER]]]),
	imports: imports,
	functions: [{ type: 9, locals: [ER], body: code(block(5), tried(V, [caughtRef(2, 0)]), call(0), END, number(0), [0xd0, ER], NULL, END,
	    DROP, set(0), DROP, get(0)) }],
	exports: [['f', 'func', 1]],
}, values).f;
is('catch', 'the externref of a tag', second, held);

// A value under the try_table stays, and a try_table that takes a value.
raising(new W.Exception(T0, [5]));
is('catch', 'the values below stay', one(1, [], code(number(1000), block(I), number(1), number(2), tried(V, [caught(0, 0)]), call(0), END, ADD, END, ADD)), 1005);
quiet();
is('catch', 'a try_table that takes and gives', one(1, [], code(block(V), number(40), tried(3, [caughtAll(0)]), number(2), ADD, END, RETURN, END, number(0))), 42);
is('catch', 'br leaves the try_table', one(1, [], code(block(V), tried(I, [caughtAll(0)]), number(5), br(0), END, RETURN, END, number(0))), 5);
is('catch', 'br_if in a try_table', one(1, [], code(block(V), tried(I, [caughtAll(0)]), number(6), number(1), brIf(0), END, RETURN, END, number(0))), 6);

// order: the clauses are compared in order, inner try_tables first.
var ordered = one(1, [], code(block(I), block(V), tried(V, [caught(0, 1), caughtAll(0)]), call(0), END, number(1), br(1), END, number(2), END));
quiet();
is('order', 'no throw', ordered, 1);
raising(new W.Exception(T0, [5]));
is('order', 'the first clause that matches', ordered, 5);
raising(new W.Exception(T1, []));
is('order', 'the next clause', ordered, 2);
raising('text');
is('order', 'catch_all of a string', ordered, 2);
var first = one(1, [], code(block(V), block(V), tried(V, [caughtAll(1), caughtAll(0)]), call(0), END, number(1), RETURN, END, number(2), RETURN, END, number(3)));
is('order', 'the first catch_all', first, 3);
var none = one(1, [], code(block(I), tried(V, [caught(0, 0)]), call(0), END, number(1), END));
var away = new W.Exception(T1, []);
raising(away);
rethrows('order', 'an exception no clause takes goes on', none, away);
var nested = one(1, [], code(
    block(V),				// label of the outer clause
      tried(V, [caughtAll(0)]),
        block(V),			// label of the inner clause
          tried(V, [caughtAll(0)]), call(0), END,
          number(1), RETURN,
        END,
        number(2), RETURN,
      END,
    END,
    number(3)));
quiet();
is('order', 'nested without a throw', nested, 1);
raising(new W.Exception(T1, []));
is('order', 'the inner try_table first', nested, 2);
var passing = one(1, [], code(
    block(V),
      tried(V, [caughtAll(0)]),
        block(I), tried(V, [caught(0, 0)]), call(0), END, number(1), END,
        RETURN,
      END,
    END,
    number(3)));
raising(new W.Exception(T1, []));
is('order', 'the outer try_table takes what the inner one does not', passing, 3);
var rethrown = one(1, [], code(
    block(V),
      tried(V, [caughtAll(0)]),
        block(XR), tried(V, [caughtAllRef(0)]), call(0), END, NULL, END,
        THROW_REF,
      END,
      number(0), RETURN,
    END,
    number(4)));
raising(new W.Exception(T1, []));
is('order', 'throw_ref is caught by the try_table around', rethrown, 4);
var after = one(1, [], code(
    block(V),
      tried(V, [caughtAll(0)]),
        block(V), tried(V, [caughtAll(0)]), END, END,
        call(0),
      END,
      number(0), RETURN,
    END,
    number(5)));
is('order', 'after an inner try_table the outer one still holds', after, 5);

// label: the function's own block, and a loop.
var leaving = one(1, [], code(tried(V, [caught(0, 0)]), call(0), END, number(9)));
raising(new W.Exception(T0, [5]));
is('label', 'a clause returns the function\'s results', leaving, 5);
var returning = one(1, [], code(call(2), IS_NULL, ADD), [{ type: 4, body: code(tried(V, [caughtRef(0, 0)]), call(0), END, number(9), NULL) }]);
is('label', 'a clause returns an exnref', returning, 5);
function step(n) {
	if (n < 3)
		throw new W.Exception(T0, [n + 1]);
}
var looping = build({
	types: types,
	imports: [['s', 'func', 2], ['t0', 'tag', 2]],
	functions: [{ type: 1, locals: [I], body: code(number(0), loop(3), set(0), block(V), tried(V, [caught(0, 1)]), get(0), call(0), END, END, get(0), END) }],
	exports: [['f', 'func', 1]],
}, { s: step, t0: T0 }).f;
is('label', 'a loop takes the values and starts again', looping, 3);
var times = 0;
var retrying = build({
	types: types,
	imports: [['r', 'func', 0]],
	functions: [{ type: 1, body: code(loop(V), tried(V, [caughtAll(0)]), call(0), END, END, number(8)) }],
	exports: [['f', 'func', 1]],
}, { r: function () {
	if (++times < 4)
		throw times;
} }).f;
is('label', 'a loop without values', function () { return retrying() * 100 + times; }, 804);

// value: a caught value is thrown again as it was.
var again = one(0, [], code(block(XR), tried(V, [caughtAllRef(0)]), call(0), END, RETURN, END, THROW_REF));
var thrownValues = [null, undefined, 5, 'text', held, new Error('x'), new W.Exception(T0, [2]), new W.Exception(T1, [])];
thrownValues.forEach(function (value, index) {
	raising(value);
	rethrows('value', 'throw_ref keeps the value ' + index, again, value);
});
var caughtNull = one(1, [], code(block(XR), tried(V, [caughtAllRef(0)]), call(0), END, NULL, END, IS_NULL));
raising(null);
is('value', 'a caught null is not a null reference', caughtNull, 0);
raising(undefined);
is('value', 'a caught undefined is not a null reference', caughtNull, 0);
is('value', 'ref.null is null', one(1, [], code(NULL, IS_NULL)), 1);
var trap = one(0, [], [0x00]);
var trapped;
try {
	trap();
} catch (error) {
	trapped = error;
}
raising(trapped);
rethrows('value', 'a trap a script threw again passes the try_table', one(1, [], code(block(V), tried(V, [caughtAll(0)]), call(0), END, END, number(1))), trapped);

// mix: the two forms in one function are refused; exnref and throw go with either.
function refused(name, body) {
	var spec = { types: types, tags: [0, 2], functions: [{ type: 0, body: body }] };
	errs('mix', name, function () { compiled(spec); }, W.CompileError,
	    'WebAssembly.Module(): Compiling function #0 failed: module uses a mix of legacy and new exception handling instructions');
}
function accepted(name, body) {
	var spec = { types: types, tags: [0, 2], functions: [{ type: 0, body: body }] };
	is('mix', name, function () { return show(compiled(spec)); }, '[object WebAssembly.Module]');
}
function mixed(name, body) {
	var spec = { types: types, tags: [0, 2], functions: [{ type: 0, body: body }] };
	try {
		compiled(spec);
	} catch (error) {
		report('mix', name, error instanceof W.CompileError && error.message.indexOf('mix of legacy and new') >= 0, describe(error));
		return;
	}
	report('mix', name, false, 'nothing was thrown');
}
mixed('try then try_table', code([0x06, V, 0x0b], tried(V, []), END));
mixed('try_table then try', code(tried(V, []), END, [0x06, V, 0x0b]));
mixed('try then throw_ref', code([0x06, V, 0x0b], NULL, THROW_REF));
accepted('exnref with try', code([0x06, V, 0x07, 0x00], END, NULL, DROP));
accepted('throw in a try_table', code(tried(V, []), thrown(0), END));
accepted('try alone', code([0x06, V, 0x0b]));

// border: a function whose type has exnref is not called from or into a script.
var border = 'type incompatibility when transforming from/to JS';
var ran = 0;
var touched = 0;
var counting = { valueOf: function () { touched++; return 1; } };
var made = build({
	types: types.concat([[[I, XR], []], [[XR], []]]),
	functions: [{ type: 7, body: NULL }, { type: 6, body: get(0) }, { type: 9, body: [] }],
	exports: [['result', 'func', 0], ['both', 'func', 1], ['mixed', 'func', 2]],
});
errs('border', 'a result of exnref', function () { return made.result(); }, TypeError, border);
errs('border', 'a parameter of exnref', function () { return made.both(null); }, TypeError, border);
errs('border', 'no argument is converted', function () { return made.mixed(counting, null); }, TypeError, border);
is('border', 'the argument was not touched', function () { return touched; }, 0);
function importing(type, body) {
	return build({
		types: types.concat([[[XR], []]]),
		imports: [['h', 'func', type]],
		functions: [{ type: 0, body: body }],
		exports: [['f', 'func', 1]],
	}, { h: function () { ran++; } }).f;
}
errs('border', 'an import that takes exnref', importing(9, code(NULL, call(0))), TypeError, border);
errs('border', 'an import that gives exnref', importing(7, code(call(0), DROP)), TypeError, border);
is('border', 'the script was not called', function () { return ran; }, 0);
is('border', 'wasm catches the refusal', build({
	types: types,
	imports: [['h', 'func', 7]],
	functions: [{ type: 1, body: code(block(V), tried(V, [caughtAll(0)]), call(0), DROP, END, number(0), RETURN, END, number(1)) }],
	exports: [['f', 'func', 1]],
}, { h: function () { ran++; } }).f, 1);

// object: the Global and the Table of exnref.
function globalOf(mutable) { return new W.Global({ value: 'exnref', mutable: mutable }); }
var shared = build({
	types: types,
	functions: [{ type: 1, body: code(number(0), tableGet(0), IS_NULL) }, { type: 0, body: code(number(0), tableGet(0), THROW_REF) }],
	tables: [[XR, 1]],
	globals: [[XR, 1, NULL], [XR, 0, NULL]],
	exports: [['is', 'func', 0], ['rethrow', 'func', 1], ['t', 'table', 0], ['g', 'global', 0], ['c', 'global', 1]],
});
errs('object', 'reading a global', function () { return shared.g.value; }, TypeError, 'get WebAssembly.Global.value): invalid type exnref');
errs('object', 'valueOf of a global', function () { return shared.g.valueOf(); }, TypeError, 'WebAssembly.Global.valueOf(): invalid type exnref');
errs('object', 'writing null', function () { shared.g.value = null; }, TypeError, 'set WebAssembly.Global.value): invalid type (ref null exn)');
errs('object', 'writing a number', function () { shared.g.value = 5; }, TypeError, 'set WebAssembly.Global.value): invalid type (ref exn)');
errs('object', 'writing an immutable one', function () { shared.c.value = null; }, TypeError, 'set WebAssembly.Global.value: Can\'t set the value of an immutable global.');
errs('object', 'reading an item', function () { return shared.t.get(0); }, TypeError, 'WebAssembly.Table.get(): invalid type exnref');
errs('object', 'writing null to an item', function () { shared.t.set(0, null); }, TypeError, 'WebAssembly.Table.set(): Argument 1 is invalid for table: invalid type (ref null exn)');
errs('object', 'writing a number to an item', function () { shared.t.set(0, 5); }, TypeError, 'WebAssembly.Table.set(): Argument 1 is invalid for table: invalid type (ref exn)');
errs('object', 'writing undefined to an item', function () { shared.t.set(0, undefined); }, TypeError, 'WebAssembly.Table.set(): Argument 1 is invalid for table: invalid type (ref exn)');
is('object', 'set without a value', function () { shared.t.set(0); return shared.is(); }, 1);
is('object', 'grow without a value', function () { return shared.t.grow(1) * 10 + shared.t.length; }, 12);
errs('object', 'grow with undefined', function () { shared.t.grow(1, undefined); }, TypeError, 'WebAssembly.Table.grow(): Argument 1 is invalid: invalid type (ref exn)');
errs('object', 'grow with null', function () { shared.t.grow(1, null); }, TypeError, 'WebAssembly.Table.grow(): Argument 1 is invalid: invalid type (ref null exn)');
errs('object', 'grow with a number', function () { shared.t.grow(1, 5); }, TypeError, 'WebAssembly.Table.grow(): Argument 1 is invalid: invalid type (ref exn)');
is('object', 'the length is unchanged', function () { return shared.t.length; }, 2);
errs('object', 'an item past the end', function () { return shared.t.get(9); }, RangeError, 'WebAssembly.Table.get(): invalid address 9 in exnref table of size 2');
errs('object', 'a grown item is a null', shared.rethrow, W.RuntimeError, 'rethrowing null value');
errs('object', 'a table of exnref is not constructed', function () { return new W.Table({ element: 'exnref', initial: 1 }); }, TypeError,
    'WebAssembly.Table(): Descriptor property \'element\' must be a WebAssembly reference type');
is('object', 'a global is constructed', function () { return show(globalOf(false)); }, '[object WebAssembly.Global]');
errs('object', 'a new global is not read', function () { return globalOf(true).value; }, TypeError, 'get WebAssembly.Global.value): invalid type exnref');
errs('object', 'a first value of undefined', function () { return new W.Global({ value: 'exnref' }, undefined); }, TypeError, 'WebAssembly.Global(): invalid type (ref exn)');
errs('object', 'a first value of null', function () { return new W.Global({ value: 'exnref' }, null); }, TypeError, 'WebAssembly.Global(): invalid type (ref null exn)');
errs('object', 'a first value of 5', function () { return new W.Global({ value: 'exnref' }, 5); }, TypeError, 'WebAssembly.Global(): invalid type (ref exn)');

// import: an imported global of exnref takes a Global of exnref and nothing else.
function importingGlobal(mutable, value) {
	var spec = { imports: [['g', 'global', XR, mutable]] };
	return build(spec, { g: value });
}
var lead = 'WebAssembly.Instance(): Import #0 "m" "g": ';
errs('import', 'a number', function () { importingGlobal(0, 5); }, W.LinkError, lead + 'invalid type (ref exn)');
errs('import', 'null', function () { importingGlobal(0, null); }, W.LinkError, lead + 'invalid type (ref null exn)');
errs('import', 'undefined', function () { importingGlobal(0, undefined); }, W.LinkError, lead + 'invalid type (ref exn)');
touched = 0;
errs('import', 'an object', function () { importingGlobal(0, counting); }, W.LinkError, lead + 'invalid type (ref exn)');
is('import', 'the object was not converted', function () { return touched; }, 0);
errs('import', 'a Global of i32', function () { importingGlobal(0, new W.Global({ value: 'i32' }, 1)); }, W.LinkError,
    lead + 'imported global does not match the expected type');
is('import', 'a Global of exnref', function () { return typeof importingGlobal(0, globalOf(false)); }, 'object');
is('import', 'a mutable Global of exnref', function () { return typeof importingGlobal(1, globalOf(true)); }, 'object');
errs('import', 'a mutable null', function () { importingGlobal(1, null); }, W.LinkError, lead + 'imported mutable global must be a WebAssembly.Global object');

// share: instances share a global, a table and a function of exnref.
var giver = build({
	types: types,
	imports: imports,
	functions: [
		{ type: 0, body: code(block(XR), tried(V, [caughtAllRef(0)]), call(0), END, RETURN, END, globalSet(0), number(0), globalGet(0), tableSet(0)) },
		{ type: 7, body: globalGet(0) },
	],
	tables: [[XR, 1]],
	globals: [[XR, 1, NULL]],
	exports: [['keep', 'func', 1], ['give', 'func', 2], ['t', 'table', 0], ['g', 'global', 0]],
}, values);
var user = build({
	types: types,
	imports: [['give', 'func', 7], ['t', 'table', XR], ['g', 'global', XR, 1]],
	functions: [
		{ type: 0, body: code(call(0), THROW_REF) },
		{ type: 0, body: code(number(0), tableGet(0), THROW_REF) },
		{ type: 0, body: code(globalGet(0), THROW_REF) },
	],
	exports: [['call', 'func', 1], ['table', 'func', 2], ['global', 'func', 3]],
}, { give: giver.give, t: giver.t, g: giver.g });
var kept = { kept: true };
raising(kept);
giver.keep();
rethrows('share', 'through a call', user.call, kept);
rethrows('share', 'through a table', user.table, kept);
rethrows('share', 'through a global', user.global, kept);

// gc: references held by a table and a global keep their values while memory is collected.
function churn() {
	var list = [];
	for (var i = 0; i < 100000; i++)
		list.push({ a: [i], b: 'x' + i });
	return list.length;
}
var keeper = build({
	types: types,
	imports: imports,
	functions: [
		{ type: 0, body: code(block(XR), tried(V, [caughtAllRef(0)]), call(0), END, RETURN, END, globalSet(0), number(0), globalGet(0), tableSet(0)) },
		{ type: 0, body: code(globalGet(0), THROW_REF) },
		{ type: 0, body: code(number(0), tableGet(0), THROW_REF) },
		{ type: 1, body: code(number(0), tableGet(0), IS_NULL) },
	],
	tables: [[XR, 1]],
	globals: [[XR, 1, NULL]],
	exports: [['keep', 'func', 1], ['global', 'func', 2], ['table', 'func', 3], ['is', 'func', 4]],
}, values);
[null, { later: 2 }, new W.Exception(T0, [1])].forEach(function (value, index) {
	raising(value);
	keeper.keep();
	churn();
	rethrows('gc', 'the global keeps the value ' + index, keeper.global, value);
	rethrows('gc', 'the table keeps the value ' + index, keeper.table, value);
	is('gc', 'the item is not a null ' + index, keeper.is, 0);
});

print('DONE');
