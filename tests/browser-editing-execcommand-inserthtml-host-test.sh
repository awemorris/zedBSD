#!/bin/sh
# Checks execCommand('insertHTML'), queryCommandSupported('insertHTML'), and
# queryCommandEnabled('insertHTML') across inline HTML, mid-line blocks,
# non-executing <script>, onerror handlers, stripped <style>, unclosed tags,
# table-row-only fragments, plaintext-only hosts, CSP enforcement, input
# controls, ending caret placement, input events, re-entrancy, and host removal.
# Last line: browser-editing-execcommand-inserthtml-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-execcommand-inserthtml-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-editing-execcommand-inserthtml.XXXXXX")}
name=browser-editing-execcommand-inserthtml-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>execCommand insertHTML</title>
<div id="box"></div>
<script>
var failed = 0;
function check(label, got, exp) {
	if (got === exp) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got [' + got + '] expected [' + exp + ']');
		failed = 1;
	}
}
function watch(el) {
	var evs = [];
	function on(e) {
		evs.push(e.type + '(' + e.inputType + ',' + JSON.stringify(e.data) + ',' + (e.cancelable ? 1 : 0) + ',' + (e.isComposing ? 1 : 0) + ')');
	}
	el.addEventListener('beforeinput', on);
	el.addEventListener('input', on);
	return { evs: evs, detach: function () { el.removeEventListener('beforeinput', on); el.removeEventListener('input', on); } };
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
function caretDesc(ed) {
	var s = getSelection();
	if (!s.rangeCount) return 'none';
	var r = s.getRangeAt(0);
	function label(n) {
		return n === ed ? '#ed' : (n.nodeType === 3 ? JSON.stringify(n.data) : '<' + n.localName + '>');
	}
	return (r.collapsed ? 'C:' : 'R:') + label(r.startContainer) + '@' + r.startOffset;
}

// 1. queryCommandSupported & no-focus
check('supported', document.queryCommandSupported('insertHTML'), true);
check('supported-case', document.queryCommandSupported('INSERTHTML'), true);
check('nofocus-en', document.queryCommandEnabled('insertHTML'), false);
check('nofocus-exec', document.execCommand('insertHTML', false, '<b>x</b>'), false);

// 2. Inline HTML at caret & range
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcd</div>';
	var ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 2);
	check('ce-en', document.queryCommandEnabled('insertHTML'), true);
	var w = watch(ed);
	check('inline-caret-ret', document.execCommand('insertHTML', false, '<b>XY</b>'), true);
	check('inline-caret-dom', ed.innerHTML, 'ab<b>XY</b>cd');
	check('inline-caret-caret', caretDesc(ed), 'C:"XY"@2');
	check('inline-caret-ev', w.evs.join(' '), 'input(,null,0,0)');

	ed.innerHTML = 'abcdef'; setSpan(ed.firstChild, 1, ed.firstChild, 5); w.evs.length = 0;
	check('inline-range-ret', document.execCommand('insertHTML', false, '<i>Z</i>'), true);
	check('inline-range-dom', ed.innerHTML, 'a<i>Z</i>f');
	check('inline-range-caret', caretDesc(ed), 'C:"Z"@1');
	check('inline-range-ev', w.evs.join(' '), 'input(,null,0,0)');
	w.detach();
})();

// 3. Block inserted mid-line
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcd</div>';
	var ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 2);
	var w = watch(ed);
	check('block-mid-div-ret', document.execCommand('insertHTML', false, 'X<p>MID</p>Y'), true);
	check('block-mid-div-dom', ed.innerHTML, 'abX<p>MID</p>Ycd');
	check('block-mid-div-caret', caretDesc(ed), 'C:"Y"@1');
	check('block-mid-div-ev', w.evs.join(' '), 'input(,null,0,0)');
	w.detach();

	box.innerHTML = '<div id="ed" contenteditable="true"><p>abcd</p></div>';
	ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild.firstChild, 2);
	check('block-mid-p-ret', document.execCommand('insertHTML', false, '<p>MID</p>'), true);
	check('block-mid-p-nonest', ed.querySelector('p p'), null);
	check('block-mid-p-text', ed.textContent, 'abMIDcd');
	check('block-mid-p-caret', caretDesc(ed), 'C:"MID"@3');
})();

// 4. <script> must NOT execute
window.__scriptRan = 0;
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">ab</div>';
	var ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 1);
	check('script-ret', document.execCommand('insertHTML', false, 'X<script>window.__scriptRan=1;<\/script>Y'), true);
	check('script-sync-ran', window.__scriptRan, 0);
	check('script-caret', caretDesc(ed), 'C:"Y"@1');
})();

// 5. <style> tag is stripped
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">ab</div>';
	var ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 1);
	check('style-ret', document.execCommand('insertHTML', false, '<style>#ed{color:rgb(1,2,3)}</style><span>Z</span>'), true);
	check('style-none', ed.querySelector('style'), null);
	check('style-color', getComputedStyle(ed).color === 'rgb(1, 2, 3)', false);
	check('style-text', ed.textContent, 'aZb');
})();

// 6. Unclosed tags
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcd</div>';
	var ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 2);
	check('unclosed-ret', document.execCommand('insertHTML', false, '<b><i>unclosed'), true);
	check('unclosed-dom', ed.innerHTML, 'ab<b><i>unclosed</i></b>cd');
	check('unclosed-caret', caretDesc(ed), 'C:"unclosed"@8');
})();

// 7. Table row only
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcd</div>';
	var ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 2);
	check('tr-only-ret', document.execCommand('insertHTML', false, '<tr><td>cell</td></tr>'), true);
	check('tr-only-text', ed.textContent, 'abcellcd');
	check('tr-only-notr', ed.querySelector('tr'), null);
})();

// 8. plaintext-only host
(function () {
	box.innerHTML = '<div id="ed" contenteditable="plaintext-only">abcd</div>';
	var ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 2);
	var w = watch(ed);
	check('plain-en', document.queryCommandEnabled('insertHTML'), true);
	check('plain-ret', document.execCommand('insertHTML', false, '<b>bold</b>'), true);
	check('plain-dom', ed.innerHTML, 'abboldcd');
	check('plain-ev', w.evs.join(' '), 'input(,null,0,0)');
	w.detach();
})();

// 9. Empty value at caret & range
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcd</div>';
	var ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 2);
	var w = watch(ed);
	check('empty-caret-ret', document.execCommand('insertHTML', false, ''), true);
	check('empty-caret-dom', ed.innerHTML, 'abcd');
	check('empty-caret-ev', w.evs.join(' '), 'input(,null,0,0)');
	setSpan(ed.firstChild, 1, ed.firstChild, 3); w.evs.length = 0;
	check('empty-range-ret', document.execCommand('insertHTML', false, ''), true);
	check('empty-range-dom', ed.innerHTML, 'ad');
	check('empty-range-ev', w.evs.join(' '), 'input(,null,0,0)');
	w.detach();
})();

// 10. input control
(function () {
	box.innerHTML = '<input id="inp" type="text" value="abcd">';
	var inp = document.getElementById('inp');
	inp.focus(); inp.setSelectionRange(2, 2);
	check('inp-en', document.queryCommandEnabled('insertHTML'), true);
	check('inp-ret', document.execCommand('insertHTML', false, '<b>X</b>'), true);
	check('inp-val', inp.value, 'abXcd');
})();

// 11. Re-entrancy and host removal inside input listener
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcd</div>';
	var ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 2);
	var nested = 'not-called';
	ed.addEventListener('input', function onIn() {
		ed.removeEventListener('input', onIn);
		nested = document.execCommand('insertHTML', false, '<i>Z</i>');
	});
	check('reenter-outer', document.execCommand('insertHTML', false, '<b>X</b>'), true);
	check('reenter-nested', nested, false);
	check('reenter-dom', ed.innerHTML, 'ab<b>X</b>cd');

	box.innerHTML = '<div id="ed" contenteditable="true">abcd</div>';
	ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 2);
	ed.addEventListener('input', function () { ed.remove(); });
	check('remove-ce-ret', document.execCommand('insertHTML', false, '<b>X</b>'), true);
	check('remove-ce-gone', document.getElementById('ed'), null);
})();

// 12. onerror attribute (does not run synchronously; fires async without CSP)
window.__errRan = 0;
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">ab</div>';
	var ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 1);
	check('onerror-ret', document.execCommand('insertHTML', false, '<img src="nonexistent-xyz-123.png" onerror="window.__errRan=1">'), true);
	check('onerror-sync', window.__errRan, 0);
	check('onerror-caret', caretDesc(ed), 'C:#ed@2');
})();

setTimeout(function () {
	check('script-async-ran', window.__scriptRan, 0);
	check('onerror-async', window.__errRan, 1);
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 150);
</script>
HTML

cat > "$work/csp.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>execCommand insertHTML CSP</title>
<meta http-equiv="Content-Security-Policy" content="script-src 'nonce-ok'; style-src 'none'">
<div id="ed" contenteditable="true">ab</div>
<script nonce="ok">
var failed = 0;
function check(label, got, exp) {
	if (got === exp) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got [' + got + '] expected [' + exp + ']');
		failed = 1;
	}
}
window.__cspScript = 0;
window.__cspErr = 0;
var ed = document.getElementById('ed');
ed.focus();
var s = getSelection(), r = document.createRange();
r.setStart(ed.firstChild, 1); r.collapse(true);
s.removeAllRanges(); s.addRange(r);
check('csp-ret', document.execCommand('insertHTML', false, '<b>ok</b><script>window.__cspScript=1;<\/script><img src="nonexistent-csp-123.png" onerror="window.__cspErr=1">'), true);
check('csp-sync-script', window.__cspScript, 0);
check('csp-sync-err', window.__cspErr, 0);
check('csp-bold', ed.querySelector('b') !== null && ed.querySelector('b').textContent === 'ok', true);
setTimeout(function () {
	check('csp-async-script', window.__cspScript, 0);
	check('csp-async-err', window.__cspErr, 0);
	console.log('DONE_CSP ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 150);
</script>
HTML

timeout 60 "$browser" --run --settle-ms=350 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
timeout 60 "$browser" --run --settle-ms=350 --width=400 --height=300 "$work/csp.html" > "$work/csp.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
grep -E '^(PASS|FAIL|DONE_CSP) ' "$work/csp.out"
if grep -q '^DONE PASS$' "$work/test.out" && grep -q '^DONE_CSP PASS$' "$work/csp.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
