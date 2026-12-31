// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// Every load and store, with offsets and addresses at the edges of the memory
// and of the widths, with growth of the memory between the rounds; then the
// long run of two instances on one memory (module.js), which grows it while
// loops of the other instance write at its end.

// The result types of the loads 0x28..0x35 and the value types of the stores 0x36..0x3e.
var loadTypes = [I32, I64, F32, F64, I32, I32, I32, I32, I64, I64, I64, I64, I64, I64];
var storeTypes = [I32, I64, F32, F64, I32, I32, I64, I64, I64];

var offsets = [0, 1, 2, 3, 5, 8, 127, 128, 255, 4095, 4096, 32760, 65528, 65529, 65532, 65535, 65536, 65537,
	131064, 131072, 0x7ffffff8, 0x7fffffff, 0x80000000, 0xfffffff8, 0xffffffff];
var addresses = [0, 1, 3, 7, 65527, 65528, 65529, 65531, 65532, 65533, 65534, 65535, 65536,
	131063, 131064, 131068, 131070, 131071, 131072, 0x7fffffff, -2147483648, -1, -4, -8, -65536];

var types = [];
var functions = [];
var exported = [];

// Adds a type and returns its index.
function typeIndex(parameters, results) {
	types.push([parameters, results]);
	return types.length - 1;
}

// Adds a function and exports it by name.
function addFunction(name, type, body) {
	exported.push(str(name).concat([0], leb(functions.length)));
	functions.push([type, [0], body]);
}

// One function for each load and offset, and for each store and offset.
for (var k = 0; k < 14; k++) {
	for (var offset of offsets) {
		addFunction('l' + k + '_' + offset, typeIndex([I32], [loadTypes[k]]),
			[0x20, 0, 0x28 + k, 0].concat(leb(offset)));
	}
}
for (var k = 0; k < 9; k++) {
	for (var offset of offsets) {
		addFunction('s' + k + '_' + offset, typeIndex([I32, storeTypes[k]], []),
			[0x20, 0, 0x20, 1, 0x36 + k, 0].concat(leb(offset)));
	}
}
exported.push(str('m').concat([2, 0]));
addFunction('grow', typeIndex([I32], [I32]), [0x20, 0, 0x40, 0]);

var accessor = new WebAssembly.Instance(new WebAssembly.Module(moduleBytes({
	types: types,
	funcs: functions,
	mem: [1, 1, 3],
	exports: exported
}))).exports;

// A hash of the bytes near the places the accesses reach.
function hash() {
	var h = 0;
	var bytes = new Uint8Array(accessor.m.buffer);

	for (var start of [0, 60000, 65400, 131000 - 65536, 130900]) {
		for (var j = 0; j < 300 && start + j < bytes.length; j++) {
			h = (Math.imul(h, 31) + bytes[start + j]) | 0;
		}
	}
	return h;
}

// What a call gave, or "T" for a trap.
function outcome(call) {
	try {
		return String(call());
	} catch (error) {
		return error instanceof WebAssembly.RuntimeError ? 'T' : String(error);
	}
}

// Three rounds, each over a fresh pattern and with a grown memory after it.
for (var round = 0; round < 3; round++) {
	var memory = new Uint8Array(accessor.m.buffer);

	for (var i = 0; i < memory.length; i++) {
		memory[i] = (i * 37 + round * 11 + (i >> 8)) & 255;
	}
	for (var k = 0; k < 14; k++) {
		for (var offset of offsets) {
			var line = round + ' l' + k + '_' + offset;

			for (var address of addresses) {
				line += ' ' + outcome(function () { return accessor['l' + k + '_' + offset](address); });
			}
			P(line);
		}
	}
	for (var k = 0; k < 9; k++) {
		for (var offset of offsets) {
			var line = round + ' s' + k + '_' + offset;
			var value = storeTypes[k] == I64 ? 0x8182838485868788n :
				storeTypes[k] == I32 ? 0x81828384 | 0 : 1.5e-3;

			for (var address of addresses) {
				line += ' ' + outcome(function () {
					accessor['s' + k + '_' + offset](address, value);
					return '.';
				});
			}
			P(line + ' ' + hash());
		}
	}
	P('grow ' + accessor.grow(1) + ' ' + accessor.grow(-1) + ' ' + accessor.grow(65535));
}

runShared([150, 300], 3000);
