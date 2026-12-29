#!/bin/sh
# Checks what a file input holds: files (a FileList), value, the values a script
# may give them, reset, clone and type changes, FileList itself, FormData, the
# multipart body and the required check.
# Last line: browser-file-input-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-file-input-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-file-input}
name=browser-file-input-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/file-input.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>file input</title>
<form id="f">
  <input id="a" type="file" name="f" value="ignored">
  <input id="m" type="file" name="m" multiple>
  <input id="t" type="text" name="t">
</form>
<script>
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + String(got) + ', want ' + String(want));
	}
}

function thrown(f) {
	try {
		f();
	} catch (e) {
		return e.name + ': ' + e.message;
	}
	return 'no exception';
}

function errorName(f) {
	try {
		f();
	} catch (e) {
		return e.name;
	}
	return 'no exception';
}

function transfer(files) {
	var d = new DataTransfer(), i;
	for (i = 0; i < files.length; i++) d.items.add(files[i]);
	return d;
}

function lengthOf(list) { return list === null || list === undefined ? String(list) : list.length; }

var f = document.getElementById('f');
var a = document.getElementById('a');
var m = document.getElementById('m');
var t = document.getElementById('t');
var events = 0;
a.addEventListener('input', function () { events++; });
a.addEventListener('change', function () { events++; });

try {
	/* T1: nothing chosen, and another type. */
	var none = a.files;
	check('empty-length', lengthOf(none), 0);
	check('empty-tag', Object.prototype.toString.call(none), '[object FileList]');
	check('empty-instance', none instanceof FileList, true);
	check('empty-same', a.files === none, true);
	check('empty-value', a.value, '');
	check('text-files', t.files, null);

	/* T2: two files into an input without multiple. */
	var one = new File(['abc'], 'あ b.txt', {type: 'text/plain'});
	var two = new File(['de'], 'c.txt', {type: 'text/plain'});
	var dt = transfer([one, two]);
	var list = dt.files;
	check('transfer-instance', list instanceof FileList, true);
	a.files = list;
	check('set-same', a.files === list, true);
	check('set-length', lengthOf(a.files), 2);
	check('set-value', a.value, 'C:\\fakepath\\あ b.txt');
	check('set-events', events, 0);

	/* The value is the real name, whatever the page puts on File.prototype. */
	var nameDescriptor = Object.getOwnPropertyDescriptor(File.prototype, 'name');
	Object.defineProperty(File.prototype, 'name', {get: function () { return 'fake'; }, configurable: true});
	a.files = transfer([two]).files;
	check('hijacked-name', a.value, 'C:\\fakepath\\c.txt');
	Object.defineProperty(File.prototype, 'name', nameDescriptor);
	a.files = list;

	/* T3: values that change nothing, values that throw, another type. */
	a.files = null;
	a.files = undefined;
	check('set-nullish', a.files === list, true);
	var convert = "TypeError: Failed to set the 'files' property on 'HTMLInputElement': Failed to convert value to 'FileList'.";
	check('set-object', thrown(function () { a.files = {}; }), convert);
	check('set-array', thrown(function () { a.files = []; }), convert);
	check('text-set-object', thrown(function () { t.files = {}; }), convert);
	t.files = list;
	check('text-set-list', t.files, null);
	check('text-value', t.value, '');
	check('set-text', errorName(function () { a.value = 'x'; }), 'InvalidStateError');
	check('set-text-keeps', a.files === list, true);

	/* T4: emptying, reset, type changes, clone, the value attribute. */
	a.value = '';
	check('cleared-length', lengthOf(a.files), 0);
	check('cleared-new', a.files !== list, true);
	check('cleared-old', list.length, 2);
	check('cleared-value', a.value, '');
	a.files = list;
	f.reset();
	check('reset-length', lengthOf(a.files), 0);
	check('reset-value', a.value, '');
	check('reset-events', events, 0);
	a.files = list;
	a.type = 'text';
	check('type-text-files', a.files, null);
	a.type = 'file';
	check('type-back-length', lengthOf(a.files), 0);
	check('type-back-value', a.value, '');
	a.files = list;
	var copy = a.cloneNode();
	check('clone-length', lengthOf(copy.files), 2);
	check('clone-file', copy.files !== null && copy.files !== undefined && copy.files[0] === list[0], true);
	check('clone-value', copy.value, 'C:\\fakepath\\あ b.txt');
	var lone = document.createElement('input');
	lone.type = 'file';
	lone.files = list;
	check('lone-value', lone.value, 'C:\\fakepath\\あ b.txt');
	check('lone-clone-length', lengthOf(lone.cloneNode(true).files), 2);
	a.setAttribute('value', 'other');
	a.defaultValue = 'else';
	check('value-attribute', a.value, 'C:\\fakepath\\あ b.txt');

	/* T5: FileList. */
	check('item-0', list.item(0) === list[0], true);
	check('item-name', list.item(0).name, 'あ b.txt');
	check('item-9', list.item(9), null);
	check('item-negative', list.item(-1), null);
	check('item-string', list.item('1') === list[1], true);
	check('item-missing', thrown(function () { list.item(); }),
	    "TypeError: Failed to execute 'item' on 'FileList': 1 argument required, but only 0 present.");
	check('keys', Object.keys(list).join(','), '0,1');
	var names = [], file;
	for (file of list) names.push(file.name);
	check('for-of', names.join('|'), 'あ b.txt|c.txt');
	check('constructor', thrown(function () { new FileList(); }), "TypeError: Failed to construct 'FileList': Illegal constructor");
	check('iterator', FileList.prototype[Symbol.iterator] === Array.prototype.values, true);
	check('readonly-index', errorName(function () { 'use strict'; list[0] = 1; }), 'TypeError');
	check('readonly-kept', list[0].name, 'あ b.txt');

	/* T6: FormData, required. */
	a.files = null;
	a.value = '';
	var empty = new FormData(f).get('f');
	check('empty-entry-file', empty instanceof File, true);
	check('empty-entry-name', empty.name, '');
	check('empty-entry-size', empty.size, 0);
	check('empty-entry-type', empty.type, 'application/octet-stream');
	a.required = true;
	check('required-missing', a.validity.valueMissing, true);
	check('required-invalid', a.matches(':invalid'), true);
	a.files = transfer([new File(['abc'], 'x.txt', {type: 'text/plain'})]).files;
	check('required-present', a.validity.valueMissing, false);
	check('required-valid', a.matches(':valid'), true);
	a.value = '';
	check('required-cleared', a.matches(':invalid'), true);
	a.files = list;
	var all = new FormData(f).getAll('f');
	check('entries-count', all.length, 2);
	check('entries-first', all[0] === list[0], true);
	check('entries-second', all[1] === list[1], true);
	a.files = transfer([new File(['abc'], 'x.txt', {type: 'text/plain'})]).files;
	new Response(new FormData(f)).text().then(function (body) {
		check('body-filename', body.indexOf('filename="x.txt"') >= 0, true);
		check('body-type', body.indexOf('Content-Type: text/plain') >= 0, true);
		check('body-bytes', body.indexOf('\r\n\r\nabc\r\n') >= 0, true);
		console.log('PASS end');
	}, function (e) {
		console.log('FAIL body: ' + e);
	});
} catch (e) {
	console.log('FAIL threw: ' + e.name + ': ' + e.message);
}
</script>
HTML

timeout 60 "$browser" --run "$work/file-input.html" > "$work/file-input.out" 2>&1
grep -E '^(PASS|FAIL) ' "$work/file-input.out" > "$work/file-input.got" || true
cat "$work/file-input.got"

if ! grep -q '^PASS end$' "$work/file-input.got" || grep -q '^FAIL ' "$work/file-input.got"; then
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
