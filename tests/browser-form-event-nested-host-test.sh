#!/bin/sh
# Checks how far a form's submit and reset go: a form inside another (which a
# script, or a button left open in the source, makes) keeps them from the outer
# form's listeners and from everything above it, whoever sent them; they still
# pass on the way down, other events pass both ways.  A submit stays in the
# shadow tree of its form, with a button or without.
# Last line: browser-form-event-nested-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-form-event-nested-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-form-event-nested}
name=browser-form-event-nested-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>nested forms</title>
<div id="top"><form id="outer"><div id="middle"><input id="field"></div></form></div>
<form id="open"><button id="unclosed"></form><form id="second"><button id="send"></form>
<script>
var failed = 0, log = [];
function check(label, want) {
	var got = log.join(' ');
	log = [];
	console.log((got === want ? 'PASS ' : 'FAIL ') + label + (got === want ? '' : ': ' + got));
	if (got !== want)
		failed = 1;
}
function id(name) { return document.getElementById(name); }

var inner = document.createElement('form');
inner.id = 'inner';
inner.innerHTML = '<button id="button"></button>';
id('middle').append(inner);
['submit', 'reset', 'other'].forEach(function (type) {
	['top', 'outer', 'middle', 'inner', 'field'].forEach(function (name) {
		id(name).addEventListener(type, function (e) { log.push(name); e.preventDefault(); });
	});
	document.addEventListener(type, function () { log.push('document'); });
	id('outer').addEventListener(type, function () { log.push('down'); }, true);
});
id('outer').onsubmit = function () { log.push('handler'); };

id('button').click();
check('submit of the inner form', 'down inner middle');
inner.reset();
check('reset of the inner form', 'down inner middle');
id('field').dispatchEvent(new Event('submit', { bubbles: true }));
check('submit sent by a script to a field', 'down field middle');
id('field').dispatchEvent(new Event('other', { bubbles: true }));
check('another event', 'down field middle outer top document');
id('outer').requestSubmit();
check('submit of the outer form', 'down outer handler top document');

// The second form of the source is inside the button that was left open.
['open', 'second'].forEach(function (name) {
	id(name).onsubmit = function (e) { log.push(name); return false; };
});
id('send').click();
check('form inside an open button', 'second');

// A form of a shadow tree whose host is inside another form.
var host = document.createElement('div'), root = host.attachShadow({ mode: 'open' }), shut = document.createElement('form');
id('middle').append(host);
root.append(shut);
root.addEventListener('submit', function (e) { log.push('root', e.composed); e.preventDefault(); });
host.addEventListener('submit', function () { log.push('host'); });
shut.requestSubmit();
check('submit without a button in a shadow tree', 'root false');
shut.append(document.createElement('button'));
shut.firstChild.click();
check('submit by a button in a shadow tree', 'root true');
console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
