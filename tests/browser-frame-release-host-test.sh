#!/bin/sh
# Checks that a frame that was taken out of the page is freed with its window
# and its document: one whose field had the focus, one with such a frame in
# it, one that shows another document now, and one that was the first of the
# page to use an interface whose objects the frames of a page share
# (bind/surface-group.c).  The page's own objects of that interface work
# after it.
# Last line: browser-frame-release-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-release-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-frame-release-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-frame-release.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>frame release</title><body>
<script>
var cases = [
	['plain', '<p>text</p>', function () {}],
	['focus', '<input id=i>', function (frame) {
		var input = frame.contentDocument.getElementById('i');
		input.focus();
		if (frame.contentDocument.activeElement !== input)
			console.log('FAIL focus: the field did not take it');
	}],
	['focus-inner', '<iframe srcdoc="<input id=i>"></iframe>', function (frame) {
		var input = frame.contentWindow.frames[0].document.getElementById('i');
		input.focus();
		if (input.ownerDocument.activeElement !== input)
			console.log('FAIL focus-inner: the field did not take it');
	}],
	['focus-replaced', '<input id=i>', function (frame) {
		var input = frame.contentDocument.getElementById('i');
		input.focus();
		if (frame.contentDocument.activeElement !== input)
			console.log('FAIL focus-replaced: the field did not take it');
		replaced = frame;
	}],
	['focus-emptied', '<input id=i>', function (frame) {
		frame.contentDocument.getElementById('i').focus();
		emptied = frame.parentNode;
	}],
	['shared-interface', '<p>text</p>', function (frame) {
		var pattern = new frame.contentWindow.URLPattern({ pathname: '/a/:b' });
		if (!pattern.test('https://example.com/a/c'))
			console.log('FAIL shared-interface: the pattern');
	}]
], replaced = null, emptied = null;

function churn() {
	var list = [], k;
	for (k = 0; k < 20000; k++) {
		list.push({ number: k, more: [k, k] });
		if (list.length > 100)
			list = [];
	}
}

// Asks in tasks of their own, for a WeakRef keeps what it gave until the end of one.
function wait(label, weak, left, next) {
	churn();
	if (!weak.deref()) {
		console.log('PASS ' + label);
		next();
	} else if (left === 0) {
		console.log('FAIL ' + label + ': the frame is still there');
		next();
	} else {
		setTimeout(wait, 1, label, weak, left - 1, next);
	}
}

function run(index) {
	var item = cases[index], frame;
	if (!item) {
		var pattern = new URLPattern({ pathname: '/a/:b' });
		console.log((pattern.test('https://example.com/a/c') && pattern.pathname === '/a/:b' ? 'PASS' : 'FAIL') + ' the page\'s own object');
		console.log('done');
		return;
	}
	frame = document.createElement('iframe');
	frame.srcdoc = item[1];
	frame.onload = function () {
		frame.onload = null;
		setTimeout(function () {
			var weak;
			item[2](frame);
			weak = new WeakRef(frame.contentDocument);
			if (replaced) {
				// The frame stays and shows another document; a node goes out of the page after that.
				replaced = null;
				frame.onload = function () {
					this.onload = null;
					document.body.appendChild(document.createElement('p')).remove();
				};
				frame.srcdoc = '<p>other</p>';
			} else if (emptied) {
				emptied.textContent = '';
				emptied = null;
			} else {
				frame.remove();
			}
			frame = null;
			setTimeout(wait, 1, item[0], weak, 100, function () { run(index + 1); });
		}, 1);
	};
	document.body.appendChild(frame);
}
run(0);
</script>
HTML

output=$(VM_GC_BODIES=1 timeout 60 "$browser" --run --settle-ms=25000 "$work/page.html" 2>&1)
code=$?
printf '%s\n' "$output" | grep -E 'PASS|FAIL|done'
passed=$(printf '%s\n' "$output" | grep -c 'PASS')
if [ "$passed" -eq 7 ] && ! printf '%s\n' "$output" | grep -q 'FAIL' && printf '%s\n' "$output" | grep -q '^done$'; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL (exit $code, $passed passed)"
exit 1
