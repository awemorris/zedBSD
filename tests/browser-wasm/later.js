// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The compiling of a module away from the thread of a window or a Worker (BROWSER_WASM=1): the promise forms of a
// module of 16 KiB or more answer in a later task, the others as they did.  later-page.html loads this file in a
// window and in a Worker.  Prints WASMLATER PASS name / WASMLATER FAIL name why, and WASMLATER DONE name-of-the-world.

if (typeof makeModule !== 'function')
	importScripts('later-modules.js');

(function () {
	var world = typeof document === 'undefined' ? 'worker' : 'window';
	var say = world === 'worker' ? function (line) { postMessage(line); } : function (line) { console.log(line); };

	function report(name, passed, why) {
		say('WASMLATER ' + (passed ? 'PASS ' : 'FAIL ') + world + ' ' + name + (passed ? '' : ' ' + why));
	}

	function is(name, got, want) {
		report(name, Object.is(got, want), 'got ' + String(got) + ' want ' + String(want));
	}

	// The name and message of what a call throws, or 'nothing'.
	function thrownBy(run) {
		try {
			run();
		} catch (error) {
			return error.name + ': ' + error.message;
		}
		return 'nothing';
	}

	// A log that a zero timer joins: what settles after the timer ran was answered in a later task.
	function timed() {
		var log = [];
		var ran = new Promise(function (resolve) {
			setTimeout(function () {
				log.push('timer');
				resolve();
			}, 0);
		});
		return { log: log, ran: ran };
	}

	var big = makeModule(512, false, false);
	var started = makeModule(512, false, true);
	var broken = makeModule(512, true, false);
	var small = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0]);

	async function run() {
		// A module of 2 MiB compiles in a later task.
		var order = timed();
		var compiled = WebAssembly.compile(big).then(function (module) {
			order.log.push('then');
			return module;
		});
		order.log.push('called');
		var module = await compiled;
		await order.ran;
		is('compile order', order.log.join(), 'called,timer,then');
		is('compile module', module instanceof WebAssembly.Module, true);
		is('compile answer', new WebAssembly.Instance(module).exports.g(), 7);

		// The imports of bytes are read, and the start runs, in the task that ends it.
		var steps = timed();
		var imports = {
			get env() {
				steps.log.push('import');
				return { f: function () { steps.log.push('start'); } };
			}
		};
		var made = WebAssembly.instantiate(started, imports).then(function (pair) {
			steps.log.push('then');
			return pair;
		});
		steps.log.push('called');
		var pair = await made;
		await steps.ran;
		is('instantiate order', steps.log.join(), 'called,timer,import,start,then');
		is('instantiate answer', pair.instance.exports.g(), 7);
		is('instantiate module', pair.module instanceof WebAssembly.Module, true);

		// A module of 8 bytes is compiled where it is called.
		var quick = timed();
		await WebAssembly.compile(small).then(function () {
			quick.log.push('then');
		});
		await quick.ran;
		is('small order', quick.log.join(), 'then,timer');

		// So is an instance of a Module.
		var known = timed();
		await WebAssembly.instantiate(module).then(function () {
			known.log.push('then');
		});
		await known.ran;
		is('Module order', known.log.join(), 'then,timer');

		// What the script does to its bytes after the call changes nothing.
		var copy = big.slice();
		var kept = WebAssembly.compile(copy);
		copy.fill(0);
		if (copy.buffer.transfer)
			copy.buffer.transfer();
		is('copy answer', new WebAssembly.Instance(await kept).exports.g(), 7);

		// A module that is wrong is rejected with what the constructor throws of it, in a later task.
		var told = thrownBy(function () { new WebAssembly.Module(broken); });
		var refusal = timed();
		var error = await WebAssembly.compile(broken).then(function () {
			return null;
		}, function (reason) {
			refusal.log.push('then');
			return reason;
		});
		await refusal.ran;
		is('broken order', refusal.log.join(), 'timer,then');
		is('broken class', error instanceof WebAssembly.CompileError, true);
		is('broken text', error.name + ': ' + error.message, told.replace('WebAssembly.Module()', 'WebAssembly.compile()'));
		var refused = await WebAssembly.instantiate(broken).then(function () {
			return 'nothing';
		}, function (reason) {
			return reason.name + ': ' + reason.message;
		});
		is('broken instantiate', refused, told.replace('WebAssembly.Module()', 'WebAssembly.instantiate()'));

		// Each answer of several flows its microtasks before the next one.
		var marks = [];
		function chain(name) {
			return WebAssembly.compile(big).then(function () {
				marks.push(name + '1');
			}).then(function () {
				marks.push(name + '2');
			});
		}
		await Promise.all([chain('a'), chain('b'), chain('c')]);
		var pairs = [];
		for (var at = 0; at < 6; at += 2)
			pairs.push(marks[at].charAt(0) === marks[at + 1].charAt(0) && marks[at].charAt(1) === '1' && marks[at + 1].charAt(1) === '2');
		is('each alone', pairs.join(), 'true,true,true');

		// A wrong argument or a module too large is refused at once.
		var early = timed();
		var wrongArgument = WebAssembly.compile(5).catch(function (reason) {
			early.log.push(reason.name);
		});
		var tooLarge = WebAssembly.compile(new Uint8Array(64 * 1024 * 1024 + 1)).catch(function (reason) {
			early.log.push(reason.name);
		});
		await wrongArgument;
		await tooLarge;
		await early.ran;
		is('refused at once', early.log.join(), 'TypeError,RangeError,timer');

		// The streaming forms answer from a response a script made.
		if (typeof WebAssembly.compileStreaming === 'function' && typeof Response === 'function') {
			var headers = { 'Content-Type': 'application/wasm' };
			var streamed = await WebAssembly.compileStreaming(new Response(big, { headers: headers }));
			is('compileStreaming', new WebAssembly.Instance(streamed).exports.g(), 7);
			var both = await WebAssembly.instantiateStreaming(new Response(big, { headers: headers }));
			is('instantiateStreaming', both.instance.exports.g(), 7);
			var bytesRefused = await WebAssembly.compileStreaming(new Response(broken, { headers: headers })).then(function () {
				return 'nothing';
			}, function (reason) {
				return reason.name + ': ' + reason.message;
			});
			is('streaming broken', bytesRefused, told.replace('WebAssembly.Module()', 'WebAssembly.compileStreaming()'));
		}

		// What may wait at once is bounded: 4 of 60 MiB wait, the fifth is refused; when they are done it is free again.
		if (world === 'window') {
			var padded = makePadded(60 * 1024 * 1024);
			var waiting = [];
			for (var index = 0; index < 5; index++) {
				waiting.push(WebAssembly.compile(padded).then(function () {
					return 'module';
				}, function (reason) {
					return reason.name + ': ' + reason.message;
				}));
			}
			var results = await Promise.all(waiting);
			is('limit', results.join('; '), 'module; module; module; module; RangeError: WebAssembly.compile(): too many modules are being compiled');
			var after = await WebAssembly.compile(padded).then(function () { return 'module'; }, function (reason) { return reason.name; });
			is('limit freed', after, 'module');

			// The realm of a frame's answers in its own realm.
			var frame = document.createElement('iframe');
			document.body.appendChild(frame);
			var other = frame.contentWindow;
			var theirs = await other.WebAssembly.compile(big);
			is('frame module', theirs instanceof other.WebAssembly.Module, true);
			is('frame answer', new other.WebAssembly.Instance(theirs).exports.g(), 7);
		}
		say('WASMLATER DONE ' + world);
	}

	run().catch(function (error) {
		report('ran', false, error.name + ': ' + error.message + ' ' + error.stack);
		say('WASMLATER DONE ' + world);
	});
})();
