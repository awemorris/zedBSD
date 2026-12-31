// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The parts the scene scripts share: the bytes of a WebAssembly module built by
// hand, the line writer and the run of two instances on one memory.  The
// script that runs the scenes puts this file before each of them.

var P = typeof print === 'function' ? print : console.log;

// The value types of WebAssembly.
var I32 = 0x7f;
var I64 = 0x7e;
var F32 = 0x7d;
var F64 = 0x7c;

// An unsigned integer in LEB128.
function leb(value) {
	var bytes = [];
	var rest = BigInt(value);
	var low;

	do {
		low = Number(rest & 127n);
		rest >>= 7n;
		if (rest) {
			low |= 128;
		}
		bytes.push(low);
	} while (rest);
	return bytes;
}

// A vector: the count, then each item's bytes.
function vec(items) {
	var bytes = leb(items.length);

	for (var item of items) {
		for (var byte of item) {
			bytes.push(byte);
		}
	}
	return bytes;
}

// A name: its length, then its characters' bytes.
function str(text) {
	return leb(text.length).concat(Array.from(text, function (c) { return c.charCodeAt(0); }));
}

// A section of a module.
function section(id, body) {
	return [id].concat(leb(body.length), body);
}

// Appends bytes to a list without spreading them into one call's arguments.
function append(list, bytes) {
	for (var i = 0; i < bytes.length; i++) {
		list.push(bytes[i]);
	}
	return list;
}

// A module's bytes from its parts: types (parameters and results), imports,
// functions (type, declarations of locals, body without its end), the memory,
// the globals and the exports.
function moduleBytes(parts) {
	var bytes = [0, 97, 115, 109, 1, 0, 0, 0];
	var types;
	var bodies;

	types = parts.types.map(function (type) {
		return [0x60].concat(leb(type[0].length), type[0], leb(type[1].length), type[1]);
	});
	append(bytes, section(1, vec(types)));
	if (parts.imports) {
		append(bytes, section(2, vec(parts.imports)));
	}
	append(bytes, section(3, vec(parts.funcs.map(function (f) { return leb(f[0]); }))));
	if (parts.mem) {
		append(bytes, section(5, vec([parts.mem])));
	}
	if (parts.globals) {
		append(bytes, section(6, vec(parts.globals)));
	}
	append(bytes, section(7, vec(parts.exports)));
	bodies = parts.funcs.map(function (f) {
		var body = append(f[1].slice(), f[2]);

		body.push(11);
		return append(leb(body.length), body);
	});
	append(bytes, section(10, vec(bodies)));
	return new Uint8Array(bytes);
}

// An import: module, name, then the kind and its description.
function imported(module, name, kind) {
	return str(module).concat(str(name), kind);
}

var grower = moduleBytes({
	types: [[[], [I32]]],
	imports: [imported('e', 'm', [2, 0, 1])],
	funcs: [[0, [0], [0x41, 1, 0x40, 0]]],
	exports: [str('g').concat([0, 0])]
});

// run(n): a loop that stores n in the memory's last word, adds 1 to the i64
// global, calls g, stores n + 1 in the new last word, adds what it reads there
// into a sum, and counts n down to 0.
var loopCode = [
	0x03, 0x40,
	0x3f, 0, 0x41, 16, 0x74, 0x41, 4, 0x6b, 0x22, 1, 0x20, 0, 0x36, 2, 0,
	0x23, 0, 0x42, 1, 0x7c, 0x24, 0,
	0x10, 0, 0x1a,
	0x3f, 0, 0x41, 16, 0x74, 0x41, 4, 0x6b, 0x22, 1, 0x20, 0, 0x41, 1, 0x6a, 0x36, 2, 0,
	0x20, 2, 0x20, 1, 0x28, 2, 0, 0x6a, 0x23, 0, 0xa7, 0x73, 0x21, 2,
	0x20, 0, 0x41, 1, 0x6b, 0x22, 0, 0x0d, 0,
	0x0b,
	0x20, 2
];
var looper = moduleBytes({
	types: [[[], [I32]], [[I32], [I32]]],
	imports: [imported('e', 'g', [0, 0]), imported('e', 'm', [2, 0, 1]), imported('e', 'gl', [3, I64, 1])],
	funcs: [[1, [1, 2, I32], loopCode]],
	exports: [str('run').concat([0, 1])]
});

// Two instances on one memory and an imported i64 global: one's loop writes at
// the end of the memory while the other grows it, directly ("wasm") and
// through a JavaScript import ("js") that makes garbageCount small objects
// (which collects), grows the memory and runs the loop again from inside
// itself.  The loop runs once for each of the step counts.
function runShared(runs, garbageCount) {
	for (var how of ['wasm', 'js']) {
		var memory = new WebAssembly.Memory({ initial: 1, maximum: 400 });
		var counter = new WebAssembly.Global({ value: 'i64', mutable: true }, 7n);
		var grow = new WebAssembly.Instance(new WebAssembly.Module(grower), { e: { m: memory } }).exports.g;
		var calls = 0;
		var run;
		var callee = how == 'wasm' ? grow : function () {
			var garbage = [];

			calls++;
			counter.value += 3n;
			for (var i = 0; i < garbageCount; i++) {
				garbage.push([i, {}]);
			}
			if (calls % 5 == 0) {
				new WebAssembly.Instance(new WebAssembly.Module(grower), { e: { m: memory } }).exports.g();
			}
			if (calls % 7 == 0 && calls < 100) {
				run(1);
			}
			return memory.grow(1);
		};

		run = new WebAssembly.Instance(new WebAssembly.Module(looper), { e: { g: callee, m: memory, gl: counter } })
			.exports.run;
		for (var steps of runs) {
			try {
				P(how + ' ' + run(steps) + ' ' + counter.value + ' ' + memory.buffer.byteLength);
			} catch (error) {
				P(how + ' ' + error + ' ' + counter.value + ' ' + memory.buffer.byteLength);
			}
		}
	}
}
