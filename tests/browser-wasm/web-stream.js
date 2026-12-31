// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// WebAssembly.compileStreaming and WebAssembly.instantiateStreaming, in a window and in a Worker: what each answers for
// each kind of source.  "case" in the query names what the run checks: "stream" the whole of the two without a policy,
// "refuse" and "wasm" the two under a Content-Security-Policy that refuses and that allows WebAssembly (the policy is in
// the response's headers).  "other" in the query is a server of another origin that allows nothing to be read.  The
// expectations are written out here.  Prints WASMWEB PASS name / WASMWEB FAIL name got ... want ..., and WASMWEB DONE.

(function () {
	var inWindow = typeof document !== 'undefined';
	var where = inWindow ? 'page' : 'worker';
	var query = new URLSearchParams(location.search);
	var name = query.get('case');
	var other = query.get('other');
	var W = WebAssembly;
	var METHODS = ['compileStreaming', 'instantiateStreaming'];

	// Where a line is said: the console in a window, the page that made the Worker in a Worker.
	function say(line) {
		if (inWindow)
			console.log(line);
		else
			postMessage(line);
	}

	function is(what, got, wanted) {
		var label = name + ' ' + where + ' ' + what;
		if (got === wanted)
			say('WASMWEB PASS ' + label);
		else
			say('WASMWEB FAIL ' + label + ' got ' + got + ' want ' + wanted);
	}

	// What a rejection is: its class as this realm knows it and its message.
	function described(error) {
		if (error instanceof DOMException)
			return 'DOMException ' + error.name;
		if (error instanceof W.CompileError)
			return 'CompileError: ' + error.message;
		if (error instanceof W.LinkError)
			return 'LinkError: ' + error.message;
		if (error instanceof TypeError)
			return 'TypeError: ' + error.message;
		if (error instanceof RangeError)
			return 'RangeError: ' + error.message;
		return String(error);
	}

	function wait(ms) {
		return new Promise(function (resolve) { setTimeout(resolve, ms); });
	}

	// How a call ends: 'ok', what it rejected with, or 'no answer'.  A throw of the call itself ends it too.
	function settled(call) {
		var made = new Promise(function (resolve) { resolve(typeof call === 'function' ? call() : call); });
		var answer = made.then(function () { return 'ok'; }, described);
		var timer;
		var none = new Promise(function (resolve) { timer = setTimeout(resolve, 30000, 'no answer'); });
		return Promise.race([answer, none]).then(function (how) {
			clearTimeout(timer);
			return how;
		});
	}

	var PREFIX = "Failed to execute 'compile' on 'WebAssembly': ";
	var NOT_A_RESPONSE = 'TypeError: ' + PREFIX + 'An argument must be provided, which must be a Response or Promise<Response> object';
	var BAD_STATUS = 'TypeError: ' + PREFIX + 'HTTP status code is not ok';
	var BAD_TYPE = 'TypeError: ' + PREFIX + "Incorrect response MIME type. Expected 'application/wasm'.";
	var ALREADY_READ = 'TypeError: ' + PREFIX + 'Cannot compile WebAssembly.Module from an already read Response';
	var EMPTY = 'CompileError: ' + PREFIX + 'Empty WebAssembly module';

	// (import "env" "g" (func (result i32))) and an export "f" that calls it.
	var BYTES = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0,
	    1, 5, 1, 0x60, 0, 1, 0x7f,
	    2, 9, 1, 3, 101, 110, 118, 1, 103, 0, 0,
	    3, 2, 1, 0,
	    7, 5, 1, 1, 102, 0, 1,
	    10, 6, 1, 4, 0, 0x10, 0, 0x0b]);
	var IMPORTS = { env: { g: function () { return 42; } } };

	function wasm(body, type) {
		return new Response(body, { headers: { 'Content-Type': type === undefined ? 'application/wasm' : type } });
	}

	function call(method, source, imports) {
		return method === 'compileStreaming' ? W[method](source) : W[method](source, imports === undefined ? IMPORTS : imports);
	}

	function answers(method, source) {
		return settled(function () { return call(method, source); });
	}

	// The names, their properties, and calls that give nothing usable: none of them throws.
	function names() {
		is('names', Object.getOwnPropertyNames(W).join(),
		    'compile,validate,instantiate,Module,Instance,Table,Memory,Global,Tag,JSTag,Exception,CompileError,LinkError,RuntimeError,compileStreaming,instantiateStreaming');
		METHODS.forEach(function (method) {
			var found = Object.getOwnPropertyDescriptor(W, method);
			var fn = found === undefined ? {} : found.value;
			is(method + ' property', found === undefined ? 'none' : [found.writable, found.enumerable, found.configurable].join(), 'true,true,true');
			is(method + ' length', fn.length, 1);
			is(method + ' name', fn.name, method);
			is(method + ' prototype', Object.prototype.hasOwnProperty.call(fn, 'prototype'), false);
			var thrown = 'nothing';
			var made = [];
			try {
				made = [W[method](), W[method](1), W[method](null), W[method]({})];
			} catch (error) {
				thrown = error.name;
			}
			made.forEach(function (p) { p.catch(function () {}); });
			is(method + ' no throw', thrown + ' ' + made.filter(function (p) { return p instanceof Promise; }).length, 'nothing 4');
		});
	}

	// The second argument of instantiateStreaming is looked at first.
	async function imports() {
		var wanted = 'TypeError: WebAssembly.instantiateStreaming(): Argument 1 must be an object';
		var rejected = Promise.reject(new Error('later'));
		rejected.catch(function () {});
		var given = [1, null, 'x', true];
		for (var i = 0; i < given.length; i++) {
			var value = given[i];
			is('instantiateStreaming imports ' + String(value), await settled(function () { return W.instantiateStreaming(wasm(BYTES), value); }), wanted);
		}
		is('instantiateStreaming imports before source', await settled(function () { return W.instantiateStreaming(rejected, 5); }), wanted);
		is('compileStreaming second argument', await settled(function () { return W.compileStreaming(wasm(BYTES), 5); }), 'ok');
	}

	// What the source is.
	async function source(method) {
		var marker = new Error('marker');
		var got;
		is(method + ' thenable', await answers(method, { then: function (resolve) { resolve(wasm(BYTES)); } }), 'ok');
		await settled(function () { return call(method, Promise.reject(marker)).catch(function (error) { got = error; }); });
		is(method + ' rejected source', got === marker, true);

		is(method + ' no argument', await settled(function () { return W[method](); }), NOT_A_RESPONSE);
		is(method + ' object', await answers(method, {}), NOT_A_RESPONSE);
		is(method + ' Response.prototype', await answers(method, Response.prototype), NOT_A_RESPONSE);
		is(method + ' object of the prototype', await answers(method, Object.create(Response.prototype)), NOT_A_RESPONSE);

		is(method + ' Response.error', await answers(method, Response.error()), BAD_STATUS);
		is(method + ' status 404', await answers(method, fetch('/status404')), BAD_STATUS);
		is(method + ' opaque', await answers(method, fetch(other + '/m.wasm', { mode: 'no-cors' })), BAD_STATUS);
		is(method + ' opaqueredirect', await answers(method, fetch('/redirect', { redirect: 'manual' })), BAD_STATUS);
		is(method + ' status 201', await answers(method, new Response(BYTES, { status: 201, headers: { 'Content-Type': 'application/wasm' } })), 'ok');

		is(method + ' no type', await answers(method, new Response(BYTES)), BAD_TYPE);
		var wrong = ['application/wasm;', 'application/wasm; charset=utf-8', 'text/plain', 'application/octet-stream', 'application/wasmx'];
		for (var i = 0; i < wrong.length; i++)
			is(method + ' type ' + wrong[i], await answers(method, wasm(BYTES, wrong[i])), BAD_TYPE);
		var twice = wasm(BYTES);
		twice.headers.append('content-type', 'application/wasm');
		is(method + ' type twice', await answers(method, twice), BAD_TYPE);
		is(method + ' served without type', await answers(method, fetch('/m.wasm?type=none')), BAD_TYPE);
		is(method + ' served type twice', await answers(method, fetch('/m.wasm?type=two')), BAD_TYPE);
		is(method + ' served type of other case', await answers(method, fetch('/m.wasm?type=Application/WASM')), 'ok');
		is(method + ' type with blanks', await answers(method, wasm(BYTES, ' \tAPPLICATION/Wasm \t')), 'ok');
		var unused = wasm(BYTES, 'text/plain');
		await answers(method, unused);
		var used = String(unused.bodyUsed);
		var length = (await unused.arrayBuffer()).byteLength;
		is(method + ' wrong type leaves the body', used + ' ' + length, 'false ' + BYTES.length);
	}

	// A body that has been read, and failures of the reading.
	async function body(method) {
		var read = wasm(BYTES);
		await read.arrayBuffer();
		is(method + ' used', await answers(method, read), ALREADY_READ);
		var locked = wasm(BYTES);
		locked.body.getReader();
		is(method + ' locked', await answers(method, locked), ALREADY_READ);
		var disturbed = wasm(BYTES);
		var reader = disturbed.body.getReader();
		await reader.read();
		reader.releaseLock();
		is(method + ' disturbed', await answers(method, disturbed), ALREADY_READ);

		var before = new AbortController();
		before.abort();
		is(method + ' aborted before', await answers(method, fetch('/m.wasm', { signal: before.signal })), 'DOMException AbortError');
		var after = new AbortController();
		var pending = fetch('/m.wasm', { signal: after.signal });
		var made = settled(function () { return call(method, pending); });
		after.abort();
		is(method + ' aborted after the call', await made, 'DOMException AbortError');
		var during = new AbortController();
		var coming = await fetch('/never', { signal: during.signal });
		var waiting = answers(method, coming);
		await wait(200);
		during.abort();
		is(method + ' aborted during the body', await waiting, 'DOMException AbortError');
		var head = new AbortController();
		var headed = await fetch('/m.wasm', { signal: head.signal });
		head.abort();
		is(method + ' aborted after the head', await answers(method, headed), 'DOMException AbortError');
		var reasoned = new AbortController();
		var response = await fetch('/m.wasm', { signal: reasoned.signal });
		reasoned.abort('why');
		is(method + ' abort reason', await answers(method, response), 'why');

		var short = await settled((await fetch('/short')).arrayBuffer());
		is(method + ' cut off', await answers(method, await fetch('/short')), short);
		is('cut off is a failure', short.indexOf('TypeError: '), 0);

		// A stream that fails: the reason is the one arrayBuffer() gives for the same stream.
		function failing() {
			return wasm(new ReadableStream({ start: function (c) { c.error(new Error('marker')); } }));
		}
		var asFailed = await settled(failing().arrayBuffer());
		is(method + ' stream error', await answers(method, failing()), asFailed);
		function strings() {
			return wasm(new ReadableStream({ start: function (c) { c.enqueue('abc'); c.close(); } }));
		}
		var asArray = await settled(strings().arrayBuffer());
		is(method + ' chunk that is no bytes', await answers(method, strings()), asArray);
		is('a chunk that is no bytes is a TypeError', asArray.indexOf('TypeError: '), 0);
	}

	// Bytes that are none, or no module, and the most bytes.
	async function bytes(method) {
		is(method + ' no body', await answers(method, wasm(null)), EMPTY);
		is(method + ' empty string', await answers(method, wasm('')), EMPTY);
		is(method + ' empty array', await answers(method, wasm(new Uint8Array(0))), EMPTY);
		is(method + ' empty served', await answers(method, fetch('/empty')), EMPTY);

		// The text after the name of the function is that of compile.
		var broken = [new Uint8Array([1, 2, 3, 4]), new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0, 1, 1])];
		for (var i = 0; i < broken.length; i++) {
			var plain = await settled(W.compile(broken[i]));
			var mine = plain.replace('WebAssembly.compile()', 'WebAssembly.' + method + '()');
			is(method + ' broken ' + i, await answers(method, wasm(broken[i])), mine);
		}
		var text = await settled(W.compile(new TextEncoder().encode('abc')));
		is(method + ' string body', await answers(method, wasm('abc')), text.replace('WebAssembly.compile()', 'WebAssembly.' + method + '()'));
		is(method + ' too large', await answers(method, wasm(new Uint8Array(64 * 1024 * 1024 + 1))),
		    'RangeError: WebAssembly.' + method + '(): buffer source exceeds maximum size of 67108864 (is 67108865)');
	}

	// What succeeds, and when the body and the imports are read.
	async function success() {
		var module = await W.compileStreaming(fetch('/m.wasm'));
		is('compileStreaming module', module instanceof W.Module && module.constructor === W.Module, true);
		is('compileStreaming exports', W.Module.exports(module).map(function (e) { return e.name; }).join(), 'f');
		var pair = await W.instantiateStreaming(fetch('/m.wasm'), IMPORTS);
		is('instantiateStreaming keys', Object.keys(pair).join(), 'module,instance');
		is('instantiateStreaming module', pair.module instanceof W.Module, true);
		is('instantiateStreaming instance', pair.instance instanceof W.Instance, true);
		is('instantiateStreaming call', pair.instance.exports.f(), 42);

		var looked = 0;
		var lazy = {};
		Object.defineProperty(lazy, 'env', { get: function () { looked++; return IMPORTS.env; } });
		var promise = W.instantiateStreaming(wasm(BYTES), lazy);
		var now = looked;
		await promise;
		is('imports read after compile', now + ' ' + looked, '0 1');
		looked = 0;
		await settled(W.instantiateStreaming(wasm(new Uint8Array([1, 2, 3, 4])), lazy));
		is('imports not read for broken bytes', looked, 0);
		is('import object missing', await settled(W.instantiateStreaming(wasm(BYTES))),
		    'TypeError: WebAssembly.instantiate(): Imports argument must be present and must be an object');
		var link = await settled(W.instantiateStreaming(wasm(BYTES), { env: { g: 1 } }));
		is('import of the wrong kind', link.indexOf('LinkError: WebAssembly.instantiate(): '), 0);

		for (var i = 0; i < METHODS.length; i++) {
			var method = METHODS[i];
			var response = wasm(BYTES);
			var made = call(method, response);
			var first = response.bodyUsed;
			await made;
			is(method + ' bodyUsed', first + ' ' + response.bodyUsed, 'false true');

			var raced = wasm(BYTES);
			var mine = answers(method, raced);
			var array = raced.arrayBuffer();
			is(method + ' arrayBuffer wins', (await array).byteLength + ' ' + await mine, BYTES.length + ' ' + ALREADY_READ);

			var dressed = wasm(BYTES);
			Object.defineProperty(dressed, 'headers', { value: new Headers({ 'content-type': 'text/plain' }) });
			Object.defineProperty(dressed, 'ok', { value: false });
			Object.defineProperty(dressed, 'status', { value: 404 });
			dressed.arrayBuffer = function () { throw new Error('page'); };
			is(method + ' own members', await answers(method, dressed), 'ok');

			var get = Headers.prototype.get;
			Headers.prototype.get = function () { return 'text/plain'; };
			is(method + ' replaced get', await answers(method, wasm(BYTES)), 'ok');
			Headers.prototype.get = get;
		}
	}

	// A status of the network's is the response's, whatever it is: the ones without a body, and ones the constructor of a
	// Response does not take.
	async function statuses() {
		var wanted = {
			204: '204 true "No Content"', 205: '205 true "Reset Content"', 304: '304 false "Not Modified"',
			600: '600 false ""', 700: '700 false ""', 999: '999 false ""'
		};
		var codes = [204, 205, 304, 600, 700, 999];
		for (var i = 0; i < codes.length; i++) {
			var code = codes[i];
			var got = 'no answer';
			await settled(async function () {
				var r = await fetch('/status?code=' + code);
				got = [r.status, r.ok, JSON.stringify(r.statusText)].join(' ') + ' ' + [r.url.replace(/^http:\/\/[^/]*/, ''), r.type,
				    r.headers.get('content-type'), r.clone().status].join(' ');
			});
			is('status ' + code, got, wanted[code] + ' /status?code=' + code + ' basic application/wasm ' + code);
		}
		is('compileStreaming status 999', await settled(function () { return W.compileStreaming(fetch('/status?code=999')); }), BAD_STATUS);
	}

	// The custom section of 1 MiB that makes a module large.
	function large() {
		var head = [0, 0x82, 0x80, 0x40, 1, 120];
		var all = new Uint8Array(8 + head.length + 1048576 + BYTES.length - 8);
		all.set(BYTES.subarray(0, 8), 0);
		all.set(head, 8);
		all.set(BYTES.subarray(8), 8 + head.length + 1048576);
		return all;
	}

	// Only the promises are held while the bodies come in parts and memory is taken and let go.
	async function lifetime() {
		var all = large();
		var part = Math.ceil(all.length / 50);
		function one(answer) {
			var at = 0;
			var stream = new ReadableStream({
				pull: function (c) {
					c.enqueue(all.slice(at, at + part));
					at += part;
					var rubbish = [];
					for (var i = 0; i < 20; i++)
						rubbish.push({ text: 'x' + i + at, numbers: new Array(50) });
					if (at >= all.length)
						c.close();
				}
			});
			return W.instantiateStreaming(wasm(stream), { env: { g: function () { return answer; } } });
		}
		var promises = [];
		for (var i = 0; i < 50; i++)
			promises.push(one(i));
		var right = 0;
		for (var j = 0; j < 50; j++) {
			var waste = [];
			for (var k = 0; k < 200; k++)
				waste.push(new Uint8Array(1000));
			var made = await promises[j];
			if (made.instance.exports.f() === j)
				right++;
		}
		is('lifetime', right, 50);
	}

	var events = 0;
	var target = inWindow ? document : self;
	target.addEventListener('securitypolicyviolation', function () {
		events++;
	});

	// The CompileError of a refused call.
	function refused(method) {
		return 'CompileError: WebAssembly.' + method + '(): Compiling or instantiating WebAssembly module violates the following ' +
		    "Content Security policy directive because 'unsafe-eval' is not an allowed source of script in the " +
		    'following Content Security Policy directive: "script-src \'self\'".';
	}

	async function refuse() {
		var looked = 0;
		var lazy = {};
		Object.defineProperty(lazy, 'env', { get: function () { looked++; return IMPORTS.env; } });
		var plain = wasm(BYTES);
		var paired = wasm(BYTES);
		is('compileStreaming(5)', await settled(function () { return W.compileStreaming(5); }), refused('compileStreaming'));
		is('compileStreaming(response)', await settled(function () { return W.compileStreaming(plain); }), refused('compileStreaming'));
		is('instantiateStreaming(5)', await settled(function () { return W.instantiateStreaming(5); }), refused('instantiateStreaming'));
		is('instantiateStreaming(response)', await settled(function () { return W.instantiateStreaming(paired, lazy); }), refused('instantiateStreaming'));
		is('instantiateStreaming imports first', await settled(function () { return W.instantiateStreaming(paired, 5); }),
		    'TypeError: WebAssembly.instantiateStreaming(): Argument 1 must be an object');
		await wait(200);
		is('events', events, 4);
		is('compileStreaming body unused', plain.bodyUsed, false);
		is('instantiateStreaming body unused', paired.bodyUsed, false);
		is('imports unread', looked, 0);
	}

	async function allow() {
		is('compileStreaming', await settled(W.compileStreaming(fetch('/m.wasm'))), 'ok');
		is('instantiateStreaming', await settled(W.instantiateStreaming(fetch('/m.wasm'), IMPORTS)), 'ok');
		await wait(200);
		is('events', events, 0);
	}

	async function run() {
		if (name === 'refuse') {
			await refuse();
			return;
		}
		if (name === 'wasm') {
			await allow();
			return;
		}
		names();
		await imports();
		for (var i = 0; i < METHODS.length; i++) {
			await source(METHODS[i]);
			await body(METHODS[i]);
			await bytes(METHODS[i]);
		}
		await success();
		await statuses();
		await lifetime();
	}

	run().catch(function (error) {
		say('WASMWEB FAIL ' + name + ' ' + where + ' stopped ' + error);
	}).then(function () {
		say('WASMWEB DONE');
	});
})();
