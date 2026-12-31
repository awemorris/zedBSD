// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// Calls every function of a module that clang made of random-c.py's program,
// with arguments at the edges of the widths, and writes the result's bits, a
// hash of the memory, the number of calls of the import and the memory's size.
// The import makes garbage, grows the memory and calls back into the module
// from time to time.  The script puts "var bytes = new Uint8Array(...)" in
// front of this file.

var instance;
var calls = 0;
var exported;
var memory;

function callback(x) {
	calls++;
	if (calls % 97 == 0) {
		var garbage = [];

		for (var i = 0; i < 200; i++) {
			garbage.push({ i: i });
		}
	}
	if (calls % 1009 == 0) {
		memory.grow(1);
	}
	if (calls % 53 == 0) {
		return exported.g0(x & 3, 5n, 1.5, 2.5) | 0;
	}
	return (x * 7 + calls) | 0;
}

instance = new WebAssembly.Instance(new WebAssembly.Module(bytes), { e: { cb: callback } });
exported = instance.exports;
memory = exported.memory;

var doubles = new Float64Array(1);
var words = new Uint32Array(doubles.buffer);

// What one call gave, as the bits of its result or the error it threw.
function outcome(name, a, b, c) {
	try {
		doubles[0] = exported[name](a, b, c, 1.25);
		return words[1].toString(16) + ':' + words[0].toString(16);
	} catch (error) {
		return error.name + ' ' + error.message;
	}
}

// A hash of the memory's first words.
function hash() {
	var h = 0;
	var cells = new Uint32Array(memory.buffer, 0, 30000);

	for (var i = 0; i < 30000; i += 1) {
		h = (Math.imul(h, 31) + cells[i]) | 0;
	}
	return h;
}

for (var name in exported) {
	if (name == 'memory') {
		continue;
	}
	for (var a of [0, 1, 31, 0x7fffffff, -1, -2147483648]) {
		for (var b of [0n, -1n, 0x123456789abcdefn]) {
			for (var c of [0.5, -1e300]) {
				var line = name + ' ' + a + ' ' + b + ' ' + c + ' ' + outcome(name, a, b, c);

				P(line + ' h' + hash() + ' n' + calls + ' ' + memory.buffer.byteLength);
			}
		}
	}
}
