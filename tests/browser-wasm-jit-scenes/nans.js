// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The f32 and f64 operations that make a number (add, sub, mul, div, min,
// max) over pairs of NaNs of several payloads, a one and a zero, with the
// result's bits written.  Each export takes the two operands' bits and gives
// the result's bits.  Every NaN such an operation makes is the canonical one,
// with the sign clear; a line says "not canonical" where it is not.

var bytes = new Uint8Array([
	0, 97, 115, 109, 1, 0, 0, 0, 1, 13, 2, 96, 2, 127, 127, 1,
	127, 96, 2, 126, 126, 1, 126, 3, 13, 12, 0, 0, 0, 0, 0, 0,
	1, 1, 1, 1, 1, 1, 4, 5, 1, 112, 1, 1, 1, 5, 3, 1,
	0, 2, 6, 8, 1, 127, 1, 65, 128, 136, 4, 11, 7, 94, 13, 6,
	109, 101, 109, 111, 114, 121, 2, 0, 4, 102, 97, 100, 100, 0, 0, 4,
	102, 115, 117, 98, 0, 1, 4, 102, 109, 117, 108, 0, 2, 4, 102, 100,
	105, 118, 0, 3, 4, 102, 109, 105, 110, 0, 4, 4, 102, 109, 97, 120,
	0, 5, 4, 100, 97, 100, 100, 0, 6, 4, 100, 115, 117, 98, 0, 7,
	4, 100, 109, 117, 108, 0, 8, 4, 100, 100, 105, 118, 0, 9, 4, 100,
	109, 105, 110, 0, 10, 4, 100, 109, 97, 120, 0, 11, 10, 133, 1, 12,
	10, 0, 32, 0, 190, 32, 1, 190, 146, 188, 11, 10, 0, 32, 0, 190,
	32, 1, 190, 147, 188, 11, 10, 0, 32, 0, 190, 32, 1, 190, 148, 188,
	11, 10, 0, 32, 0, 190, 32, 1, 190, 149, 188, 11, 10, 0, 32, 0,
	190, 32, 1, 190, 150, 188, 11, 10, 0, 32, 0, 190, 32, 1, 190, 151,
	188, 11, 10, 0, 32, 0, 191, 32, 1, 191, 160, 189, 11, 10, 0, 32,
	0, 191, 32, 1, 191, 161, 189, 11, 10, 0, 32, 0, 191, 32, 1, 191,
	162, 189, 11, 10, 0, 32, 0, 191, 32, 1, 191, 163, 189, 11, 10, 0,
	32, 0, 191, 32, 1, 191, 164, 189, 11, 10, 0, 32, 0, 191, 32, 1,
	191, 165, 189, 11,
]);

var operations = new WebAssembly.Instance(new WebAssembly.Module(bytes)).exports;
var singles = [0x7fc00001, 0xffc00002 | 0, 0x7f800003, 0x3f800000, 0];
var doubles = [0x7ff8000000000001n, -0x7fffffffffffen, 0x7ff0000000000003n, 0x3ff0000000000000n, 0n];

// Whether a result's bits are a NaN that is not the canonical one.
function otherNaN(bits, double) {
	if (double) {
		return (bits & 0x7fffffffffffffffn) > 0x7ff0000000000000n && bits !== 0x7ff8000000000000n;
	}
	return (bits & 0x7fffffff) > 0x7f800000 && bits !== 0x7fc00000;
}

for (var name of Object.keys(operations)) {
	var line = name;
	var double = name[0] == 'd';
	var values = double ? doubles : singles;

	if (name == 'memory') {
		continue;
	}
	for (var x of values) {
		for (var y of values) {
			var result = operations[name](x, y);

			var bits = double ? BigInt.asUintN(64, result) : result >>> 0;

			line += ' ' + bits.toString(16);
			if (otherNaN(bits, double)) {
				line += ' not canonical';
			}
		}
	}
	P(line);
}
