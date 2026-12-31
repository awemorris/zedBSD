// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// Functions with 300 to 30000 locals of i64: large frames, and units near the
// largest the machine code takes.  Each local is made from the one before it,
// so the result depends on all of them.

for (var count of [300, 4000, 9000, 30000]) {
	var code = [0x20, 0, 0x21, 1];
	var step = count > 5000 ? 3 : 1;
	var last = 0;

	// local[i] = (local[i - step] + (i & 63)) kept and times 3, in turn.
	for (var i = 2; i <= count; i += step) {
		code.push(0x20);
		append(code, leb(i > 2 ? i - step : 1));
		code.push(0x42, i & 63, 0x7c, 0x22);
		append(code, leb(i));
		code.push(0x42, 3, 0x7e, 0x21);
		append(code, leb(i));
		last = i;
	}
	code.push(0x20);
	append(code, leb(last));

	// One declaration of count locals of i64.
	var declarations = [1];
	append(declarations, leb(count));
	declarations.push(I64);

	try {
		var instance = new WebAssembly.Instance(new WebAssembly.Module(moduleBytes({
			types: [[[I64], [I64]]],
			funcs: [[0, declarations, code]],
			exports: [str('f').concat([0, 0])]
		})));

		for (var k = 0; k < 3; k++) {
			P(count + ' ' + instance.exports.f(BigInt(k) * 0x123456789n));
		}
	} catch (error) {
		P(count + ' ' + error);
	}
}
