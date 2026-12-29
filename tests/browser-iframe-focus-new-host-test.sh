#!/bin/sh
# Checks that focus() on elements inside a same-origin iframe document uses the
# frame's current layout rather than its last painted layout: newly inserted
# elements and newly shown containers accept focus immediately, while elements
# inside display:none containers or with visibility:hidden do not.
# Last line: browser-iframe-focus-new-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-focus-new-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-focus-new-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-iframe-focus-new.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>iframe focus new</title>
<iframe id="f" width="300" height="200" srcdoc="<!DOCTYPE html><meta charset=utf-8><body></body>"></iframe>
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
function activeId(d) {
	var a = d.activeElement;
	return a ? (a.id || a.tagName) : 'null';
}
var f = document.getElementById('f');
f.onload = function () {
	var d = f.contentDocument;

	var i = d.createElement('input');
	i.id = 'i';
	d.body.appendChild(i);
	i.focus();
	check('append-focus', activeId(d), 'i');

	var wrap = d.createElement('div');
	wrap.style.display = 'none';
	var j = d.createElement('input');
	j.id = 'j';
	wrap.appendChild(j);
	d.body.appendChild(wrap);
	j.focus();
	check('display-none-refused', activeId(d), 'i');

	wrap.style.display = '';
	j.focus();
	check('shown-div-focus', activeId(d), 'j');

	wrap.style.display = 'none';
	i.focus();
	j.focus();
	check('rehidden-div-refused', activeId(d), 'i');

	var v = d.createElement('input');
	v.id = 'v';
	v.style.visibility = 'hidden';
	d.body.appendChild(v);
	v.focus();
	check('visibility-hidden-refused', activeId(d), 'i');

	var vh = d.createElement('div');
	vh.style.visibility = 'hidden';
	var v2 = d.createElement('input');
	v2.id = 'v2';
	vh.appendChild(v2);
	d.body.appendChild(vh);
	v2.focus();
	check('ancestor-visibility-hidden-refused', activeId(d), 'i');

	setTimeout(function () {
		var k = d.createElement('button');
		k.id = 'k';
		k.textContent = 'k';
		d.body.appendChild(k);
		k.focus();
		check('later-append-focus', activeId(d), 'k');

		var vl = d.createElement('input');
		vl.id = 'vl';
		vl.style.visibility = 'hidden';
		d.body.appendChild(vl);
		vl.focus();
		check('later-visibility-hidden-refused', activeId(d), 'k');

		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
	}, 300);
};
</script>
HTML

timeout 60 "$browser" --run --settle-ms=900 --width=800 --height=600 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
