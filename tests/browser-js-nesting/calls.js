/*
 * How deep scripts, natives and Proxies nest in each other before the RangeError of a stack overflow.
 * A line starts with FAIL where a count is not reached.
 */
var failed = 0;
function tell(passed, text) { if (!passed) failed++; print((passed ? "pass " : "FAIL ") + text); }

/* Each step calls the next one from inside a native or a trap: as many as this fit, and the error is the stack's. */
var LEAST = 800;
function dive(name, step) {
	var depth = 0, told = "no error";
	function next() { depth++; if (depth < 50000) step(next); }
	try { next(); } catch (error) { told = error.name + ": " + error.message; }
	tell(depth >= LEAST && told === "RangeError: Maximum call stack size exceeded", name + " " + (depth >= LEAST) + " " + told);
}
/* A chain of count Proxies: a long one is the same error, a shorter one is none. */
function chain(name, make, use) {
	[1000, 100000].forEach(function (count) {
		var value = make(), index, told = "no error";
		for (index = 0; index < count; index++) value = make(value);
		try { use(value); } catch (error) { told = error.name + ": " + error.message; }
		tell(told === (count === 1000 ? "no error" : "RangeError: Maximum call stack size exceeded"), name + " " + count + " " + told);
	});
}
dive("sort", function (next) { [2, 1].sort(function () { next(); return 0; }); });
dive("forEach", function (next) { [1].forEach(function () { next(); }); });
dive("map", function (next) { [1].map(function () { next(); }); });
dive("reduce", function (next) { [1, 2].reduce(function () { next(); }); });
dive("replace", function (next) { "a".replace("a", function () { next(); return ""; }); });
dive("replaceRegExp", function (next) { "a".replace(/a/, function () { next(); return ""; }); });
dive("toString", function (next) { String({ toString: function () { next(); return ""; } }); });
dive("valueOf", function (next) { +{ valueOf: function () { next(); return 1; } }; });
dive("toPrimitive", function (next) { var o = {}; o[Symbol.toPrimitive] = function () { next(); return 1; }; o + 1; });
dive("getter", function (next) { ({ get a() { next(); return 1; } }).a; });
dive("setter", function (next) { ({ set a(v) { next(); } }).a = 1; });
dive("call", function (next) { next.call(null); });
dive("apply", function (next) { next.apply(null, []); });
dive("bind", function (next) { next.bind(null)(); });
dive("reflectApply", function (next) { Reflect.apply(next, null, []); });
dive("construct", function (next) { new (function () { next(); })(); });
dive("reflectConstruct", function (next) { Reflect.construct(function () { next(); }, []); });
dive("proxyGet", function (next) { new Proxy({}, { get: function () { next(); } }).a; });
dive("proxySet", function (next) { new Proxy({}, { set: function () { next(); return true; } }).a = 1; });
dive("proxyHas", function (next) { "a" in new Proxy({}, { has: function () { next(); return true; } }); });
dive("proxyApply", function (next) { new Proxy(function () {}, { apply: function () { next(); } })(); });
dive("proxyConstruct", function (next) { new (new Proxy(function () {}, { construct: function () { next(); return {}; } }))(); });
dive("proxyOwnKeys", function (next) { Object.keys(new Proxy({}, { ownKeys: function () { next(); return []; } })); });
dive("proxyGetPrototype", function (next) { Object.getPrototypeOf(new Proxy({}, { getPrototypeOf: function () { next(); return null; } })); });
dive("proxyDefine", function (next) { Object.defineProperty(new Proxy({}, { defineProperty: function () { next(); return true; } }), "a", {}); });
dive("generator", function (next) { var g = (function* () { next(); })(); g.next(); });
dive("generatorFor", function (next) { for (var x of (function* () { next(); yield 1; })()) { } });
dive("iterator", function (next) { Array.from({ [Symbol.iterator]: function () { return { next: function () { next(); return { done: true }; } }; } }); });
dive("eval", function (next) { eval("next()"); });
dive("indirectEval", function (next) { globalThis.nextOne = next; (0, eval)("nextOne()"); });
dive("Function", function (next) { Function("next", "next()")(next); });
dive("stringify", function (next) { JSON.stringify({ toJSON: function () { next(); return 1; } }); });
dive("reviver", function (next) { JSON.parse("1", function () { next(); return 1; }); });
dive("instanceof", function (next) { var c = {}; Object.defineProperty(c, Symbol.hasInstance, { value: function () { next(); return true; } }); 1 instanceof c; });
dive("taggedConcat", function (next) { [{ get length() { next(); return 0; }, [Symbol.isConcatSpreadable]: true }].concat.call([], { get length() { next(); return 0; }, [Symbol.isConcatSpreadable]: true }); });
dive("mapForEach", function (next) { new Map([[1, 1]]).forEach(function () { next(); }); });
dive("typedSort", function (next) { new Uint8Array(2).sort(function () { next(); return 0; }); });
dive("arrayJoin", function (next) { [{ toString: function () { next(); return ""; } }].join(); });
dive("dateToJSON", function (next) { new Date({ valueOf: function () { next(); return 1; } }); });
dive("regexpExec", function (next) { var r = /a/; r.exec = function () { next(); return null; }; r.test("a"); });
dive("class", function (next) { class A { constructor() { next(); } } class B extends A { } new B(); });
dive("field", function (next) { class A { a = next(); } new A(); });
dive("template", function (next) { `${{ toString: function () { next(); return ""; } }}`; });

function proxied(value) { return value === undefined ? {} : new Proxy(value, {}); }
function inherited(value) { return value === undefined ? {} : Object.create(new Proxy(value, {})); }
chain("get", proxied, function (proxy) { proxy.a; });
chain("set", proxied, function (proxy) { proxy.a = 1; });
chain("has", proxied, function (proxy) { "a" in proxy; });
chain("delete", proxied, function (proxy) { delete proxy.a; });
chain("keys", proxied, function (proxy) { Object.keys(proxy); });
chain("prototype", proxied, function (proxy) { Object.getPrototypeOf(proxy); });
chain("setPrototype", proxied, function (proxy) { Object.setPrototypeOf(proxy, null); });
chain("extensible", proxied, function (proxy) { Object.isExtensible(proxy); });
chain("define", proxied, function (proxy) { Object.defineProperty(proxy, "a", { value: 1, configurable: true }); });
chain("descriptor", proxied, function (proxy) { Object.getOwnPropertyDescriptor(proxy, "a"); });
chain("inherited", inherited, function (object) { object.a; });

/* After an overflow there is as much room as before. */
function depthOf() { var depth = 0; function next() { depth++; [1].forEach(next); } try { next(); } catch (error) { } return depth; }
depthOf();
tell(depthOf() >= LEAST, "as deep again after an overflow");
print(failed === 0 ? "calls: PASS" : "calls: FAIL " + failed);
