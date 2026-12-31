// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The modules later.js and later-end.js compile, made by a script.

// The bytes of an unsigned number, seven bits a byte.
function leb(number) {
	var out = [];
	do {
		var low = number % 128;
		number = Math.floor(number / 128);
		out.push(number ? low + 128 : low);
	} while (number);
	return out;
}

// A section: its number, its length, its body.
function section(id, body) {
	return [id].concat(leb(body.length), body);
}

// A body of a function () -> i32 of some 4 KiB: 1400 times "i32.const 1; drop", then what it ends with.
function fatBody(ending) {
	var repeats = 1400;
	var body = new Uint8Array(1 + repeats * 3 + ending.length);
	for (var index = 0; index < repeats; index++) {
		body[1 + index * 3] = 0x41;
		body[2 + index * 3] = 0x01;
		body[3 + index * 3] = 0x1a;
	}
	body.set(ending, 1 + repeats * 3);
	return body;
}

// The whole module: functions of () -> i32 that answer 7 (the last one is wrong when asked), the first of them
// exported as "g".  With a start, it imports env.f and its start function, the last, calls it.
function makeModule(functions, wrong, start) {
	var good = fatBody([0x41, 0x07, 0x0b]);
	var bad = fatBody([0x42, 0x00, 0x0b]);
	var imports = start ? 1 : 0;
	var head = [0, 97, 115, 109, 1, 0, 0, 0].concat(section(1, [2, 0x60, 0, 1, 0x7f, 0x60, 0, 0]));
	if (start)
		head = head.concat(section(2, [1, 3, 101, 110, 118, 1, 102, 0, 1]));
	var declared = leb(functions + (start ? 1 : 0));
	for (var index = 0; index < functions; index++)
		declared.push(0);
	if (start)
		declared.push(1);
	head = head.concat(section(3, declared));
	head = head.concat(section(7, [1, 1, 103, 0, imports]));
	if (start)
		head = head.concat(section(8, leb(imports + functions)));

	var startBody = [0, 0x10, 0x00, 0x0b];
	var count = leb(functions + (start ? 1 : 0));
	var code = count.length;
	var size = leb(good.length);
	code += functions * (size.length + good.length);
	if (start)
		code += 1 + startBody.length;

	var codeHead = [10].concat(leb(code), count);
	var module = new Uint8Array(head.length + 1 + leb(code).length + code);
	module.set(head, 0);
	module.set(codeHead, head.length);
	var at = head.length + codeHead.length;
	for (var each = 0; each < functions; each++) {
		module.set(size, at);
		at += size.length;
		module.set(wrong && each === functions - 1 ? bad : good, at);
		at += good.length;
	}
	if (start) {
		module.set([startBody.length].concat(startBody), at);
		at += 1 + startBody.length;
	}
	return module;
}

// A valid module of the bytes of a custom section, which takes no time to check.
function makePadded(padding) {
	var size = leb(padding + 1);
	var module = new Uint8Array(8 + 1 + size.length + 1 + padding);
	module.set([0, 97, 115, 109, 1, 0, 0, 0, 0], 0);
	module.set(size, 9);
	return module;
}
