#!/bin/sh
# Checks execCommand('delete') and execCommand('forwardDelete') along with
# queryCommandSupported and queryCommandEnabled across contenteditable hosts,
# plaintext-only hosts, input controls (text, readonly, disabled, password),
# textarea controls, re-entrancy inside input listeners, and host removal.
# Last line: browser-editing-execcommand-delete-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-execcommand-delete-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-editing-execcommand-delete.XXXXXX")}
name=browser-editing-execcommand-delete-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>execCommand delete and forwardDelete</title>
<div id="plain">abcdef</div>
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

// 1. queryCommandSupported
check('supported-delete', document.queryCommandSupported('delete'), true);
check('supported-forwardDelete', document.queryCommandSupported('forwardDelete'), true);
check('supported-case', document.queryCommandSupported('FORWARDDELETE'), true);

// 2. No focus / no selection
check('nofocus-en-del', document.queryCommandEnabled('delete'), false);
check('nofocus-en-fdel', document.queryCommandEnabled('forwardDelete'), false);
check('nofocus-exec-del', document.execCommand('delete'), false);
check('nofocus-exec-fdel', document.execCommand('forwardDelete'), false);

// 3. Non-editable selection
(function () {
	var p = document.getElementById('plain');
	setSpan(p.firstChild, 1, p.firstChild, 3);
	check('plain-en-del', document.queryCommandEnabled('delete'), false);
	check('plain-en-fdel', document.queryCommandEnabled('forwardDelete'), false);
	check('plain-exec-del', document.execCommand('delete'), false);
	check('plain-exec-fdel', document.execCommand('forwardDelete'), false);
	check('plain-text', p.textContent, 'abcdef');
})();

// 4. contenteditable mid caret
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcdef</div>';
	var ed = document.getElementById('ed');
	ed.focus();
	setCaret(ed.firstChild, 3);
	check('ce-mid-en-del', document.queryCommandEnabled('delete'), true);
	check('ce-mid-en-fdel', document.queryCommandEnabled('forwardDelete'), true);
	var w = watch(ed);
	check('ce-mid-del-ret', document.execCommand('delete'), true);
	check('ce-mid-del-dom', ed.innerHTML, 'abdef');
	check('ce-mid-del-ev', w.evs.join(' '), 'input(deleteContentBackward,null,0,0)');
	w.evs.length = 0;
	check('ce-mid-fdel-ret', document.execCommand('forwardDelete'), true);
	check('ce-mid-fdel-dom', ed.innerHTML, 'abef');
	check('ce-mid-fdel-ev', w.evs.join(' '), 'input(deleteContentForward,null,0,0)');
	w.detach();
})();

// 5. contenteditable at start / end (no-op still returns true, no input event)
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abc</div>';
	var ed = document.getElementById('ed');
	ed.focus();
	setCaret(ed.firstChild, 0);
	var w = watch(ed);
	check('ce-start-del-ret', document.execCommand('delete'), true);
	check('ce-start-del-dom', ed.innerHTML, 'abc');
	check('ce-start-del-ev', w.evs.join(' '), '');
	setCaret(ed.firstChild, 3);
	check('ce-end-fdel-ret', document.execCommand('forwardDelete'), true);
	check('ce-end-fdel-dom', ed.innerHTML, 'abc');
	check('ce-end-fdel-ev', w.evs.join(' '), '');
	w.detach();
})();

// 6. contenteditable range selection
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcdef</div>';
	var ed = document.getElementById('ed');
	ed.focus();
	setSpan(ed.firstChild, 1, ed.firstChild, 4);
	var w = watch(ed);
	check('ce-range-del-ret', document.execCommand('delete'), true);
	check('ce-range-del-dom', ed.innerHTML, 'aef');
	check('ce-range-del-ev', w.evs.join(' '), 'input(deleteContentBackward,null,0,0)');
	ed.textContent = 'abcdef';
	setSpan(ed.firstChild, 1, ed.firstChild, 4);
	w.evs.length = 0;
	check('ce-range-fdel-ret', document.execCommand('forwardDelete'), true);
	check('ce-range-fdel-dom', ed.innerHTML, 'aef');
	check('ce-range-fdel-ev', w.evs.join(' '), 'input(deleteContentForward,null,0,0)');
	w.detach();
})();

// 7. contenteditable paragraph join
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true"><p>ab</p><p>cd</p></div>';
	var ed = document.getElementById('ed');
	ed.focus();
	setCaret(ed.children[1].firstChild, 0);
	check('ce-para-del-ret', document.execCommand('delete'), true);
	check('ce-para-del-html', ed.innerHTML, '<p>abcd</p>');
})();

// 8. contenteditable focused with no selection
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcdef</div>';
	var ed = document.getElementById('ed');
	ed.focus();
	getSelection().removeAllRanges();
	check('ce-nosel-en-del', document.queryCommandEnabled('delete'), false);
	check('ce-nosel-en-fdel', document.queryCommandEnabled('forwardDelete'), false);
	check('ce-nosel-del-ret', document.execCommand('delete'), false);
	check('ce-nosel-dom', ed.innerHTML, 'abcdef');
})();

// 9. plaintext-only host
(function () {
	box.innerHTML = '<div id="ed" contenteditable="plaintext-only">abcdef</div>';
	var ed = document.getElementById('ed');
	ed.focus();
	setCaret(ed.firstChild, 3);
	var w = watch(ed);
	check('ce-plain-del-ret', document.execCommand('delete'), true);
	check('ce-plain-del-dom', ed.innerHTML, 'abdef');
	check('ce-plain-del-ev', w.evs.join(' '), 'input(deleteContentBackward,null,0,0)');
	w.detach();
})();

// 10. input text
(function () {
	box.innerHTML = '<input id="inp" type="text" value="abcdef">';
	var inp = document.getElementById('inp');
	inp.focus();
	inp.setSelectionRange(3, 3);
	check('inp-en-del', document.queryCommandEnabled('delete'), true);
	check('inp-en-fdel', document.queryCommandEnabled('forwardDelete'), true);
	var w = watch(inp);
	check('inp-del-ret', document.execCommand('delete'), true);
	check('inp-del-val', inp.value + '@' + inp.selectionStart + ',' + inp.selectionEnd, 'abdef@2,2');
	check('inp-del-ev', w.evs.join(' '), 'input(deleteContentBackward,null,0,0)');
	w.evs.length = 0;
	check('inp-fdel-ret', document.execCommand('forwardDelete'), true);
	check('inp-fdel-val', inp.value + '@' + inp.selectionStart + ',' + inp.selectionEnd, 'abef@2,2');
	check('inp-fdel-ev', w.evs.join(' '), 'input(deleteContentForward,null,0,0)');
	w.evs.length = 0;
	inp.value = 'abc'; inp.setSelectionRange(0, 0);
	check('inp-start-del-ret', document.execCommand('delete'), true);
	check('inp-start-del-ev', w.evs.join(' '), '');
	inp.setSelectionRange(3, 3);
	check('inp-end-fdel-ret', document.execCommand('forwardDelete'), true);
	check('inp-end-fdel-ev', w.evs.join(' '), '');
	inp.value = 'abcdef'; inp.setSelectionRange(1, 4);
	check('inp-range-del-ret', document.execCommand('delete'), true);
	check('inp-range-del-val', inp.value + '@' + inp.selectionStart + ',' + inp.selectionEnd, 'aef@1,1');
	check('inp-range-del-ev', w.evs.join(' '), 'input(deleteContentBackward,null,0,0)');
	w.evs.length = 0;
	inp.value = 'abcdef'; inp.setSelectionRange(1, 4);
	check('inp-range-fdel-ret', document.execCommand('forwardDelete'), true);
	check('inp-range-fdel-val', inp.value + '@' + inp.selectionStart + ',' + inp.selectionEnd, 'aef@1,1');
	check('inp-range-fdel-ev', w.evs.join(' '), 'input(deleteContentForward,null,0,0)');
	w.detach();
})();

// 11. input readonly, disabled, password
(function () {
	box.innerHTML = '<input id="ro" type="text" readonly value="abcdef"><input id="dis" type="text" disabled value="abcdef"><input id="pw" type="password" value="abcdef">';
	var ro = document.getElementById('ro');
	ro.focus(); ro.setSelectionRange(3, 3);
	check('ro-en-del', document.queryCommandEnabled('delete'), false);
	check('ro-exec-del', document.execCommand('delete'), false);
	check('ro-val', ro.value, 'abcdef');

	var pw = document.getElementById('pw');
	pw.focus(); pw.setSelectionRange(3, 3);
	check('pw-en-del', document.queryCommandEnabled('delete'), true);
	check('pw-exec-del', document.execCommand('delete'), true);
	check('pw-val', pw.value, 'abdef');
})();

// 12. textarea
(function () {
	box.innerHTML = '<textarea id="ta">ab\ncd</textarea>';
	var ta = document.getElementById('ta');
	ta.focus();
	ta.setSelectionRange(3, 3);
	check('ta-en-del', document.queryCommandEnabled('delete'), true);
	var w = watch(ta);
	check('ta-del-ret', document.execCommand('delete'), true);
	check('ta-del-val', ta.value + '@' + ta.selectionStart + ',' + ta.selectionEnd, 'abcd@2,2');
	check('ta-del-ev', w.evs.join(' '), 'input(deleteContentBackward,null,0,0)');
	w.evs.length = 0;
	check('ta-fdel-ret', document.execCommand('forwardDelete'), true);
	check('ta-fdel-val', ta.value + '@' + ta.selectionStart + ',' + ta.selectionEnd, 'abd@2,2');
	check('ta-fdel-ev', w.evs.join(' '), 'input(deleteContentForward,null,0,0)');
	w.detach();
})();

// 13. Re-entrancy inside input listener
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcdef</div>';
	var ed = document.getElementById('ed');
	ed.focus();
	setCaret(ed.firstChild, 3);
	var nested = 'not-called';
	ed.addEventListener('input', function onIn() {
		ed.removeEventListener('input', onIn);
		nested = document.execCommand('delete');
	});
	check('reenter-ce-outer', document.execCommand('delete'), true);
	check('reenter-ce-nested', nested, false);
	check('reenter-ce-dom', ed.innerHTML, 'abdef');
})();

// 14. Host removal inside input listener (contenteditable & input)
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcdef</div>';
	var ed = document.getElementById('ed');
	ed.focus();
	setCaret(ed.firstChild, 3);
	ed.addEventListener('input', function () { ed.remove(); });
	check('remove-ce-ret', document.execCommand('delete'), true);
	check('remove-ce-gone', document.getElementById('ed'), null);

	box.innerHTML = '<input id="inp" type="text" value="abcdef">';
	var inp = document.getElementById('inp');
	inp.focus();
	inp.setSelectionRange(3, 3);
	inp.addEventListener('input', function () { inp.remove(); });
	check('remove-inp-ret', document.execCommand('delete'), true);
	check('remove-inp-gone', document.getElementById('inp'), null);
})();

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
