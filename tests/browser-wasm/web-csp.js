// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// WebAssembly under a Content-Security-Policy, in a window and in a Worker: what each call does, what it throws and
// which violation events it sends.  The policy is in the response's headers; "case" in the query only names which
// expectations apply, and they are written out below rather than worked out from the policy.  Prints
// WASMWEB PASS name / WASMWEB FAIL name got ... want ..., and WASMWEB DONE.

(function () {
	var inWindow = typeof document !== 'undefined';
	var where = inWindow ? 'page' : 'worker';
	var name = /[?&]case=([^&]*)/.exec(location.search)[1];

	// Where a line is said: the console in a window, the page that made the Worker in a Worker.
	function say(line) {
		if (inWindow)
			console.log(line);
		else
			postMessage(line);
	}

	// wasm: whether a module of bytes is made ('allow'), refused, or made and reported; eval: what eval('1') does;
	// directive: the directive that answered, as written.
	var cases = {
		none: { wasm: 'allow', eval: 'ok' },
		image: { wasm: 'allow', eval: 'ok' },
		self: { wasm: 'refuse', eval: 'EvalError', directive: "script-src 'self'" },
		inline: { wasm: 'refuse', eval: 'EvalError', directive: "script-src 'self' 'unsafe-inline'" },
		fallback: { wasm: 'refuse', eval: 'EvalError', directive: "default-src 'self'" },
		sample: { wasm: 'refuse', eval: 'EvalError', directive: "script-src 'self' 'report-sample'" },
		wasm: { wasm: 'allow', eval: 'EvalError' },
		mixed: { wasm: 'allow', eval: 'EvalError' },
		unsafe: { wasm: 'allow', eval: 'ok' },
		two: { wasm: 'refuse', eval: 'EvalError', directive: "script-src 'self'" },
		report: { wasm: 'report', eval: 'ok', directive: "script-src 'self'" },
		trusted: { wasm: 'allow', eval: 'EvalError' }
	};
	var want = cases[name];

	function is(what, got, wanted) {
		var label = name + ' ' + where + ' ' + what;
		if (got === wanted)
			say('WASMWEB PASS ' + label);
		else
			say('WASMWEB FAIL ' + label + ' got ' + got + ' want ' + wanted);
	}

	// What an error is: its class as this realm knows it, and for a CompileError its message.
	function described(error) {
		if (error.constructor === WebAssembly.CompileError)
			return 'CompileError: ' + error.message;
		if (error.constructor === TypeError)
			return 'TypeError';
		if (error.constructor === EvalError)
			return 'EvalError';
		return String(error);
	}

	function outcome(run) {
		try {
			run();
		} catch (error) {
			return described(error);
		}
		return 'ok';
	}

	function settled(promise) {
		return promise.then(function () { return 'ok'; }, described);
	}

	// The CompileError of a refused call, by the name of the function that was called.
	function refused(who) {
		return 'CompileError: ' + who + ': Compiling or instantiating WebAssembly module violates the following ' +
		    "Content Security policy directive because 'unsafe-eval' is not an allowed source of script in the " +
		    'following Content Security Policy directive: "' + want.directive + '".';
	}

	function compiled(who, otherwise) {
		return want.wasm === 'refuse' ? refused(who) : otherwise;
	}

	function later() {
		return new Promise(function (resolve) { setTimeout(resolve, 200); });
	}

	var events = [];
	var target = inWindow ? document : self;
	target.addEventListener('securitypolicyviolation', function (event) {
		if (event.blockedURI === 'wasm-eval')
			events.push(event);
	});

	var bytes = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0]);

	async function run() {
		is('Module', outcome(function () { new WebAssembly.Module(bytes); }), compiled('WebAssembly.Module()', 'ok'));
		is('Module without new', outcome(function () { WebAssembly.Module(bytes); }), 'TypeError');
		is('compile', await settled(WebAssembly.compile(bytes)), compiled('WebAssembly.compile()', 'ok'));
		is('instantiate', await settled(WebAssembly.instantiate(bytes, {})), compiled('WebAssembly.instantiate()', 'ok'));
		is('Module(5)', outcome(function () { new WebAssembly.Module(5); }), compiled('WebAssembly.Module()', 'TypeError'));
		is('compile(5)', await settled(WebAssembly.compile(5)), compiled('WebAssembly.compile()', 'TypeError'));
		is('instantiate(5)', await settled(WebAssembly.instantiate(5)), 'TypeError');
		is('validate', String(WebAssembly.validate(bytes)), 'true');
		is('Memory', outcome(function () { new WebAssembly.Memory({ initial: 1 }); }), 'ok');
		is('Table', outcome(function () { new WebAssembly.Table({ element: 'anyfunc', initial: 1 }); }), 'ok');
		is('Global', outcome(function () { new WebAssembly.Global({ value: 'i32' }, 1); }), 'ok');
		is('eval', outcome(function () { eval('1'); }), want.eval);
		await later();

		// Module, compile, instantiate, Module(5) and compile(5) each send one event when the policy objects.
		var count = want.wasm === 'allow' ? 0 : 5;
		is('events', String(events.length), String(count));
		var disposition = want.wasm === 'report' ? 'report' : 'enforce';
		var wanted = 'script-src,script-src,wasm-eval,' + disposition + ',,true';
		var wrong = events.map(function (event) {
			return [event.violatedDirective, event.effectiveDirective, event.blockedURI, event.disposition, event.sample,
			    event.target === target].join();
		}).filter(function (fields) { return fields !== wanted; });
		is('event fields', String(wrong[0]), 'undefined');
		if (inWindow)
			await other(count);
	}

	// A Module of a frame under no policy is instantiated here without asking about bytes.
	async function other(count) {
		var frame = document.createElement('iframe');
		var loaded = new Promise(function (resolve) { frame.onload = resolve; });
		frame.src = '/frame';
		document.body.appendChild(frame);
		await loaded;
		var theirs = new frame.contentWindow.WebAssembly.Module(bytes);
		is('frame instantiate', await settled(WebAssembly.instantiate(theirs, {})), 'ok');
		is('frame Instance', outcome(function () { new WebAssembly.Instance(theirs); }), 'ok');
		await later();
		is('frame events', String(events.length), String(count));
	}

	run().catch(function (error) {
		say('WASMWEB FAIL ' + name + ' ' + where + ' stopped ' + error);
	}).then(function () {
		say('WASMWEB DONE');
	});
})();
