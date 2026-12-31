// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The script of clone-page.html, and of the Workers and frames it makes: a WebAssembly.Module goes in a structured
// clone, to Workers, ports and frames of its own origin, and is refused by storage and by another origin.  With ?churn=N the page
// instead sends N new modules of 1 MiB and lets them go, so that the host can weigh them.

// A module that exports g, which answers 42.
var SMALL = [0, 97, 115, 109, 1, 0, 0, 0, 1, 5, 1, 0x60, 0, 1, 0x7f, 3, 2, 1, 0, 7, 5, 1, 1, 103, 0, 0,
	10, 6, 1, 4, 0, 0x41, 42, 0x0b];

// What a module answers, or why it gives no answer.
function answer(module) {
	try {
		return new WebAssembly.Instance(module).exports.g();
	} catch (error) {
		return error.name + ': ' + error.message;
	}
}

// Whether a value is a Module object that answers as SMALL does.
function good(value) {
	return value instanceof WebAssembly.Module && answer(value) === 42;
}

// The reply a Worker or a frame gives for what it got: whether the module is one, and whether two of one value are one.
function told(data) {
	var same = !!(data && data.a) && data.a === data.b[0];
	var module = data && data.a ? data.a : data;
	return { got: good(module), same: same };
}

if (typeof document === 'undefined') {
	// A Worker: answers what it got, sends a module of its own, and does what it is told.
	onmessage = function (event) {
		var data = event.data;
		if (data && data.port) {
			data.port.onmessage = function (other) {
				data.port.postMessage({ reply: told(other.data), module: new WebAssembly.Module(new Uint8Array(SMALL)) });
			};
			return;
		}
		if (data === 'send-and-close') {
			postMessage(new WebAssembly.Module(new Uint8Array(SMALL)));
			close();
			return;
		}
		postMessage(told(data));
		postMessage(new WebAssembly.Module(new Uint8Array(SMALL)));
	};
	onmessageerror = function () {
		postMessage('messageerror');
	};
} else if (window.parent === window) {
	function report(name, passed, why) {
		console.log('WASMCLONE ' + (passed ? 'PASS ' : 'FAIL ') + name + (passed ? '' : ' ' + why));
	}

	// The check that a call throws an error of a name, and of a message when one is given.
	function throws(name, call, errorName, message) {
		try {
			call();
		} catch (error) {
			report(name, error.name === errorName && (message === undefined || error.message === message),
			    error.name + ': ' + error.message);
			return;
		}
		report(name, false, 'did not throw');
	}

	// The next event of a type at a target.
	function next(target, type) {
		return new Promise(function (resolve) {
			var listener = function (event) {
				target.removeEventListener(type, listener);
				resolve(event);
			};
			target.addEventListener(type, listener);
		});
	}

	// The data of the next count messages at a target.
	function messages(target, count) {
		return new Promise(function (resolve) {
			var data = [];
			target.onmessage = function (event) {
				data.push(event.data);
				if (data.length === count) {
					target.onmessage = null;
					resolve(data);
				}
			};
		});
	}

	// A frame of a document, loaded and ready to be written to.
	function frame(html, sandbox) {
		return new Promise(function (resolve) {
			var made = document.createElement('iframe');
			if (sandbox !== undefined)
				made.setAttribute('sandbox', sandbox);
			var listener = function (event) {
				if (event.data === 'ready' && event.source === made.contentWindow) {
					removeEventListener('message', listener);
					resolve(made);
				}
			};
			addEventListener('message', listener);
			made.srcdoc = '<script src="clone.js"><\/script><script>' + html + '; parent.postMessage("ready", "*");<\/script>';
			document.body.appendChild(made);
		});
	}

	// The next message of a frame.
	function fromFrame(made) {
		return new Promise(function (resolve) {
			var listener = function (event) {
				if (event.source === made.contentWindow) {
					removeEventListener('message', listener);
					resolve(event.data);
				}
			};
			addEventListener('message', listener);
		});
	}

	// The copies structuredClone makes, and what it and storage refuse.
	function local(module) {
		var copy, value, shared, kept, other;

		module.own = 1;
		copy = structuredClone(module);
		report('copy', copy !== module && good(copy) && !('own' in copy) &&
		    Object.getPrototypeOf(copy) === WebAssembly.Module.prototype, String(copy));

		shared = { x: 1 };
		value = { a: module, b: [module], s: new Set([module]), m: new Map([[module, shared]]), d: shared, e: shared };
		copy = structuredClone(value);
		report('identity', good(copy.a) && copy.a === copy.b[0] && copy.s.has(copy.a) && copy.m.get(copy.a) === copy.d &&
		    copy.d === copy.e && copy.d.x === 1, 'not one');

		other = new WebAssembly.Module(new Uint8Array(SMALL));
		copy = structuredClone([module, other, other, module]);
		report('two', copy[0] !== copy[1] && copy[1] === copy[2] && copy[0] === copy[3] && good(copy[1]), 'mixed up');

		throws('instance', function () { structuredClone(new WebAssembly.Instance(module)); }, 'DataCloneError',
		    "Failed to execute 'structuredClone' on 'Window': #<Instance> could not be cloned.");
		throws('memory', function () { structuredClone(new WebAssembly.Memory({ initial: 0 })); }, 'DataCloneError',
		    "Failed to execute 'structuredClone' on 'Window': #<Memory> could not be cloned.");
		throws('table', function () { structuredClone(new WebAssembly.Table({ element: 'anyfunc', initial: 0 })); },
		    'DataCloneError', "Failed to execute 'structuredClone' on 'Window': #<Table> could not be cloned.");
		throws('global', function () { structuredClone([module, new WebAssembly.Global({ value: 'i32' })]); },
		    'DataCloneError', "Failed to execute 'structuredClone' on 'Window': #<Global> could not be cloned.");
		throws('transfer', function () { structuredClone(module, { transfer: [module] }); }, 'DataCloneError',
		    "Failed to execute 'structuredClone' on 'Window': Value at index 0 does not have a transferable type.");

		throws('pushState', function () { history.pushState(module, ''); }, 'DataCloneError',
		    "Failed to execute 'pushState' on 'History': A WebAssembly.Module can not be serialized for storage.");
		throws('replaceState', function () { history.replaceState({ inside: [module] }, ''); }, 'DataCloneError',
		    "Failed to execute 'replaceState' on 'History': A WebAssembly.Module can not be serialized for storage.");
		report('state-kept', history.state === null, String(history.state));
		if (typeof navigation !== 'undefined')
			throws('navigation', function () { navigation.updateCurrentEntry({ state: module }); }, 'DataCloneError');

		// A page that writes structuredClone over changes nothing of the session history's copy.
		kept = window.structuredClone;
		window.structuredClone = function (given) { return given; };
		throws('replaced-clone', function () { history.pushState(module, ''); }, 'DataCloneError');
		value = { n: 1 };
		history.replaceState(value, '');
		report('replaced-clone-copy', history.state !== value && history.state.n === 1, 'not a copy');
		window.structuredClone = kept;
		history.replaceState(null, '');
	}

	// A MessageChannel, a BroadcastChannel (noted only) and a Worker, both ways.
	async function channels(module) {
		var channel = new MessageChannel();
		var got = messages(channel.port1, 1);
		channel.port2.postMessage({ a: module, b: [module] });
		var data = (await got)[0];
		report('port', good(data.a) && data.a === data.b[0], 'not the module');

		var first = new BroadcastChannel('clone'), second = new BroadcastChannel('clone');
		got = messages(second, 1);
		first.postMessage(module);
		data = (await got)[0];
		console.log('WASMCLONE NOTE broadcast ' + (good(data) ? 'module' : String(data)));
		first.close();
		second.close();

		var worker = new Worker('clone.js');
		got = messages(worker, 2);
		worker.postMessage({ a: module, b: [module] });
		data = await got;
		report('to-worker', data[0].got && data[0].same, JSON.stringify(data[0]));
		report('from-worker', good(data[1]), String(data[1]));

		var link = new MessageChannel();
		worker.postMessage({ port: link.port2 }, [link.port2]);
		got = messages(link.port1, 1);
		link.port1.postMessage(module);
		data = (await got)[0];
		report('worker-port', data.reply.got && good(data.module), JSON.stringify(data.reply));
		worker.terminate();
	}

	// A sender that goes right after it sends, and a receiver that goes before it arrives.
	async function leaving(module) {
		var worker = new Worker('clone.js');
		var got = messages(worker, 1);
		worker.postMessage('send-and-close');
		var data = (await got)[0];
		report('sender-closed', good(data), String(data));

		var made = await frame('onmessage = function () { parent.postMessage(new WebAssembly.Module(' +
		    'new Uint8Array(SMALL)), "*"); frameElement.remove(); }');
		var arrived = next(window, 'message');
		made.contentWindow.postMessage('send', '*');
		data = (await arrived).data;
		report('sender-frame', good(data) && !made.isConnected, String(data));

		worker = new Worker('clone.js');
		worker.postMessage(module);
		worker.terminate();
		report('receiver-terminated', true, '');
	}

	// Frames: of the same origin, under a policy that compiles nothing, and of another origin.
	async function frames(module) {
		var echo = 'onmessage = function (event) { parent.postMessage({ reply: told(event.data), ' +
		    'module: new WebAssembly.Module(new Uint8Array(SMALL)) }, "*"); }';
		var made = await frame(echo);
		var back = fromFrame(made);
		made.contentWindow.postMessage({ a: module, b: [module] }, '*');
		var data = await back;
		report('frame', data.reply.got && data.reply.same && good(data.module), JSON.stringify(data.reply));
		made.remove();

		made = await frame('var policy = document.createElement("meta"); policy.httpEquiv = "Content-Security-Policy"; ' +
		    'policy.content = "script-src \'self\' \'unsafe-inline\'"; document.head.appendChild(policy); ' +
		    'onmessage = function (event) { var refused = "compiled"; ' +
		    'try { new WebAssembly.Module(new Uint8Array(SMALL)); } catch (error) { refused = error.name; } ' +
		    'WebAssembly.instantiate(event.data).then(function (instance) { ' +
		    'parent.postMessage({ refused: refused, made: answer(event.data), later: instance.exports.g() }, "*"); }, ' +
		    'function (error) { parent.postMessage({ refused: refused, later: error.name }, "*"); }); }');
		back = fromFrame(made);
		made.contentWindow.postMessage(module, '*');
		data = await back;
		report('policy-frame', data.refused === 'CompileError' && data.made === 42 && data.later === 42,
		    JSON.stringify(data));
		made.remove();

		var list = 'var seen = []; onmessage = function (event) { if (event.data === "after") ' +
		    'parent.postMessage(seen.join(), "*"); else seen.push(good(event.data) ? "module" : "other"); }; ' +
		    'onmessageerror = function () { seen.push("messageerror"); }';
		made = await frame(list, 'allow-scripts');
		back = fromFrame(made);
		made.contentWindow.postMessage(module, '*');
		made.contentWindow.postMessage('after', '*');
		data = await back;
		report('other-frame', data === '' || data === 'messageerror', data);
		console.log('WASMCLONE NOTE other origin window heard [' + data + ']');
		made.remove();

		var worker = new Worker('data:text/javascript,onmessage=function(){postMessage("got")};' +
		    'onmessageerror=function(){postMessage("messageerror")};postMessage("ready")');
		var got = messages(worker, 1);
		data = (await got)[0];
		got = messages(worker, 1);
		worker.postMessage(module);
		data = (await got)[0];
		console.log('WASMCLONE NOTE data: URL worker heard [' + data + ']');
		worker.terminate();
	}

	// A module of 1 MiB, its custom section filling it.
	function large() {
		var size = 1 << 20;
		var bytes = new Uint8Array(8 + 4 + size);
		bytes.set([0, 97, 115, 109, 1, 0, 0, 0, 0, size % 128 + 128, (size >> 7) % 128 + 128, size >> 14]);
		return new WebAssembly.Module(bytes);
	}

	// Sends count new modules of 1 MiB to copies and ports, and every tenth to a Worker ended at once.
	async function churn(count) {
		var channel = new MessageChannel();
		for (var index = 0; index < count; index++) {
			var module = large();
			structuredClone(module);
			var got = messages(channel.port1, 1);
			channel.port2.postMessage(module);
			await got;
			if (index % 10 === 0) {
				var worker = new Worker('clone.js');
				worker.postMessage(module);
				worker.terminate();
			}
		}
		report('churn', true, '');
	}

	(async function () {
		try {
			var way = location.search.replace('?churn=', '');
			if (location.search !== '') {
				await churn(Number(way));
			} else {
				var module = new WebAssembly.Module(new Uint8Array(SMALL));
				local(module);
				await channels(module);
				await leaving(module);
				await frames(module);
			}
		} catch (error) {
			report('run', false, error.name + ': ' + error.message + ' ' + error.stack);
		}
		console.log('WASMCLONE DONE');
	})();
}
