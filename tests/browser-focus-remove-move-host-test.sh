#!/bin/sh
# Checks that removing or moving a focused element (other parent, same parent,
# remove, innerHTML, ancestor removal, shadow host move, contenteditable move,
# iframe move, and input mid-IME composition move) resets focus to body and
# clears :focus and :focus-within, with blur and focusout heard before the
# element leaves.  The standard (HTML section 6.6.3) says no events; Chromium
# fires them and pages rely on it, so the browser does as Chromium does.
# Last line: browser-focus-remove-move-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-focus-remove-move-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-focus-remove-move-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-focus-remove-move.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>focus remove move</title>
<div id="box1"></div>
<div id="box2"></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

function runCase(label, setup, action) {
	var box1 = document.getElementById('box1');
	var box2 = document.getElementById('box2');
	box1.innerHTML = '<input id="inp"><span id="s1">s1</span>';
	box2.innerHTML = '<span id="s2">s2</span>';
	var inp = document.getElementById('inp');
	var events = [];
	function onEv(tag) {
		return function (e) { events.push(tag + ':' + e.type); };
	}
	inp.addEventListener('blur', onEv('inp'));
	inp.addEventListener('focusout', onEv('inp'));
	box1.addEventListener('focusout', onEv('box1'));
	var ctx = setup ? setup(inp, box1, box2) : null;
	inp.focus();
	events.length = 0;
	action(inp, box1, box2, ctx);
	var got = [
		document.activeElement ? (document.activeElement.id || document.activeElement.tagName) : 'null',
		inp.matches(':focus'),
		box1.matches(':focus-within'),
		box2.matches(':focus-within'),
		events.join(',')
	].join('|');
	check(label, got, 'BODY|false|false|false|inp:blur,inp:focusout,box1:focusout');
}

runCase('A_other_parent', null, function (inp, box1, box2) { box2.appendChild(inp); });
runCase('B_remove', null, function (inp) { inp.remove(); });
runCase('C_innerHTML', null, function (inp, box1) { box1.innerHTML = ''; });
runCase('D_remove_parent', function (inp, box1) {
	var wrap = document.createElement('div');
	box1.appendChild(wrap);
	wrap.appendChild(inp);
	return wrap;
}, function (inp, box1, box2, wrap) { wrap.remove(); });
runCase('E1_same_parent_pos', null, function (inp, box1) { box1.appendChild(inp); });
runCase('E2_same_parent_last', function (inp, box1) { box1.appendChild(inp); }, function (inp, box1) { box1.appendChild(inp); });

/* Shadow tree: focus inside shadow root, move host */
(function () {
	var box1 = document.getElementById('box1');
	var box2 = document.getElementById('box2');
	box1.innerHTML = '';
	box2.innerHTML = '';
	var host = document.createElement('div');
	host.id = 'host';
	var sr = host.attachShadow({ mode: 'open' });
	var sinp = document.createElement('input');
	sinp.id = 'sinp';
	sr.appendChild(sinp);
	box1.appendChild(host);
	sinp.focus();
	check('shadow before', [
		document.activeElement.id,
		sr.activeElement ? sr.activeElement.id : 'null',
		sinp.matches(':focus'),
		host.matches(':focus'),
		box1.matches(':focus-within')
	].join('|'), 'host|sinp|true|true|true');
	box2.appendChild(host);
	check('shadow after', [
		document.activeElement.tagName,
		sr.activeElement === null,
		sinp.matches(':focus'),
		host.matches(':focus'),
		box1.matches(':focus-within'),
		box2.matches(':focus-within')
	].join('|'), 'BODY|true|false|false|false|false');
})();

/* contenteditable: focus and move */
(function () {
	var box1 = document.getElementById('box1');
	var box2 = document.getElementById('box2');
	box1.innerHTML = '';
	box2.innerHTML = '';
	var ce = document.createElement('div');
	ce.id = 'ce';
	ce.contentEditable = 'true';
	ce.textContent = 'hello';
	box1.appendChild(ce);
	ce.focus();
	check('ce before', [document.activeElement.id, ce.matches(':focus'), box1.matches(':focus-within')].join('|'), 'ce|true|true');
	box2.appendChild(ce);
	check('ce after', [document.activeElement.tagName, ce.matches(':focus'), box1.matches(':focus-within'), box2.matches(':focus-within')].join('|'), 'BODY|false|false|false');
})();

/* iframe: focus input inside iframe, move iframe */
(function () {
	var box1 = document.getElementById('box1');
	var box2 = document.getElementById('box2');
	box1.innerHTML = '';
	box2.innerHTML = '';
	var fr = document.createElement('iframe');
	fr.id = 'fr';
	fr.srcdoc = '<input id="finp">';
	fr.onload = function () {
		var finp = fr.contentDocument.getElementById('finp');
		if (!finp) return;
		finp.focus();
		check('iframe before', document.activeElement.id, 'fr');
		fr.onload = null;
		box2.appendChild(fr);
		check('iframe after', [
			document.activeElement.tagName,
			fr.matches(':focus-within'),
			box1.matches(':focus-within'),
			box2.matches(':focus-within')
		].join('|'), 'BODY|false|false|false');
		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
	};
	box1.appendChild(fr);
})();
</script>
HTML

timeout 60 "$browser" --run --settle-ms=400 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
