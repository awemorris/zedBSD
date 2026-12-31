// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The script of later-end.html, and of the Workers it starts.  Each round asks for ten modules of 2 MiB, which take
// far longer to check than the ending does, and then ends what asked: nothing waits for them, and nothing is told of
// them afterwards.

var ROUNDS = 50;
var ASKED = 10;

// Asks for the modules and says in told (an array) what of them came.
function ask(webassembly, bytes, told) {
	for (var index = 0; index < ASKED; index++) {
		webassembly.compile(bytes).then(function () {
			told.push('module');
		}, function (reason) {
			told.push(reason.name);
		});
	}
}

if (typeof document === 'undefined') {
	// A Worker: asks, then ends itself or waits to be ended.
	importScripts('later-modules.js');
	onmessage = function (event) {
		ask(WebAssembly, makeModule(512, false, false), []);
		postMessage('asked');
		if (event.data === 'close')
			close();
	};
} else {
	var way = location.search.replace('?', '');
	var bytes = makeModule(512, false, false);

	function report(name, passed, why) {
		console.log('WASMEND ' + (passed ? 'PASS ' : 'FAIL ') + name + (passed ? '' : ' ' + why));
	}

	// The time the ten take when they are waited for, to compare the ending with.
	function waited() {
		var before = performance.now();
		for (var index = 0; index < ASKED; index++)
			new WebAssembly.Module(bytes);
		return performance.now() - before;
	}

	// One round of a frame: asked, removed, asked once more of the removed one.
	function frameRound(told) {
		var frame = document.createElement('iframe');
		document.body.appendChild(frame);
		var other = frame.contentWindow;
		var theirs = other.WebAssembly;
		ask(theirs, bytes, told);
		var before = performance.now();
		frame.remove();
		var took = performance.now() - before;
		theirs.compile(bytes).then(function () {
			told.push('removed');
		});
		return took;
	}

	// The imports of a module given as bytes remove the frame that asked for it, in the middle of the task that ends it.
	async function removedWhileRead() {
		var frame = document.createElement('iframe');
		document.body.appendChild(frame);
		var other = frame.contentWindow;
		var read;
		var taken = new Promise(function (resolve) {
			read = resolve;
		});
		var imports = {
			get env() {
				frame.remove();
				read();
				return { f: function () {} };
			}
		};
		ask(other.WebAssembly, bytes, []);
		other.WebAssembly.instantiate(makeModule(512, false, true), imports);
		// Waited until the imports were read (a slow build takes long to compile), then for what would follow it.
		await Promise.race([taken, new Promise(function (resolve) {
			setTimeout(resolve, 30000);
		})]);
		await new Promise(function (resolve) {
			setTimeout(resolve, 100);
		});
		report('frame removed by its imports', frame.parentNode === null, 'its imports were not read');
	}

	function workerRound() {
		return new Promise(function (resolve) {
			var worker = new Worker('later-end.js');
			worker.onmessage = function () {
				if (way === 'terminate')
					worker.terminate();
				resolve();
			};
			worker.onerror = function (event) {
				report('worker', false, event.message);
				resolve();
			};
			worker.postMessage(way);
		});
	}

	async function run() {
		if (way === 'frame') {
			var all = waited();
			var told = [];
			var longest = 0;
			for (var round = 0; round < ROUNDS; round++)
				longest = Math.max(longest, frameRound(told));
			await new Promise(function (resolve) {
				setTimeout(resolve, 100);
			});
			console.log('WASMEND NOTE longest removal ' + longest.toFixed(1) + ' ms, the ten waited for ' + all.toFixed(1) + ' ms');
			report('frame removal does not wait', longest < all / 2, 'longest ' + longest + ' ten ' + all);
			report('frame told nothing', told.length === 0, told.length + ' ' + told.slice(0, 3).join());
			await removedWhileRead();
		} else if (way === 'terminate' || way === 'close') {
			for (var each = 0; each < ROUNDS; each++)
				await workerRound();
			report(way + ' rounds', true, '');
		} else if (way === 'navigate') {
			ask(WebAssembly, bytes, []);
			report('navigate asked', true, '');
			console.log('WASMEND DONE');
			location = 'about:blank';
			return;
		}
		console.log('WASMEND DONE');
	}

	run().catch(function (error) {
		report('ran', false, error.name + ': ' + error.message);
		console.log('WASMEND DONE');
	});
}
