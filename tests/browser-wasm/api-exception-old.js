// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The older form of WebAssembly's exceptions (try, catch, catch_all, rethrow,
// delegate and throw), run by "browser --js" with BROWSER_WASM=1.  Each check
// prints "ok GROUP name" or "not ok GROUP name why"; the last line is "DONE".
// The groups are 1 to 13 the rules of the instructions, "j" what JavaScript's
// values do at a handler, "s" a stack and locals around a try, "v" a block's
// values from a catch, "l" loops, "n" nested catches, "d" delegations and the
// time of a translation, "w" wide tags, "t" throws through JavaScript and "r"
// random nests against a second interpreter written here.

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

function same(got, want) {
	if (Array.isArray(want))
		return Array.isArray(got) && got.length === want.length && want.every(function (item, index) { return same(got[index], item); });
	return Object.is(got, want);
}

function is(group, name, run, want) {
	var got;
	try {
		got = run();
	} catch (error) {
		report(group, name, false, 'threw ' + describe(error));
		return;
	}
	report(group, name, same(got, want), 'got ' + show(got) + ' want ' + show(want));
}

// What was thrown, as text.
function describe(error) {
	if (typeof error !== 'object' || error === null)
		return 'thrown ' + show(error);
	if (error instanceof W.Exception)
		return 'an exception of a tag';
	return String(error.name) + ': ' + String(error.message);
}

function throws(group, name, run, test) {
	try {
		run();
	} catch (error) {
		report(group, name, test(error), describe(error));
		return;
	}
	report(group, name, false, 'nothing was thrown');
}

var W = WebAssembly;
var I = 0x7f, L = 0x7e, F = 0x7d, D = 0x7c, FR = 0x70, ER = 0x6f, V = 0x40;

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
var END = [0x0b], ELSE = [0x05], NOP = [0x01], DROP = [0x1a], ADD = [0x6a], SUB = [0x6b], MUL = [0x6c], AND = [0x71];
var UNREACHABLE = [0x00], CATCH_ALL = [0x19], IS_NULL = [0xd1], DIV = [0x6d], XOR = [0x73], EQZ = [0x45];
function number(n) { return sleb([0x41], n); }
function get(i) { return leb([0x20], i); }
function set(i) { return leb([0x21], i); }
function tee(i) { return leb([0x22], i); }
function call(f) { return leb([0x10], f); }
function thrown(t) { return leb([0x08], t); }
function catching(t) { return leb([0x07], t); }
function rethrow(l) { return leb([0x09], l); }
function delegate(l) { return leb([0x18], l); }
function br(l) { return leb([0x0c], l); }
function brIf(l) { return leb([0x0d], l); }
function brTable(depths, fallback) {
	var out = leb([0x0e], depths.length);
	depths.forEach(function (depth) { leb(out, depth); });
	return leb(out, fallback);
}
function opening(op, type) { return type === V || type > 0x3f ? [op, type] : sleb([op], type); }
function tried(type) { return opening(0x06, type); }
function block(type) { return opening(0x02, type); }
function loop(type) { return opening(0x03, type); }
function ifThen(type) { return opening(0x04, type); }

// A module from its types [params, results], imports, functions, tags and exports.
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
	section(out, 1, spec.types.map(function (t) {
		var item = [0x60];
		append(leb(item, t[0].length), t[0]);
		append(leb(item, t[1].length), t[1]);
		return item;
	}));
	section(out, 2, (spec.imports || []).map(function (i) {
		var item = code(str('m'), str(i[0]));
		if (i[1] === 'func')
			return leb(code(item, [0]), i[2]);
		return leb(code(item, [4, 0]), i[2]);
	}));
	var functions = spec.functions || [];
	section(out, 3, functions.map(function (f) { return leb([], f.type); }));
	section(out, 13, (spec.tags || []).map(function (t) { return leb([0], t); }));
	section(out, 7, (spec.exports || []).map(function (e) {
		return leb(code(str(e[0]), [e[1] === 'tag' ? 4 : 0]), e[2]);
	}));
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
var T2 = new W.Tag({ parameters: [] });
var current = { value: undefined };
function raise() {
	if (current.value !== undefined)
		throw current.value.value;
}
function raising(value) {
	current.value = { value: value };
}
function quiet() {
	current.value = undefined;
}

// The types of the modules below: 0 [], 1 [] -> i32, 2 [i32] , 3 [i32] -> i32.
var types = [[[], []], [[], [I]], [[I], []], [[I], [I]]];
var tagImports = [['g', 'func', 0], ['t0', 'tag', 2], ['t1', 'tag', 0], ['t2', 'tag', 0]];
var tagValues = { g: raise, t0: T0, t1: T1, t2: T2 };

// One exported function of the types above, with the imports g (function 0) and the tags t0 to t2 (tags 0 to 2).
function one(type, locals, body, extra) {
	var functions = [{ type: type, locals: locals, body: body }].concat(extra || []);
	return build({ types: types, imports: tagImports, functions: functions, exports: [['f', 'func', 1]] }, tagValues).f;
}

// 1: a body that does not throw goes on after the end.
quiet();
is(1, 'no throw', function () { return one(1, [], code(tried(I), call(0), number(1), catching(0), number(10), ADD, catching(1), number(100), CATCH_ALL, number(200), END))(); }, 1);
is(1, 'catches not run', function () { return one(1, [I], code(tried(V), call(0), catching(1), number(1), set(0), CATCH_ALL, number(2), set(0), END, get(0)))(); }, 0);

// 2: the catches are compared from the top, and the one that matches runs.
var ordered = one(1, [], code(tried(I), call(0), number(1), catching(0), number(10), ADD, catching(1), number(100), CATCH_ALL, number(200), END));
raising(new W.Exception(T0, [5]));
is(2, 'catch of the first tag', function () { return ordered(); }, 15);
raising(new W.Exception(T1, []));
is(2, 'catch of the second tag', function () { return ordered(); }, 100);
raising(new W.Exception(T2, []));
is(2, 'catch_all', function () { return ordered(); }, 200);
raising(7);
is(2, 'catch_all of a number', function () { return ordered(); }, 200);
var first = one(1, [], code(tried(I), call(0), number(1), catching(0), END));
var outward = new W.Exception(T1, []);
raising(outward);
throws(2, 'no catch matches', first, function (error) { return error === outward; });
var twice = one(1, [], code(tried(I), call(0), number(1), catching(0), DROP, number(1), catching(0), DROP, number(2), END));
raising(new W.Exception(T0, [3]));
is(2, 'the first of two catches of a tag', twice, 1);

// 3: br 0 in a catch goes to the end with the block's values.
raising(new W.Exception(T1, []));
is(3, 'br 0 in catch', one(1, [], code(number(1000), tried(I), call(0), number(1), catching(1), number(4), br(0), DROP, number(5), END, ADD)), 1004);
is(3, 'br 0 in catch_all', one(1, [], code(number(1000), tried(I), call(0), number(1), CATCH_ALL, number(6), br(0), END, ADD)), 1006);

// 4: what a catch throws is not caught by the same try.
quiet();
var again = one(1, [], code(
    tried(I),
      tried(I), thrown(1), number(0), catching(1), thrown(2), number(1), catching(2), number(2), END,
    catching(2), number(3), END));
is(4, 'throw in a catch goes outward', again, 3);
var sibling = one(1, [], code(
    tried(I),
      tried(I), thrown(1), number(0), catching(1), thrown(1), number(1), CATCH_ALL, number(2), END,
    CATCH_ALL, number(5), END));
is(4, 'throw in a catch skips catch_all', sibling, 5);

// 5: rethrow throws the same value again, past the catches of the try it is in but into the ones inside.
var rethrower = one(0, [], code(tried(V), call(0), CATCH_ALL, rethrow(0), END));
var thrownValues = [null, undefined, 5, 'text', { a: 1 }, new Error('x'), new W.Exception(T0, [2]), new W.Exception(T1, [])];
thrownValues.forEach(function (value, index) {
	raising(value);
	throws(5, 'rethrow keeps the value ' + index, rethrower, function (error) { return error === value; });
});
var inner = one(1, [], code(
    tried(I), call(0), number(0),
    CATCH_ALL,
      tried(I), rethrow(1), number(1), CATCH_ALL, number(8), END,
    END));
raising(new W.Exception(T1, []));
is(5, 'rethrow into a try inside the catch', inner, 8);
var tagAfter = one(1, [], code(
    tried(I), call(0), number(0),
    catching(0),
      tried(I), rethrow(1), catching(0), number(100), ADD, END, ADD,
    END));
raising(new W.Exception(T0, [21]));
is(5, 'rethrow keeps the payload', tagAfter, 142);

// 6: delegate throws as if at the label it names.
function delegating(depth) {
	return one(1, [], code(
	    tried(I),
	      tried(I),
	        tried(V), call(0), delegate(depth),
	        number(1),
	      CATCH_ALL, number(11), END,
	    CATCH_ALL, number(22), END));
}
raising(5);
is(6, 'delegate 0', delegating(0), 11);
is(6, 'delegate 1', delegating(1), 22);
throws(6, 'delegate 2', delegating(2), function (error) { return error === 5; });
quiet();
is(6, 'delegate without a throw', delegating(0), 1);
raising(5);
is(6, 'delegate to a block', one(1, [], code(
    tried(I), block(V), tried(V), call(0), delegate(0), END, number(1), CATCH_ALL, number(7), END)), 7);
is(6, 'delegate to a loop', one(1, [], code(
    tried(I), loop(V), tried(V), call(0), delegate(0), END, number(1), CATCH_ALL, number(9), END)), 9);
is(6, 'delegate to a try in its catch', one(1, [], code(
    tried(I),
      tried(I), thrown(1), number(0), CATCH_ALL, tried(V), call(0), delegate(0), number(1), END,
    CATCH_ALL, number(33), END)), 33);
is(6, 'delegate into a catch', one(1, [], code(
    tried(I),
      tried(V), tried(V), call(0), delegate(0), catching(1), END,
      number(1),
    CATCH_ALL, number(44), END)), 44);
var giving = one(1, [], code(number(100), tried(I), tried(I), number(1), number(2), call(0), ADD, delegate(0), CATCH_ALL, number(4), END, ADD));
is(6, 'delegate from a body with values', giving, 104);
quiet();
is(6, 'delegate gives values', giving, 103);

// 7: a try without a catch is passed by.
raising(5);
is(7, 'try without a catch', one(1, [], code(tried(I), tried(V), call(0), END, number(1), CATCH_ALL, number(2), END)), 2);
throws(7, 'try without a catch at the top', one(1, [], code(tried(I), call(0), number(1), END)), function (error) { return error === 5; });
quiet();
is(7, 'try without a catch and no throw', one(1, [], code(number(10), tried(I), call(0), number(1), END, ADD)), 11);

// 8: a trap or a stack's overflow is caught by no catch.
function isTrap(error) { return error instanceof W.RuntimeError; }
function isOverflow(error) { return error instanceof RangeError; }
var trapping = [
	['unreachable', UNREACHABLE, isTrap],
	['division', code(number(1), number(0), DIV, DROP), isTrap],
];
trapping.forEach(function (entry) {
	throws(8, 'catch_all of ' + entry[0], one(0, [], code(tried(V), entry[1], CATCH_ALL, END)), entry[2]);
	throws(8, 'catch of ' + entry[0], one(0, [], code(tried(V), entry[1], catching(1), END)), entry[2]);
});
throws(8, 'catch_all of an overflow', one(0, [], code(tried(V), call(2), CATCH_ALL, END), [{ type: 0, body: code(call(2)) }]), isOverflow);
var trapper = one(0, [], UNREACHABLE);
var trapped;
try {
	trapper();
} catch (error) {
	trapped = error;
}
var passing = one(1, [], code(tried(I), call(0), number(1), CATCH_ALL, number(42), END));
raising(trapped);
throws(8, 'a trap thrown again by a script', passing, isTrap);
raising(Object.create(trapped));
is(8, 'an object of a trap as prototype', passing, 42);
raising(new W.RuntimeError('made by the page'));
is(8, 'a RuntimeError of the page', passing, 42);

// 9: a catch sees the locals as they were when the throw happened.
raising(1);
is(9, 'local set before and after', one(1, [I], code(tried(V), number(1), set(0), call(0), number(2), set(0), CATCH_ALL, END, get(0))), 1);
is(9, 'local set of an operation before', one(1, [I], code(number(40), set(0), tried(V), get(0), number(2), ADD, set(0), call(0), number(7), set(0), CATCH_ALL, END, get(0))), 42);
is(9, 'local tee before', one(1, [I], code(tried(V), number(3), tee(0), DROP, call(0), CATCH_ALL, END, get(0))), 3);
quiet();
is(9, 'local without a throw', one(1, [I], code(tried(V), number(1), set(0), call(0), number(2), set(0), CATCH_ALL, END, get(0))), 2);

// 10: what the body pushed is thrown away, what was below the try stays.
raising(1);
var pushed = code(tried(I), number(100), number(200), number(300), call(0), DROP, DROP, DROP, number(1), CATCH_ALL, number(2), END);
is(10, 'thrown away', one(1, [], code(number(1000), pushed, ADD)), 1002);
quiet();
is(10, 'kept without a throw', one(1, [], code(number(1000), pushed, ADD)), 1001);

// 11: a try in code that is not reached is checked but not run.
is(11, 'after return', one(1, [], code(number(5), [0x0f], tried(V), call(0), catching(0), DROP, END)), 5);
is(11, 'after br', one(1, [], code(block(I), number(6), br(0), tried(V), thrown(1), CATCH_ALL, rethrow(0), END, END)), 6);
is(11, 'delegate after br', one(1, [], code(block(I), number(8), br(0), tried(V), delegate(0), END)), 8);
throws(11, 'unreachable before', one(0, [], code(UNREACHABLE, tried(V), catching(0), DROP, CATCH_ALL, END)), isTrap);

// 13: the forms that are refused.
function refused(name, body, text) {
	var spec = { types: types, tags: [0, 2], functions: [{ type: 0, body: body }] };
	throws(13, name, function () { compiled(spec); }, function (error) {
		return error instanceof W.CompileError && error.message.indexOf(text) >= 0;
	});
}
function accepted(name, body) {
	var spec = { types: types, tags: [0, 2], functions: [{ type: 0, body: body }] };
	is(13, name, function () { return Object.prototype.toString.call(compiled(spec)); }, '[object WebAssembly.Module]');
}
refused('catch outside', code(catching(0)), 'catch does not match a try');
refused('catch in a block', code(block(V), catching(0), END), 'catch does not match a try');
refused('catch_all outside', code(CATCH_ALL), 'catch-all does not match a try');
refused('catch after catch_all', code(tried(V), CATCH_ALL, catching(0), END), 'catch after catch-all for try');
refused('catch_all twice', code(tried(V), CATCH_ALL, CATCH_ALL, END), 'catch-all already present for try');
refused('delegate after catch', code(tried(V), catching(0), delegate(0)), 'delegate does not match a try');
refused('delegate without a try', code(block(V), delegate(0), END), 'delegate does not match a try');
refused('rethrow outside', code(rethrow(0)), 'rethrow not targeting catch or catch-all');
refused('rethrow in the body', code(tried(V), rethrow(0), CATCH_ALL, END), 'rethrow not targeting catch or catch-all');
refused('rethrow of a block in a catch', code(tried(V), CATCH_ALL, block(V), rethrow(0), END, END), 'rethrow not targeting catch or catch-all');
refused('rethrow too deep', code(tried(V), CATCH_ALL, rethrow(2), END), '');
refused('delegate too deep', code(tried(V), delegate(1)), 'invalid branch depth: 1');
refused('delegate far too deep', code(tried(V), delegate(4000000000)), 'invalid branch depth: 4000000000');
refused('unknown tag', code(tried(V), catching(2), END), '');
refused('unknown tag thrown', code(thrown(2)), '');
refused('else in a try', code(tried(V), ELSE, END), 'else');
refused('throw without its values', code(thrown(1)), '');
refused('catch values left', code(tried(V), catching(1), number(1), END), '');
accepted('try alone', code(tried(V), END));
accepted('delegate 0', code(tried(V), delegate(0)));
accepted('delegate to a block', code(block(V), tried(V), delegate(0), END));
accepted('delegate to a loop', code(loop(V), tried(V), delegate(1), END));
accepted('delegate to a catch', code(tried(V), CATCH_ALL, tried(V), delegate(0), END));
accepted('rethrow in a nested block', code(tried(V), CATCH_ALL, block(V), rethrow(1), END, END));
accepted('rethrow in a try in a catch', code(tried(V), CATCH_ALL, tried(V), rethrow(1), END, END));

// j: what JavaScript throws, at a catch_all, a catch of a tag and a catch of JSTag.
function handled(kind, tag, body) {
	var clause = kind === 'all' ? code(CATCH_ALL, number(42)) : code(catching(0), DROP, number(43));
	var signature = tag === W.JSTag ? [[ER], []] : [[I], []];
	var made = build({
		types: [[[], []], [[], [I]], signature],
		imports: [['f', 'func', 0], ['t', 'tag', 2]],
		functions: [{ type: 1, body: code(tried(I), body || call(0), number(1), clause, END) }],
		exports: [['g', 'func', 1]],
	}, { f: current.f, t: tag });
	return made.g;
}
function overflow() { overflow(); }
var deep = one(0, [], code(call(2)), [{ type: 0, body: code(call(2)) }]);
var E1 = new W.Exception(T0, [7]);
var thrownBy = {
	null: function () { throw null; },
	undefined: function () { throw undefined; },
	number: function () { throw 5; },
	error: function () { throw new Error('x'); },
	runtime: function () { throw new W.RuntimeError('made by the page'); },
	trapped: function () { throw trapped; },
	trap: trapper,
	throughjs: function () { trapper(); },
	cloned: function () { throw Object.create(trapped); },
	overflow: overflow,
	deep: deep,
	tagged: function () { throw E1; },
	range: function () { throw new RangeError('x'); },
	nothing: function () {},
};
function at(kind, tag, name, body) {
	current.f = thrownBy[name] || function () {};
	return handled(kind, tag, body);
}
['null', 'undefined', 'number', 'error', 'runtime', 'cloned', 'tagged', 'range'].forEach(function (name) {
	is('j', 'catch_all ' + name, at('all', T0, name), 42);
});
['trapped', 'trap', 'throughjs'].forEach(function (name) {
	throws('j', 'catch_all ' + name, at('all', T0, name), isTrap);
});
['overflow', 'deep'].forEach(function (name) {
	throws('j', 'catch_all ' + name, at('all', T0, name), isOverflow);
});
is('j', 'catch_all nothing', at('all', T0, 'nothing'), 1);
throws('j', 'catch tag number', at('tag', T0, 'number'), function (error) { return error === 5; });
is('j', 'catch tag tagged', at('tag', T0, 'tagged'), 43);
throws('j', 'catch tag trap', at('tag', T0, 'trap'), isTrap);
throws('j', 'catch tag error', at('tag', T0, 'error'), function (error) { return error.message === 'x'; });
['number', 'null', 'undefined'].forEach(function (name) {
	is('j', 'catch JSTag ' + name, at('tag', W.JSTag, name), 43);
});
throws('j', 'catch JSTag tagged', at('tag', W.JSTag, 'tagged'), function (error) { return error === E1; });
throws('j', 'catch JSTag trap', at('tag', W.JSTag, 'trap'), isTrap);
throws('j', 'catch JSTag overflow', at('tag', W.JSTag, 'overflow'), isOverflow);
throws('j', 'catch_all own unreachable', at('all', T0, 'nothing', UNREACHABLE), isTrap);
throws('j', 'catch_all own division', at('all', T0, 'nothing', code(number(1), number(0), DIV, DROP)), isTrap);
is('j', 'catch own throw', at('tag', T0, 'nothing', code(number(9), thrown(0))), 43);

// j: a JSTag catch takes the value itself; rethrowing it keeps it.
var jsTags = build({
	types: [[[], []], [[], [ER]], [[ER], []]],
	imports: [['f', 'func', 0], ['t', 'tag', 2]],
	functions: [{ type: 1, body: code(tried(ER), call(0), [0xd0, ER], catching(0), END) }],
	exports: [['g', 'func', 1]],
}, { f: raise, t: W.JSTag }).g;
var passedOn = { b: 2 };
[null, undefined, 0, passedOn, 'x'].forEach(function (value, index) {
	raising(value);
	is('j', 'JSTag gives the value ' + index, function () { return jsTags(); }, value);
});
var sent = build({
	types: [[[], []], [[ER], []]],
	imports: [['t', 'tag', 1]],
	functions: [{ type: 1, body: code(get(0), thrown(0)) }],
	exports: [['g', 'func', 0]],
}, { t: W.JSTag }).g;
[null, undefined, 5, passedOn].forEach(function (value, index) {
	throws('j', 'throw of JSTag ' + index, function () { sent(value); }, function (error) { return error === value; });
});
var tagged = build({
	types: [[[I], []]],
	tags: [0],
	functions: [{ type: 0, body: code(get(0), thrown(0)) }],
	exports: [['g', 'func', 0], ['t', 'tag', 0]],
});
is('j', 'a thrown exception', function () {
	try {
		tagged.g(77);
	} catch (error) {
		return [error instanceof W.Exception, error.is(tagged.t), error.getArg(tagged.t, 0), String(error.stack), String(error)];
	}
	return [];
}, [true, true, 77, 'undefined', '[object WebAssembly.Exception]']);

// s: numbers and references below a try survive a body that writes the same places.
var held = [{ first: 1 }, { second: 2 }];
var keeping = build({
	types: [[[], []], [[ER, ER, I], [ER, ER, I]]],
	imports: [['g', 'func', 0]],
	functions: [{
		type: 1,
		body: code(get(0), get(1), number(10), number(20), get(2),
		    tried(V), number(901), number(902), number(903), get(1), get(0), call(0), DROP, DROP, DROP, DROP, DROP, CATCH_ALL, END,
		    ADD, ADD),
	}],
	exports: [['f', 'func', 1]],
}, { g: raise }).f;
raising(1);
is('s', 'below a thrown body', function () { return keeping(held[0], held[1], 5); }, [held[0], held[1], 35]);
quiet();
is('s', 'below a body without a throw', function () { return keeping(held[0], held[1], 6); }, [held[0], held[1], 36]);

// v: a block's parameters and several results, leaving a catch by every branch.
var exits = [
	['end', function () { return []; }],
	['br', function () { return br(0); }],
	['br_if', function () { return code(get(0), brIf(0)); }],
	['br_table', function () { return code(get(0), brTable([0, 0], 0)); }],
];
var vTag = new W.Tag({ parameters: ['i32', 'i32', 'externref'] });
var refA = { a: 1 }, refB = { b: 1 };
(function () {
	// The type of the tag is [i32, i32, externref].
	var tagType = [[I, I, ER], []];
	// What a catch or the body leaves is put away, then given back as 5000 + 30 + 40 - 40 and the references.
	exits.forEach(function (exit) {
		[false, true].forEach(function (outer) {
			[0, 1].forEach(function (way) {
				var f = build({
					types: [[[], []], [[I, ER, ER], [I, ER, ER]], [[], [I, I, ER, ER]], tagType],
					imports: [['g', 'func', 0], ['t', 'tag', 3]],
					functions: [{
						type: 1,
						locals: [I, I, ER, ER],
						body: code(
						    number(5000),
						    outer ? block(2) : [], tried(2), call(0), number(1), number(2), get(1), get(2),
						    catching(0), get(2), outer ? code(get(0), brIf(1)) : [], exit[1](), END,
						    outer ? END : [],
						    set(6), set(5), set(4), set(3),
						    get(3), ADD, get(4), ADD, number(40), SUB, get(5), get(6)),
					}],
					exports: [['f', 'func', 1]],
				}, { g: raise, t: vTag }).f;
				raising(new W.Exception(vTag, [30, 40, refA]));
				var name = exit[0] + (outer ? ' from outside' : '') + ' ' + way;
				is('v', name, function () { return f(way, refB, refB); }, [5030, refA, refB]);
			});
		});
	});
})();
var pairs = build({
	types: [[[], []], [[I, ER, ER], [ER, ER]], [[], [ER, ER]]],
	imports: [['g', 'func', 0], ['t', 'tag', 0]],
	functions: [{
		type: 1,
		body: code(tried(2), call(0), get(1), get(2), catching(0), get(2), get(1), CATCH_ALL, get(1), get(1), END),
	}],
	exports: [['f', 'func', 1]],
}, { g: raise, t: T1 }).f;
quiet();
is('v', 'two references without a throw', function () { return pairs(0, refA, refB); }, [refA, refB]);
raising(new W.Exception(T1, []));
is('v', 'two references from a catch', function () { return pairs(0, refA, refB); }, [refB, refA]);
raising(3);
is('v', 'two references from a catch_all', function () { return pairs(0, refA, refB); }, [refA, refA]);

// l: a try in a loop, entered a million times and thrown in ten thousand times.
function looping(body) {
	// local 0 the count left, local 1 the sum.
	return one(3, [I], code(
	    loop(V),
	      tried(V), body, CATCH_ALL, get(1), number(1), ADD, set(1), END,
	      get(0), number(1), SUB, tee(0), brIf(0),
	    END,
	    get(1)));
}
quiet();
is('l', 'a million entries', function () { return looping(code(get(1), number(1), ADD, set(1)))(1000000); }, 1000000);
raising(1);
is('l', 'ten thousand throws of a script', function () { return looping(call(0))(10000); }, 10000);
is('l', 'ten thousand throws of the module', function () { return looping(thrown(1))(10000); }, 10000);

// n: catches in catches, and rethrows of each.
function nested(depth) {
	return one(0, [], code(
	    tried(V), thrown(0 + 1),
	    catching(1),
	      tried(V), thrown(2),
	      catching(2),
	        tried(V), call(0),
	        CATCH_ALL, rethrow(depth),
	        END,
	      END,
	    END));
}
var deepest = new W.Exception(T0, [1]);
raising(deepest);
throws('n', 'rethrow 0', nested(0), function (error) { return error === deepest; });
throws('n', 'rethrow 1', nested(1), function (error) { return error instanceof W.Exception && error.is(T2); });
throws('n', 'rethrow 2', nested(2), function (error) { return error instanceof W.Exception && error.is(T1); });
var twoHeld = one(1, [], code(
    tried(I), thrown(1), number(0),
    catching(1),
      tried(I), number(5), thrown(0), number(0),
      catching(0),
        tried(I), thrown(2), number(0), catching(2), number(7), END, ADD,
      END,
    END));
quiet();
is('n', 'values of catches in catches', twoHeld, 12);

// d: rows of delegations, and the time of translating them.
raising(5);
var chain = one(1, [], code(
    tried(I),
      tried(V), tried(V), tried(V), tried(V), call(0), delegate(3), delegate(2), delegate(1), delegate(0),
      number(1),
    CATCH_ALL, number(50), END));
is('d', 'four delegations to one try', chain, 50);
is('d', 'to a try without a catch', one(1, [], code(
    tried(I), tried(V), tried(V), call(0), delegate(0), END, number(1), CATCH_ALL, number(51), END)), 51);
is('d', 'to a try closed by a delegation', one(1, [], code(
    tried(I),
      tried(I),
        tried(V), tried(V), call(0), delegate(0), delegate(0),
        number(1),
      CATCH_ALL, number(52), END,
    CATCH_ALL, number(53), END)), 52);
throws('d', 'out of the function', one(1, [], code(tried(I), tried(V), call(0), delegate(1), number(1), CATCH_ALL, number(54), END)), function (error) { return error === 5; });
var outside = one(1, [], code(block(I), tried(I), call(0), number(1), delegate(1), END));
throws('d', 'past a block', outside, function (error) { return error === 5; });
is('d', 'an outer handler after an inner delegation', one(1, [], code(
    tried(I), tried(V), call(0), delegate(0), number(1), catching(0), CATCH_ALL, number(55), END)), 55);

function timed(name, body, want) {
	var f = one(1, [], body);
	var before = Date.now();
	var got;
	try {
		got = f();
	} catch (error) {
		got = describe(error);
	}
	var spent = Date.now() - before;
	report('d', name, same(got, want) && spent < 1000, 'got ' + show(got) + ' in ' + spent + ' ms');
}
var levels = 100000;
var nest = [];
for (var i = 0; i < levels; i++)
	append(nest, tried(V));
append(nest, call(0));
for (var j = 0; j < levels; j++)
	append(nest, delegate(0));
append(nest, number(1));
quiet();
timed('a hundred thousand nested delegations', nest, 1);
raising(5);
timed('a hundred thousand nested delegations thrown', nest, 'thrown 5');
var wide = [];
for (var k = 0; k < levels; k++)
	append(wide, block(V));
for (var m = 0; m < levels; m++)
	append(wide, code(tried(V), call(0), delegate(0)));
for (var n = 0; n < levels; n++)
	append(wide, END);
append(wide, number(1));
quiet();
timed('a hundred thousand delegations to a block', wide, 1);

// t: an exception of a script passes several frames of the module and of the script.
var chainCalls;
var throwing = { value: undefined };
var through = build({
	types: [[[], []], [[I], []]],
	imports: [['up', 'func', 1], ['boom', 'func', 0]],
	functions: [{ type: 1, body: code(tried(V), get(0), ifThen(V), get(0), number(1), SUB, call(0), ELSE, call(1), END, CATCH_ALL, rethrow(0), END) }],
	exports: [['h', 'func', 2]],
}, { up: function (n) { chainCalls.h(n); }, boom: function () { throw throwing.value; } });
chainCalls = through;
[{ c: 3 }, null, undefined, 9, new W.Exception(T1, [])].forEach(function (value, index) {
	throwing.value = value;
	throws('t', 'four deep ' + index, function () { through.h(4); }, function (error) { return error === value; });
});

// w: a tag of a thousand parameters, numbers and references alternating.
var params = [], names = [], values = [], expected = 0;
for (var p = 0; p < 1000; p++) {
	params.push(p % 2 === 0 ? I : ER);
	names.push(p % 2 === 0 ? 'i32' : 'externref');
	values.push(p % 2 === 0 ? p : (p % 4 === 1 ? null : { at: p }));
	expected += p % 2 === 0 ? p : (p % 4 === 1 ? 1 : 0);
}
var wideTag = new W.Tag({ parameters: names });
var pushing = [];
for (var q = 0; q < 1000; q++)
	append(pushing, get(q));
var adding = [];
for (var r = 999; r >= 0; r--) {
	if (r % 2 === 1)
		append(adding, IS_NULL);
	append(adding, code(get(1000), ADD, set(1000)));
}
var wideModule = build({
	types: [[params, [I]], [params, []]],
	imports: [['t', 'tag', 1]],
	functions: [{ type: 0, locals: [I], body: code(tried(I), pushing, thrown(0), catching(0), adding, get(1000), END) }],
	exports: [['f', 'func', 0]],
}, { t: wideTag }).f;
is('w', 'a thousand values caught', function () { return wideModule.apply(null, values); }, expected);
var wideThrow = build({
	types: [[params, []]],
	imports: [['t', 'tag', 0]],
	functions: [{ type: 0, body: code(pushing, thrown(0)) }],
	exports: [['f', 'func', 0]],
}, { t: wideTag }).f;
is('w', 'a thousand values thrown to a script', function () {
	try {
		wideThrow.apply(null, values);
	} catch (error) {
		return [error.getArg(wideTag, 0), error.getArg(wideTag, 1), error.getArg(wideTag, 998), error.getArg(wideTag, 999) === values[999]];
	}
	return [];
}, [0, null, 998, true]);

// r: random nests of try, block, loop, catch and delegate, each against a small interpreter written here.
var seed = 0x2545;
function random(limit) {
	seed = (Math.imul(seed, 1103515245) + 12345) >>> 0;
	return (seed >>> 8) % limit;
}

// A nest of statements at a label level; labels says what each enclosing label is, the function's first.
function statements(labels, depth) {
	var list = [];
	var count = 1 + random(3);
	for (var i = 0; i < count; i++)
		list.push(statement(labels, depth));
	return list;
}
function statement(labels, depth) {
	var pick = random(depth >= 6 ? 4 : 11);
	var level = labels.length;
	if (pick === 0)
		return { kind: 'mark', value: 1 + random(50) };
	if (pick === 1)
		return { kind: 'throw', tag: random(3), value: 1 + random(50) };
	if (pick === 2)
		return { kind: 'call', what: random(4), value: 1 + random(50) };
	if (pick === 3) {
		// A branch out, when a bit of the sum is set, to a label that is no loop.
		var targets = [];
		var rethrows = [];
		for (var t = 1; t < level; t++) {
			if (labels[t] !== 'loop')
				targets.push(level - 1 - t);
			if (labels[t] === 'catch')
				rethrows.push(level - 1 - t);
		}
		if (rethrows.length && random(2) === 0)
			return { kind: 'rethrow', label: rethrows[random(rethrows.length)], bit: random(5) };
		if (targets.length)
			return { kind: 'branch', label: targets[random(targets.length)], bit: random(5) };
		return { kind: 'mark', value: 7 };
	}
	if (pick === 4)
		return { kind: 'block', body: statements(labels.concat('block'), depth + 1) };
	if (pick === 5) {
		var loops = labels.filter(function (l) { return l === 'loop'; }).length;
		if (loops >= 2)
			return { kind: 'mark', value: 3 };
		return { kind: 'loop', slot: loops, times: 1 + random(3), body: statements(labels.concat('loop'), depth + 1) };
	}
	if (pick === 6)
		return { kind: 'delegate', body: statements(labels.concat('try'), depth + 1), depth: random(level) };
	var node = { kind: 'try', body: statements(labels.concat('try'), depth + 1), catches: [], all: null };
	var clauses = random(3);
	for (var c = 0; c < clauses; c++)
		node.catches.push({ tag: random(3), body: statements(labels.concat('catch'), depth + 1) });
	if (random(2) === 0)
		node.all = statements(labels.concat('catch'), depth + 1);
	return node;
}

// The bytes of statements: local 0 the sum, locals 1 and 2 the loops' counts.
function mix(value) {
	return code(get(0), number(31), MUL, number(value), ADD, set(0));
}
function emit(out, list, level) {
	list.forEach(function (node) {
		if (node.kind === 'mark') {
			append(out, mix(node.value));
		} else if (node.kind === 'throw') {
			append(out, code(number(node.value), thrown(node.tag)));
		} else if (node.kind === 'call') {
			append(out, code(number(node.what * 100 + node.value), call(0)));
		} else if (node.kind === 'branch') {
			append(out, code(get(0), number(node.bit), [0x76], number(1), AND, brIf(node.label)));
		} else if (node.kind === 'rethrow') {
			// Rethrows only when the bit is set.
			append(out, code(get(0), number(node.bit), [0x76], number(1), AND, ifThen(V), rethrow(node.label + 1), END));
		} else if (node.kind === 'block') {
			append(out, block(V));
			emit(out, node.body, level + 1);
			append(out, END);
		} else if (node.kind === 'loop') {
			append(out, code(number(node.times), set(1 + node.slot), loop(V)));
			emit(out, node.body, level + 1);
			append(out, code(get(1 + node.slot), number(1), SUB, tee(1 + node.slot), brIf(0), END));
		} else if (node.kind === 'delegate') {
			append(out, tried(V));
			emit(out, node.body, level + 1);
			append(out, delegate(node.depth));
		} else {
			append(out, tried(V));
			emit(out, node.body, level + 1);
			node.catches.forEach(function (clause) {
				append(out, catching(clause.tag));
				append(out, code(get(0), ADD, set(0)));
				emit(out, clause.body, level + 1);
			});
			if (node.all) {
				append(out, CATCH_ALL);
				emit(out, node.all, level + 1);
			}
			append(out, END);
		}
	});
}

// The same statements run here.  A thrown signal has the value and the highest label level whose try may take it.
function Thrown(exception, ceiling) {
	this.exception = exception;
	this.ceiling = ceiling;
}
function Branch(level) {
	this.level = level;
}
function run(state, list, level, caught) {
	for (var i = 0; i < list.length; i++) {
		var node = list[i];
		if (node.kind === 'mark') {
			state.sum = (Math.imul(state.sum, 31) + node.value) | 0;
		} else if (node.kind === 'throw') {
			throw new Thrown({ tag: node.tag, value: node.value }, Infinity);
		} else if (node.kind === 'call') {
			var what = node.what;
			if (what === 0)
				throw new Thrown({ tag: node.value % 3, value: node.value }, Infinity);
			if (what === 1)
				throw new Thrown({ tag: -1, value: node.value }, Infinity);
		} else if (node.kind === 'branch') {
			if ((state.sum >>> node.bit) & 1)
				throw new Branch(level - 1 - node.label);
		} else if (node.kind === 'rethrow') {
			if ((state.sum >>> node.bit) & 1)
				throw new Thrown(caught[level - 1 - node.label], Infinity);
		} else {
			// The label of this statement is level.
			try {
				if (node.kind === 'loop') {
					state.counts[node.slot] = node.times;
					do {
						run(state, node.body, level + 1, caught);
						state.counts[node.slot]--;
					} while (state.counts[node.slot] !== 0);
				} else if (node.kind === 'block') {
					run(state, node.body, level + 1, caught);
				} else if (node.kind === 'delegate') {
					try {
						run(state, node.body, level + 1, caught);
					} catch (signal) {
						if (signal instanceof Thrown && level <= signal.ceiling)
							signal.ceiling = level - 1 - node.depth;
						throw signal;
					}
				} else {
					try {
						run(state, node.body, level + 1, caught);
					} catch (signal) {
						if (!(signal instanceof Thrown) || level > signal.ceiling)
							throw signal;
						var clause = null;
						for (var c = 0; c < node.catches.length && clause === null; c++) {
							if (node.catches[c].tag === signal.exception.tag)
								clause = node.catches[c];
						}
						var within = caught.slice();
						within[level] = signal.exception;
						if (clause !== null) {
							state.sum = (signal.exception.value + state.sum) | 0;
							run(state, clause.body, level + 1, within);
						} else if (node.all) {
							run(state, node.all, level + 1, within);
						} else {
							throw signal;
						}
					}
				}
			} catch (signal) {
				if (!(signal instanceof Branch) || signal.level !== level)
					throw signal;
			}
		}
	}
}

var rTags = [new W.Tag({ parameters: ['i32'] }), new W.Tag({ parameters: ['i32'] }), new W.Tag({ parameters: ['i32'] })];
function rCall(x) {
	var what = Math.floor(x / 100), value = x % 100;
	if (what === 0)
		throw new W.Exception(rTags[value % 3], [value]);
	if (what === 1)
		throw value;
}
var randomFailures = [];
var randomCount = 2000;
var thrownOut = 0, caughtOut = 0;
for (var c = 0; c < randomCount; c++) {
	// The whole is in a try that takes what would leave, so that most cases give a sum.
	var program = statements(['func', 'try'], 0);
	var body = [];
	append(body, tried(V));
	emit(body, program, 2);
	append(body, code(CATCH_ALL, mix(99), END, get(0)));
	var got, want;
	try {
		var made = build({
			types: [[[], [I]], [[I], []]],
			imports: [['call', 'func', 1], ['t0', 'tag', 1], ['t1', 'tag', 1], ['t2', 'tag', 1]],
			functions: [{ type: 0, locals: [I, I, I], body: body }],
			exports: [['f', 'func', 1]],
		}, { call: rCall, t0: rTags[0], t1: rTags[1], t2: rTags[2] });
		try {
			got = 'gave ' + made.f();
		} catch (error) {
			got = 'threw ' + (error instanceof W.Exception ? rTags.findIndex(function (t) { return error.is(t); }) + ':' + error.getArg(rTags[rTags.findIndex(function (t) { return error.is(t); })], 0) : 'js:' + error);
		}
	} catch (error) {
		got = 'no module: ' + error.message;
	}
	var state = { sum: 0, counts: [0, 0] };
	var wrapper = { kind: 'try', body: program, catches: [], all: [{ kind: 'mark', value: 99 }] };
	try {
		run(state, [wrapper], 1, []);
		want = 'gave ' + state.sum;
		caughtOut++;
	} catch (signal) {
		if (!(signal instanceof Thrown))
			throw signal;
		want = 'threw ' + (signal.exception.tag < 0 ? 'js:' : signal.exception.tag + ':') + signal.exception.value;
		thrownOut++;
	}
	if (got !== want && randomFailures.length < 4)
		randomFailures.push('case ' + c + ' got ' + got + ' want ' + want + ' ' + JSON.stringify(program));
}
report('r', randomCount + ' random nests (' + caughtOut + ' gave, ' + thrownOut + ' threw)', randomFailures.length === 0, randomFailures.join('; '));

print('DONE');
