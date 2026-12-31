// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// Recursion, direct and through a table, with a JavaScript import that throws,
// catches and calls back into the module, so that JavaScript's exceptions cross
// the frames of machine code.

var bytes = new Uint8Array([
	0, 97, 115, 109, 1, 0, 0, 0, 1, 23, 4, 96, 2, 127, 126, 1,
	126, 96, 1, 127, 1, 127, 96, 0, 1, 127, 96, 3, 127, 127, 126, 1,
	126, 2, 8, 1, 1, 101, 2, 99, 98, 0, 1, 3, 7, 6, 0, 0,
	0, 2, 3, 1, 4, 5, 1, 112, 1, 5, 5, 5, 3, 1, 0, 2,
	6, 8, 1, 127, 1, 65, 160, 136, 4, 11, 7, 34, 5, 6, 109, 101,
	109, 111, 114, 121, 2, 0, 3, 114, 101, 99, 0, 1, 3, 111, 100, 100,
	0, 2, 3, 105, 110, 100, 0, 5, 3, 105, 110, 102, 0, 6, 9, 10,
	1, 0, 65, 1, 11, 4, 1, 2, 3, 4, 10, 193, 1, 6, 35, 0,
	2, 64, 32, 0, 13, 0, 32, 1, 15, 11, 32, 0, 65, 127, 106, 32,
	1, 66, 3, 126, 32, 0, 172, 124, 16, 129, 128, 128, 128, 0, 66, 1,
	124, 11, 24, 0, 2, 64, 32, 0, 13, 0, 32, 1, 15, 11, 32, 0,
	16, 128, 128, 128, 128, 0, 172, 32, 1, 124, 11, 13, 0, 32, 0, 65,
	128, 128, 144, 3, 108, 52, 2, 4, 11, 4, 0, 65, 1, 11, 35, 0,
	32, 1, 32, 2, 32, 0, 65, 2, 116, 65, 128, 136, 128, 128, 0, 106,
	40, 2, 0, 17, 128, 128, 128, 128, 0, 128, 128, 128, 128, 0, 66, 1,
	124, 11, 75, 1, 2, 127, 35, 128, 128, 128, 128, 0, 65, 32, 107, 34,
	1, 36, 128, 128, 128, 128, 0, 32, 1, 32, 0, 65, 7, 113, 65, 2,
	116, 106, 34, 2, 32, 0, 54, 2, 0, 32, 0, 65, 1, 106, 16, 134,
	128, 128, 128, 0, 33, 0, 32, 2, 40, 2, 0, 33, 2, 32, 1, 65,
	32, 106, 36, 128, 128, 128, 128, 0, 32, 2, 32, 0, 106, 11, 11, 27,
	1, 0, 65, 128, 8, 11, 20, 1, 0, 0, 0, 2, 0, 0, 0, 3,
	0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0,
]);

var depth = 0;
var exported = new WebAssembly.Instance(new WebAssembly.Module(bytes), {
	e: {
		cb: function (n) {
			depth++;
			if (n == 13) {
				throw new TypeError('js');
			}
			if (n > 20) {
				return Number(BigInt.asIntN(32, exported.ind(1, n - 1, BigInt(n))));
			}
			if (n == 5) {
				try {
					exported.ind(2, 9999, 1n);
				} catch (error) {
					return error.message.length ? 77 : 0;
				}
			}
			return n * 2;
		}
	}
}).exports;

// What a call gave, or the name of its error (with a TypeError's message).
function outcome(call) {
	try {
		return String(call());
	} catch (error) {
		return error.name + (error.name == 'TypeError' ? error.message : '');
	}
}

// The calls, thirty times so that the functions are compiled along the way.
var calls = [
	[0, 20, 5n], [1, 40, 5n], [1, 13, 5n], [1, 5, 5n], [2, 0, 1n], [2, 0, 2n], [2, 9999, 1n],
	[3, 0, 2n], [4, 0, 2n], [55, 0, 2n]
];
for (var round = 0; round < 30; round++) {
	var line = round + ' ' + outcome(function () { return exported.rec(round * 50, 3n); });

	for (var call of calls) {
		line += ' ' + outcome(function () { return exported.ind(call[0], call[1], call[2]); });
	}
	P(line);
	if (round % 10 == 0) {
		P(outcome(function () { return exported.inf(0); }));
	}
}
