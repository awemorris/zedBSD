// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The worker of api-page.html: says what it sees of the WebAssembly object.

(function () {
	if (!('WebAssembly' in self)) {
		postMessage('hidden');
		return;
	}
	var empty = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0]);
	var made = new WebAssembly.Module(empty);
	var thrown = 'nothing';
	try {
		new WebAssembly.Module(new Uint8Array(3));
	} catch (error) {
		thrown = error instanceof WebAssembly.CompileError ? 'CompileError' : error.name;
	}
	var said = [typeof WebAssembly, made instanceof WebAssembly.Module, WebAssembly.Module.exports(made).length, thrown];
	var tag = new WebAssembly.Tag({ parameters: ['i32'] });
	var exception = new WebAssembly.Exception(tag, [3]);
	said.push(exception.getArg(tag, 0), WebAssembly.JSTag instanceof WebAssembly.Tag);
	var cloned = 'cloned';
	try {
		structuredClone(exception);
	} catch (error) {
		cloned = error.name;
	}
	said.push(cloned);
	WebAssembly.instantiate(empty).then(function (pair) {
		said.push(pair.instance instanceof WebAssembly.Instance);
		postMessage(said.join());
	});
})();
