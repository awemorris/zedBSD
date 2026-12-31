#!/bin/sh
# Checks on the Linux host execCommand('delete') with an empty inline element (an empty <b>, a custom element with
# nothing in it) just before the caret: the element goes with the character before it in one input event, undo brings
# both back, and what is drawn (an inline element with a width, a picture) is deleted as before.
# Last line: browser-editing-empty-inline-delete-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-empty-inline-delete-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-editing-empty-inline-delete}
name=browser-editing-empty-inline-delete-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>delete before an empty inline element</title>
<body>
<script>
function check(label, got, expected) {
	console.log((got === expected ? 'PASS ' : 'FAIL ') + label + (got === expected ? '' : ': expected ' + expected + ', got ' + got));
}
var inputs = 0;
function host(markup) {
	var h = document.body.appendChild(document.createElement('div'));
	h.contentEditable = 'true';
	h.innerHTML = markup;
	h.addEventListener('input', function () { inputs++; });
	h.focus();
	return h;
}
function run(h, offset, command, node) {
	getSelection().collapse(node || h, offset);
	inputs = 0;
	return document.execCommand(command || 'delete');
}
function caret() {
	var s = getSelection(), n = s.anchorNode;
	return (n.nodeType === 3 ? '#' + n.data : n.nodeName) + ' ' + s.anchorOffset;
}

var h = host('<b></b>');
check('alone-returns', String(run(h, 1)), 'true');
check('alone', h.innerHTML, '');
check('alone-input', String(inputs), '1');
check('alone-caret', caret(), 'DIV 0');
h.remove();

h = host('abc<b></b>');
check('after-text-returns', String(run(h, 2)), 'true');
check('after-text', h.innerHTML, 'ab');
check('after-text-input', String(inputs), '1');
check('after-text-caret', caret(), '#ab 2');
document.execCommand('undo');
check('undo', h.innerHTML, 'abc<b></b>');
h.remove();

h = host('ab<b></b><i></i>');
run(h, 3);
check('two', h.innerHTML, 'a');
h.remove();

h = host('<p>a<b></b></p>');
run(h, 2, 'delete', h.firstChild);
check('paragraph', h.innerHTML, '<p><br></p>');
h.remove();

var log = [];
customElements.define('x-empty', class extends HTMLElement { disconnectedCallback() { log.push('disconnected'); } });
h = host('');
h.appendChild(document.createElement('x-empty'));
run(h, 1);
check('custom', h.innerHTML, '');
check('custom-reaction', log.join(' '), 'disconnected');
h.remove();

// What is drawn stays as it was deleted before.
h = host('ab<span style="padding: 0 5px"></span>');
run(h, 2);
check('width', h.innerHTML, 'a<span style="padding: 0 5px"></span>');
h.remove();

h = host('a<b>x</b>');
run(h, 2);
check('filled', h.innerHTML, 'a');
h.remove();

h = host('ab<img>');
run(h, 2);
check('picture', h.innerHTML, 'ab');
h.remove();

h = host('<b></b>abc');
run(h, 0, 'forwardDelete');
check('forward', h.innerHTML, '<b></b>bc');
h.remove();
console.log('DONE');
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>"$work/test.err"
status=$?
grep '^FAIL' "$work/test.out"
passed=$(grep -c '^PASS' "$work/test.out")
if [ "$status" -ne 0 ] || [ "$passed" -ne 17 ] || grep -q '^FAIL' "$work/test.out" || ! grep -q '^DONE' "$work/test.out"; then
	echo "test: exit $status, $passed of 17 passed"
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
exit 0
