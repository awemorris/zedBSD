#!/bin/sh
# Checks typing and deletion at link (<a href>), inline element, and void unit
# (<br>, <hr>) boundaries in contenteditable, including <a> without href,
# nested <a><b>mid</b></a>, empty <a>, <a> as editing host, editing host inside
# <a>, full-link selection replacement, partial selection replacement, caret
# and range ends placed inside <br>/<hr>, and unchanged Backspace/Delete.
# Last line: browser-editing-link-boundary-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-link-boundary-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-editing-link-boundary.XXXXXX")}
name=browser-editing-link-boundary-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>editing link boundary</title>
<div id="box"></div>
<script>
var failed = 0;
function check(label, got, exp) {
	if (got === exp) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got + ' expected ' + exp);
		failed = 1;
	}
}
function mkDiv(html) {
	box.innerHTML = '<div id="ed" contenteditable="true">' + html + '</div>';
	var ed = document.getElementById('ed');
	ed.focus();
	return ed;
}
function setCaret(node, off) {
	var s = getSelection(), r = document.createRange();
	r.setStart(node, off);
	r.collapse(true);
	s.removeAllRanges();
	s.addRange(r);
}
function setSpan(n1, o1, n2, o2) {
	var s = getSelection(), r = document.createRange();
	r.setStart(n1, o1);
	r.setEnd(n2, o2);
	s.removeAllRanges();
	s.addRange(r);
}
var cases = [
	// <a href> typing at edges
	['a-alone-start', function () { var ed = mkDiv('<a href="#x">mid</a>'); setCaret(ed.firstChild.firstChild, 0); return ed; }, '<div id="ed" contenteditable="true">X<a href="#x">mid</a></div>'],
	['a-alone-end', function () { var ed = mkDiv('<a href="#x">mid</a>'); setCaret(ed.firstChild.firstChild, 3); return ed; }, '<div id="ed" contenteditable="true"><a href="#x">mid</a>X</div>'],
	['a-wrap-start', function () { var ed = mkDiv('pre<a href="#x">mid</a>post'); setCaret(ed.querySelector('a').firstChild, 0); return ed; }, '<div id="ed" contenteditable="true">preX<a href="#x">mid</a>post</div>'],
	['a-wrap-end', function () { var ed = mkDiv('pre<a href="#x">mid</a>post'); setCaret(ed.querySelector('a').firstChild, 3); return ed; }, '<div id="ed" contenteditable="true">pre<a href="#x">mid</a>Xpost</div>'],
	// <b>, <i>, <code> stay inside
	['b-alone-start', function () { var ed = mkDiv('<b>mid</b>'); setCaret(ed.firstChild.firstChild, 0); return ed; }, '<div id="ed" contenteditable="true"><b>Xmid</b></div>'],
	['b-alone-end', function () { var ed = mkDiv('<b>mid</b>'); setCaret(ed.firstChild.firstChild, 3); return ed; }, '<div id="ed" contenteditable="true"><b>midX</b></div>'],
	['b-wrap-start', function () { var ed = mkDiv('pre<b>mid</b>post'); setCaret(ed.querySelector('b').firstChild, 0); return ed; }, '<div id="ed" contenteditable="true">preX<b>mid</b>post</div>'],
	['b-wrap-end', function () { var ed = mkDiv('pre<b>mid</b>post'); setCaret(ed.querySelector('b').firstChild, 3); return ed; }, '<div id="ed" contenteditable="true">pre<b>midX</b>post</div>'],
	['i-alone-start', function () { var ed = mkDiv('<i>mid</i>'); setCaret(ed.firstChild.firstChild, 0); return ed; }, '<div id="ed" contenteditable="true"><i>Xmid</i></div>'],
	['i-alone-end', function () { var ed = mkDiv('<i>mid</i>'); setCaret(ed.firstChild.firstChild, 3); return ed; }, '<div id="ed" contenteditable="true"><i>midX</i></div>'],
	['code-alone-start', function () { var ed = mkDiv('<code>mid</code>'); setCaret(ed.firstChild.firstChild, 0); return ed; }, '<div id="ed" contenteditable="true"><code>Xmid</code></div>'],
	['code-alone-end', function () { var ed = mkDiv('<code>mid</code>'); setCaret(ed.firstChild.firstChild, 3); return ed; }, '<div id="ed" contenteditable="true"><code>midX</code></div>'],
	// <a> without href stays inside
	['nohref-alone-start', function () { var ed = mkDiv('<a>mid</a>'); setCaret(ed.firstChild.firstChild, 0); return ed; }, '<div id="ed" contenteditable="true"><a>Xmid</a></div>'],
	['nohref-alone-end', function () { var ed = mkDiv('<a>mid</a>'); setCaret(ed.firstChild.firstChild, 3); return ed; }, '<div id="ed" contenteditable="true"><a>midX</a></div>'],
	['nohref-wrap-end', function () { var ed = mkDiv('pre<a>mid</a>post'); setCaret(ed.querySelector('a').firstChild, 3); return ed; }, '<div id="ed" contenteditable="true">pre<a>midX</a>post</div>'],
	// nested <a href><b>mid</b></a>
	['nested-b-alone-start', function () { var ed = mkDiv('<a href="#x"><b>mid</b></a>'); setCaret(ed.querySelector('b').firstChild, 0); return ed; }, '<div id="ed" contenteditable="true">X<a href="#x"><b>mid</b></a></div>'],
	['nested-b-alone-end', function () { var ed = mkDiv('<a href="#x"><b>mid</b></a>'); setCaret(ed.querySelector('b').firstChild, 3); return ed; }, '<div id="ed" contenteditable="true"><a href="#x"><b>mid</b></a>X</div>'],
	['nested-b-wrap-end', function () { var ed = mkDiv('pre<a href="#x"><b>mid</b></a>post'); setCaret(ed.querySelector('b').firstChild, 3); return ed; }, '<div id="ed" contenteditable="true">pre<a href="#x"><b>mid</b></a>Xpost</div>'],
	['nested-b-interior', function () { var ed = mkDiv('<a href="#x"><i>lo</i><b>mid</b></a>'); setCaret(ed.querySelector('b').firstChild, 0); return ed; }, '<div id="ed" contenteditable="true"><a href="#x"><i>loX</i><b>mid</b></a></div>'],
	// empty <a>
	['empty-a-alone', function () { var ed = mkDiv('<a href="#x"></a>'); setCaret(ed.querySelector('a'), 0); return ed; }, '<div id="ed" contenteditable="true">X<a href="#x"></a></div>'],
	['empty-a-wrap', function () { var ed = mkDiv('pre<a href="#x"></a>post'); setCaret(ed.querySelector('a'), 0); return ed; }, '<div id="ed" contenteditable="true">preX<a href="#x"></a>post</div>'],
	// <a> as editing host itself
	['a-is-host-start', function () { box.innerHTML = '<a id="ed" href="#x" contenteditable="true">mid</a>'; var ed = document.getElementById('ed'); ed.focus(); setCaret(ed.firstChild, 0); return ed; }, '<a id="ed" href="#x" contenteditable="true">Xmid</a>'],
	['a-is-host-end', function () { box.innerHTML = '<a id="ed" href="#x" contenteditable="true">mid</a>'; var ed = document.getElementById('ed'); ed.focus(); setCaret(ed.firstChild, 3); return ed; }, '<a id="ed" href="#x" contenteditable="true">midX</a>'],
	// editing host inside <a>
	['host-in-a-start', function () { box.innerHTML = '<a href="#x"><span id="ed" contenteditable="true">mid</span></a>'; var ed = document.getElementById('ed'); ed.focus(); setCaret(ed.firstChild, 0); return ed; }, '<a href="#x"><span id="ed" contenteditable="true">Xmid</span></a>'],
	['host-in-a-end', function () { box.innerHTML = '<a href="#x"><span id="ed" contenteditable="true">mid</span></a>'; var ed = document.getElementById('ed'); ed.focus(); setCaret(ed.firstChild, 3); return ed; }, '<a href="#x"><span id="ed" contenteditable="true">midX</span></a>'],
	// full-link and partial selection replacement
	['fullsel-text-alone', function () { var ed = mkDiv('<a href="#x">mid</a>'); setSpan(ed.firstChild.firstChild, 0, ed.firstChild.firstChild, 3); return ed; }, '<div id="ed" contenteditable="true">X</div>'],
	['fullsel-elem-alone', function () { var ed = mkDiv('<a href="#x">mid</a>'); setSpan(ed, 0, ed, 1); return ed; }, '<div id="ed" contenteditable="true">X</div>'],
	['fullsel-text-wrap', function () { var ed = mkDiv('pre<a href="#x">mid</a>post'); var t = ed.querySelector('a').firstChild; setSpan(t, 0, t, 3); return ed; }, '<div id="ed" contenteditable="true">pre<a href="#x">X</a>post</div>'],
	['fullsel-post-only', function () { var ed = mkDiv('<a href="#x">mid</a>post'); var t = ed.querySelector('a').firstChild; setSpan(t, 0, t, 3); return ed; }, '<div id="ed" contenteditable="true">Xpost</div>'],
	['partial-start-alone', function () { var ed = mkDiv('<a href="#x">mid</a>'); setSpan(ed.firstChild.firstChild, 0, ed.firstChild.firstChild, 1); return ed; }, '<div id="ed" contenteditable="true"><a href="#x">Xid</a></div>'],
	['partial-end-alone', function () { var ed = mkDiv('<a href="#x">mid</a>'); setSpan(ed.firstChild.firstChild, 2, ed.firstChild.firstChild, 3); return ed; }, '<div id="ed" contenteditable="true"><a href="#x">miX</a></div>'],
	// deletion at link boundary stays unchanged
	['backspace-a-end', function () { var ed = mkDiv('<a href="#x">mid</a>'); setCaret(ed.firstChild.firstChild, 3); return ed; }, '<div id="ed" contenteditable="true"><a href="#x">mi</a></div>'],
	['delete-a-start', function () { var ed = mkDiv('<a href="#x">mid</a>'); setCaret(ed.firstChild.firstChild, 0); return ed; }, '<div id="ed" contenteditable="true"><a href="#x">id</a></div>'],
	// caret and selection ends placed inside void unit elements (<br>, <hr>)
	['br-empty-two-keys', function () { var ed = mkDiv('<p><br></p>'); setCaret(ed.querySelector('br'), 0); return ed; }, '<div id="ed" contenteditable="true"><p>xy</p></div>', 2],
	['br-before-text', function () { var ed = mkDiv('<p><br>cd</p>'); setCaret(ed.querySelector('br'), 0); return ed; }, '<div id="ed" contenteditable="true"><p>x<br>cd</p></div>'],
	['br-span-to-after', function () { var ed = mkDiv('<p>ab<br>cd</p>'); var r = ed.querySelector('br'); setSpan(r, 0, r.nextSibling, 1); return ed; }, '<div id="ed" contenteditable="true"><p>abxd</p></div>'],
	['br-span-from-before', function () {
		var ed = mkDiv('<p>ab<br>cd</p>');
		var r = ed.querySelector('br');
		var ab = r.previousSibling;
		setSpan(ab, 1, r, 0);
		ed.addEventListener('beforeinput', function (e) {
			var ranges = e.getTargetRanges();
			var got = ranges.length === 1 ? ((ranges[0].startContainer === ab ? 'ab' : ranges[0].startContainer.nodeName) + ',' + ranges[0].startOffset + '-' + (ranges[0].endContainer === ab ? 'ab' : ranges[0].endContainer.nodeName) + ',' + ranges[0].endOffset) : ('len=' + ranges.length);
			check('br-span-from-before-target-range', got, 'ab,1-ab,2');
		});
		return ed;
	}, '<div id="ed" contenteditable="true"><p>ax<br>cd</p></div>'],
	['hr-caret', function () { var ed = mkDiv('<p>ab</p><hr><p>cd</p>'); setCaret(ed.querySelector('hr'), 0); return ed; }, '<div id="ed" contenteditable="true"><p>ab</p>x<hr><p>cd</p></div>']
];
var idx = 0;
function setup() {
	if (idx >= cases.length) {
		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
		return;
	}
	var ed = cases[idx][1]();
	var left = cases[idx][3] || 1;
	ed.addEventListener('keyup', function () {
		left--;
		if (left > 0) return;
		check(cases[idx][0], box.innerHTML, cases[idx][2]);
		idx++;
		setup();
	});
}
setup();
</script>
HTML

keys="X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,X,Backspace,Delete,x,y,x,x,x,x"
timeout 60 "$browser" --run --settle-ms=600 --key="$keys" --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
