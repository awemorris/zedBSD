#!/bin/sh
# Checks execCommand('insertText'), queryCommandSupported('insertText'), and
# queryCommandEnabled('insertText') across contenteditable hosts, plaintext-only
# hosts, link boundaries, input controls, textarea controls, maxlength,
# newlines, empty/omitted/null/undefined values, re-entrancy, and host removal.
# Last line: browser-editing-execcommand-inserttext-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-execcommand-inserttext-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-editing-execcommand-inserttext.XXXXXX")}
name=browser-editing-execcommand-inserttext-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>execCommand insertText</title>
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

// 1. queryCommandSupported & no-focus
check('supported', document.queryCommandSupported('insertText'), true);
check('supported-case', document.queryCommandSupported('INSERTTEXT'), true);
check('nofocus-en', document.queryCommandEnabled('insertText'), false);
check('nofocus-exec', document.execCommand('insertText', false, 'X'), false);

// 2. contenteditable caret and range
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcdef</div>';
	var ed = document.getElementById('ed');
	ed.focus();
	setCaret(ed.firstChild, 3);
	check('ce-caret-en', document.queryCommandEnabled('insertText'), true);
	var w = watch(ed);
	check('ce-caret-ret', document.execCommand('insertText', false, 'XY'), true);
	check('ce-caret-dom', ed.innerHTML, 'abcXYdef');
	check('ce-caret-ev', w.evs.join(' '), 'input(insertText,"XY",0,0)');
	ed.textContent = 'abcdef';
	setSpan(ed.firstChild, 1, ed.firstChild, 4);
	w.evs.length = 0;
	check('ce-range-ret', document.execCommand('insertText', false, 'Z'), true);
	check('ce-range-dom', ed.innerHTML, 'aZef');
	check('ce-range-ev', w.evs.join(' '), 'input(insertText,"Z",0,0)');
	w.detach();
})();

// 3. contenteditable empty / omitted / null / undefined
(function () {
	var cases = [
		['empty', function () { return document.execCommand('insertText', false, ''); }, 'abcd', '', 'ad', 'input(insertText,"",0,0)'],
		['omitted1', function () { return document.execCommand('insertText'); }, 'abcd', '', 'ad', 'input(insertText,"",0,0)'],
		['omitted2', function () { return document.execCommand('insertText', false); }, 'abcd', '', 'ad', 'input(insertText,"",0,0)'],
		['null', function () { return document.execCommand('insertText', false, null); }, 'abnullcd', 'input(insertText,"null",0,0)', 'anulld', 'input(insertText,"null",0,0)'],
		['undef', function () { return document.execCommand('insertText', false, undefined); }, 'abcd', '', 'ad', 'input(insertText,"",0,0)']
	];
	for (var i = 0; i < cases.length; i++) {
		var c = cases[i];
		box.innerHTML = '<div id="ed" contenteditable="true">abcd</div>';
		var ed = document.getElementById('ed');
		ed.focus();
		setCaret(ed.firstChild, 2);
		var w = watch(ed);
		check('ce-caret-' + c[0] + '-ret', c[1](), true);
		check('ce-caret-' + c[0] + '-dom', ed.innerHTML, c[2]);
		check('ce-caret-' + c[0] + '-ev', w.evs.join(' '), c[3]);
		ed.textContent = 'abcd';
		setSpan(ed.firstChild, 1, ed.firstChild, 3);
		w.evs.length = 0;
		check('ce-range-' + c[0] + '-ret', c[1](), true);
		check('ce-range-' + c[0] + '-dom', ed.innerHTML, c[4]);
		check('ce-range-' + c[0] + '-ev', w.evs.join(' '), c[5]);
		w.detach();
	}
})();

// 4. contenteditable newlines (LF, CRLF, bare LF, multi-line, plaintext-only)
(function () {
	var cases = [
		['nl-mid', 'true', 'X\nY', 'abX<div>Ycd</div>', 'input(insertText,"X",0,0) input(insertText,null,0,0) input(insertText,"Y",0,0)'],
		['crlf-mid', 'true', 'X\r\nY', 'abX<div>Ycd</div>', 'input(insertText,"X",0,0) input(insertText,null,0,0) input(insertText,"Y",0,0)'],
		['nl-only', 'true', '\n', 'ab<div>cd</div>', 'input(insertText,null,0,0)'],
		['nl-multi', 'true', 'A\nB\nC', 'abA<div>B</div><div>Ccd</div>', 'input(insertText,"A",0,0) input(insertText,null,0,0) input(insertText,"B",0,0) input(insertText,null,0,0) input(insertText,"C",0,0)'],
		['plain-nl', 'plaintext-only', 'X\nY', 'abX\nYcd', 'input(insertText,"X",0,0) input(insertText,null,0,0) input(insertText,"Y",0,0)']
	];
	for (var i = 0; i < cases.length; i++) {
		var c = cases[i];
		box.innerHTML = '<div id="ed" contenteditable="' + c[1] + '">abcd</div>';
		var ed = document.getElementById('ed');
		ed.focus();
		setCaret(ed.firstChild, 2);
		var w = watch(ed);
		check('ce-' + c[0] + '-ret', document.execCommand('insertText', false, c[2]), true);
		check('ce-' + c[0] + '-dom', ed.innerHTML, c[3]);
		check('ce-' + c[0] + '-ev', w.evs.join(' '), c[4]);
		w.detach();
	}
})();

// 5. contenteditable link edges
(function () {
	var cases = [
		['a-start', '<a href="#x">mid</a>', function (ed) { setCaret(ed.firstChild.firstChild, 0); }, 'X<a href="#x">mid</a>'],
		['a-end', '<a href="#x">mid</a>', function (ed) { setCaret(ed.firstChild.firstChild, 3); }, '<a href="#x">mid</a>X'],
		['a-wrap-end', 'pre<a href="#x">mid</a>post', function (ed) { setCaret(ed.querySelector('a').firstChild, 3); }, 'pre<a href="#x">mid</a>Xpost'],
		['a-fullsel', '<a href="#x">mid</a>', function (ed) { setSpan(ed.firstChild.firstChild, 0, ed.firstChild.firstChild, 3); }, 'X'],
		['b-end', '<b>mid</b>', function (ed) { setCaret(ed.firstChild.firstChild, 3); }, '<b>midX</b>']
	];
	for (var i = 0; i < cases.length; i++) {
		var c = cases[i];
		box.innerHTML = '<div id="ed" contenteditable="true">' + c[1] + '</div>';
		var ed = document.getElementById('ed');
		ed.focus();
		c[2](ed);
		check('ce-link-' + c[0] + '-ret', document.execCommand('insertText', false, 'X'), true);
		check('ce-link-' + c[0] + '-dom', ed.innerHTML, c[3]);
	}
})();

// 6. input text: caret, empty/omitted/null, range, newlines, maxlength, readonly, password
(function () {
	box.innerHTML = '<input id="c" type="text" value="abcd">';
	var c = document.getElementById('c');
	c.focus(); c.setSelectionRange(2, 2);
	var w = watch(c);
	check('inp-caret-ret', document.execCommand('insertText', false, 'XY'), true);
	check('inp-caret-val', c.value + '@' + c.selectionStart + ',' + c.selectionEnd, 'abXYcd@4,4');
	check('inp-caret-ev', w.evs.join(' '), 'input(insertText,"XY",0,0)');

	c.value = 'abcd'; c.setSelectionRange(2, 2); w.evs.length = 0;
	check('inp-caret-empty-ret', document.execCommand('insertText', false, ''), true);
	check('inp-caret-empty-ev', w.evs.join(' '), '');

	c.value = 'abcd'; c.setSelectionRange(2, 2); w.evs.length = 0;
	check('inp-caret-null-ret', document.execCommand('insertText', false, null), true);
	check('inp-caret-null-val', c.value + '@' + c.selectionStart + ',' + c.selectionEnd, 'abnullcd@6,6');
	check('inp-caret-null-ev', w.evs.join(' '), 'input(insertText,"null",0,0)');

	c.value = 'abcd'; c.setSelectionRange(2, 2); w.evs.length = 0;
	check('inp-nl-ret', document.execCommand('insertText', false, 'X\nY'), true);
	check('inp-nl-val', c.value + '@' + c.selectionStart + ',' + c.selectionEnd, 'abX Ycd@5,5');
	check('inp-nl-ev', w.evs.join(' '), 'input(insertText,"X Y",0,0)');

	c.value = 'abcd'; c.setSelectionRange(2, 2); w.evs.length = 0;
	check('inp-crlf-ret', document.execCommand('insertText', false, 'X\r\nY'), true);
	check('inp-crlf-val', c.value + '@' + c.selectionStart + ',' + c.selectionEnd, 'abX Ycd@5,5');

	c.value = 'abcd'; c.setSelectionRange(1, 3); w.evs.length = 0;
	check('inp-range-empty-ret', document.execCommand('insertText', false, ''), true);
	check('inp-range-empty-val', c.value + '@' + c.selectionStart + ',' + c.selectionEnd, 'ad@1,1');
	check('inp-range-empty-ev', w.evs.join(' '), 'input(insertText,"",0,0)');
	w.detach();

	box.innerHTML = '<input id="c" type="text" maxlength="5" value="abc">';
	c = document.getElementById('c'); c.focus(); c.setSelectionRange(2, 2);
	w = watch(c);
	check('inp-maxlen-ret', document.execCommand('insertText', false, '1234'), true);
	check('inp-maxlen-val', c.value + '@' + c.selectionStart + ',' + c.selectionEnd, 'ab12c@4,4');
	check('inp-maxlen-ev', w.evs.join(' '), 'input(insertText,"12",0,0)');
	c.value = 'abcde'; c.setSelectionRange(2, 2); w.evs.length = 0;
	check('inp-maxlen-full-ret', document.execCommand('insertText', false, '12'), true);
	check('inp-maxlen-full-val', c.value + '@' + c.selectionStart + ',' + c.selectionEnd, 'abcde@2,2');
	check('inp-maxlen-full-ev', w.evs.join(' '), '');
	w.detach();

	box.innerHTML = '<input id="ro" readonly value="abc"><input id="pw" type="password" value="abc">';
	var ro = document.getElementById('ro'); ro.focus(); ro.setSelectionRange(1, 1);
	check('ro-en', document.queryCommandEnabled('insertText'), false);
	check('ro-ret', document.execCommand('insertText', false, 'X'), false);
	check('ro-val', ro.value, 'abc');
	var pw = document.getElementById('pw'); pw.focus(); pw.setSelectionRange(1, 1);
	check('pw-en', document.queryCommandEnabled('insertText'), true);
	check('pw-ret', document.execCommand('insertText', false, 'X'), true);
	check('pw-val', pw.value, 'aXbc');
})();

// 7. textarea: caret, newlines, range-empty, maxlength
(function () {
	box.innerHTML = '<textarea id="ta">abcd</textarea>';
	var ta = document.getElementById('ta');
	ta.focus(); ta.setSelectionRange(2, 2);
	var w = watch(ta);
	check('ta-nl-ret', document.execCommand('insertText', false, 'X\nY'), true);
	check('ta-nl-val', JSON.stringify(ta.value) + '@' + ta.selectionStart + ',' + ta.selectionEnd, '"abX\\nYcd"@5,5');
	check('ta-nl-ev', w.evs.join(' '), 'input(insertText,"X",0,0) input(insertText,null,0,0) input(insertText,"Y",0,0)');

	ta.value = 'abcd'; ta.setSelectionRange(2, 2); w.evs.length = 0;
	check('ta-crlf-ret', document.execCommand('insertText', false, 'X\r\nY'), true);
	check('ta-crlf-val', JSON.stringify(ta.value) + '@' + ta.selectionStart + ',' + ta.selectionEnd, '"abX\\nYcd"@5,5');
	check('ta-crlf-ev', w.evs.join(' '), 'input(insertText,"X",0,0) input(insertText,null,0,0) input(insertText,"Y",0,0)');

	ta.value = 'abcd'; ta.setSelectionRange(1, 3); w.evs.length = 0;
	check('ta-range-empty-ret', document.execCommand('insertText', false, ''), true);
	check('ta-range-empty-val', ta.value + '@' + ta.selectionStart + ',' + ta.selectionEnd, 'ad@1,1');
	check('ta-range-empty-ev', w.evs.join(' '), 'input(insertText,"",0,0)');
	w.detach();

	box.innerHTML = '<textarea id="ta" maxlength="5">abc</textarea>';
	ta = document.getElementById('ta'); ta.focus(); ta.setSelectionRange(2, 2);
	w = watch(ta);
	check('ta-maxlen-ret', document.execCommand('insertText', false, '1234'), true);
	check('ta-maxlen-val', ta.value + '@' + ta.selectionStart + ',' + ta.selectionEnd, 'ab12c@4,4');
	check('ta-maxlen-ev', w.evs.join(' '), 'input(insertText,"12",0,0)');
	w.detach();
})();

// 8. Re-entrancy and host removal inside input listener
(function () {
	box.innerHTML = '<div id="ed" contenteditable="true">abcd</div>';
	var ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 2);
	var nested = 'not-called';
	ed.addEventListener('input', function onIn() {
		ed.removeEventListener('input', onIn);
		nested = document.execCommand('insertText', false, 'Z');
	});
	check('reenter-outer', document.execCommand('insertText', false, 'X'), true);
	check('reenter-nested', nested, false);
	check('reenter-dom', ed.innerHTML, 'abXcd');

	box.innerHTML = '<div id="ed" contenteditable="true">abcd</div>';
	ed = document.getElementById('ed');
	ed.focus(); setCaret(ed.firstChild, 2);
	ed.addEventListener('input', function () { ed.remove(); });
	check('remove-ce-multi-ret', document.execCommand('insertText', false, 'A\nB'), true);
	check('remove-ce-multi-gone', document.getElementById('ed'), null);

	box.innerHTML = '<textarea id="ta">abcd</textarea>';
	var ta = document.getElementById('ta');
	ta.focus(); ta.setSelectionRange(2, 2);
	ta.addEventListener('input', function () { ta.remove(); });
	check('remove-ta-multi-ret', document.execCommand('insertText', false, 'A\nB'), true);
	check('remove-ta-multi-gone', document.getElementById('ta'), null);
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
