#!/bin/sh
# Checks execCommand's formatting, paragraph and line break commands (bold,
# italic, underline, strikeThrough, insertParagraph, insertLineBreak,
# defaultParagraphSeparator) and queryCommandState, queryCommandIndeterm and
# queryCommandValue, in editing hosts, text controls and documents with
# nothing to edit.  Build the browser first; this script does not.
# Last line: browser-editing-execcommand-format-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-execcommand-format-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-editing-execcommand-format.XXXXXX")}
name=browser-editing-execcommand-format-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>execCommand formatting</title>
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
	return { take: function () { var s = evs.join(' '); evs.length = 0; return s; } };
}
function run(c, v) { return arguments.length < 2 ? document.execCommand(c) : document.execCommand(c, false, v); }
function q(c) {
	return document.queryCommandState(c) + ',' + document.queryCommandIndeterm(c) + ',' +
	    JSON.stringify(document.queryCommandValue(c)) + ',' + document.queryCommandEnabled(c);
}
// An editing host of the content given, in which [ and ] mark a selection and | a caret; it has the focus.
function host(html, editable) {
	box.innerHTML = '<div id="ed" contenteditable="' + (editable || 'true') + '">' + html + '</div>';
	var ed = document.getElementById('ed');
	ed.focus();
	var w = document.createTreeWalker(ed, 4), n, list = [], a = null, b = null, i;
	while ((n = w.nextNode())) list.push(n);
	list.forEach(function (n) {
		if ((i = n.data.indexOf('|')) >= 0) { n.deleteData(i, 1); a = b = [n, i]; }
		if ((i = n.data.indexOf('[')) >= 0) { n.deleteData(i, 1); a = [n, i]; }
		if ((i = n.data.indexOf(']')) >= 0) { n.deleteData(i, 1); b = [n, i]; }
	});
	getSelection().setBaseAndExtent(a[0], a[1], b[0], b[1]);
	return ed;
}

check('supported', ['bold', 'italic', 'underline', 'strikeThrough', 'insertParagraph', 'insertLineBreak', 'defaultParagraphSeparator']
    .map(function (c) { return document.queryCommandSupported(c); }).join(), 'true,true,true,true,true,true,true');

// 1. Formatting a selection.
(function () {
	var ed = host('<p>a[bc]d</p>'), w = watch(ed);
	check('off', q('bold'), 'false,false,"false",true');
	check('bold-ret', run('bold'), true);
	check('bold-dom', ed.innerHTML, '<p>a<b>bc</b>d</p>');
	check('bold-ev', w.take(), 'input(formatBold,null,0,0)');
	check('on', q('BOLD'), 'true,false,"true",true');
	check('more-ret', [run('italic'), run('underline'), run('strikeThrough')].join(), 'true,true,true');
	check('more-dom', ed.innerHTML, '<p>a<b><i><u><strike>bc</strike></u></i></b>d</p>');
	check('strike-on', q('strikeThrough'), 'true,false,"true",true');
	check('more-ev', w.take(), 'input(formatItalic,null,0,0) input(formatUnderline,null,0,0) input(formatStrikeThrough,null,0,0)');

	ed = host('<p>a<strike>b[c]d</strike>e</p>');
	check('strike-off-ret', run('strikeThrough'), true);
	check('strike-off-dom', ed.innerHTML, '<p>a<strike>b</strike>c<strike>d</strike>e</p>');

	ed = host('<p>a[b<b>c</b>d]e</p>');
	check('mixed', q('bold'), 'false,true,"false",true');
	check('mixed-ret', run('bold'), true);
	check('mixed-dom', ed.innerHTML, '<p>a<b>bcd</b>e</p>');

	ed = host('<h1>a[bc]d</h1>');
	check('heading', q('bold'), 'true,false,"true",true');

	ed = host('<p>a[bc]d</p>');
	check('undo-bold-ret', run('bold'), true);
	check('undo-ret', run('undo'), true);
	check('undo-dom', ed.innerHTML, '<p>abcd</p>');
	check('redo-ret', run('redo'), true);
	check('redo-dom', ed.innerHTML, '<p>a<b>bc</b>d</p>');
})();

// 2. A format held at a caret.
(function () {
	var ed = host('<p>a|b</p>'), w = watch(ed);
	check('held-ret', run('bold'), true);
	check('held-dom', ed.innerHTML, '<p>ab</p>');
	check('held-ev', w.take(), '');
	check('held-on', q('bold'), 'true,false,"true",true');
	check('held-type-ret', run('insertText', 'x'), true);
	check('held-type-dom', ed.innerHTML, '<p>a<b>x</b>b</p>');
	check('held-again-ret', run('bold'), true);
	check('held-off', q('bold'), 'false,false,"false",true');
	check('held-off-type-ret', run('insertText', 'z'), true);
	check('held-off-type-dom', ed.innerHTML, '<p>a<b>x</b>zb</p>');
})();

// 3. Paragraphs and line breaks in a host.
(function () {
	var ed = host('<p>ab|cd</p>'), w = watch(ed);
	check('para-ret', run('insertParagraph'), true);
	check('para-dom', ed.innerHTML, '<p>ab</p><p>cd</p>');
	check('para-ev', w.take(), 'input(insertParagraph,null,0,0)');

	ed = host('<p>a[b]c</p>');
	check('para-range-ret', run('insertParagraph'), true);
	check('para-range-dom', ed.innerHTML, '<p>a</p><p>c</p>');

	ed = host('<p>a[b]c</p>');
	w = watch(ed);
	check('break-ret', run('insertLineBreak'), true);
	check('break-dom', ed.innerHTML, '<p>a<br>c</p>');
	check('break-ev', w.take(), 'input(insertLineBreak,null,0,0)');

	ed = host('<p>ab|</p>');
	check('break-end-ret', run('insertLineBreak'), true);
	check('break-end-dom', ed.innerHTML, '<p>ab<br><br></p>');
	check('break-end-type-ret', run('insertText', 'x'), true);
	check('break-end-type-dom', ed.innerHTML, '<p>ab<br>x</p>');

	ed = host('a|b');
	w = watch(ed);
	check('separator-ret', run('defaultParagraphSeparator', 'P'), true);
	check('separator-ev', w.take(), '');
	check('separator-value', document.queryCommandValue('defaultParagraphSeparator'), 'p');
	check('separator-para-ret', run('insertParagraph'), true);
	check('separator-para-dom', ed.innerHTML, 'a<p>b</p>');
	check('separator-back-ret', run('defaultParagraphSeparator', 'div'), true);
	check('separator-back', document.queryCommandValue('defaultParagraphSeparator'), 'div');

	ed = host('<p>a|b</p>');
	check('break-queries', [q('insertParagraph'), q('insertLineBreak'), q('delete')].join(' '),
	    'false,false,"",true false,false,"",true false,false,"",true');
})();

// 4. Text controls.
(function () {
	box.innerHTML = '<textarea id="ta">abcd</textarea>';
	var ta = document.getElementById('ta'), w;
	ta.focus();
	ta.setSelectionRange(1, 2);
	w = watch(ta);
	check('ta-bold-query', q('bold'), 'false,false,"false",false');
	check('ta-bold-ret', run('bold'), false);
	check('ta-para-ret', run('insertParagraph'), true);
	check('ta-para-val', JSON.stringify(ta.value) + '@' + ta.selectionStart + ',' + ta.selectionEnd, '"a\\ncd"@2,2');
	check('ta-para-ev', w.take(), 'input(insertParagraph,null,0,0)');
	check('ta-break-ret', run('insertLineBreak'), true);
	check('ta-break-val', JSON.stringify(ta.value) + '@' + ta.selectionStart + ',' + ta.selectionEnd, '"a\\n\\ncd"@3,3');
	check('ta-break-ev', w.take(), 'input(insertLineBreak,null,0,0)');

	box.innerHTML = '<input id="in" value="abcd">';
	var field = document.getElementById('in');
	field.focus();
	field.setSelectionRange(1, 2);
	w = watch(field);
	check('in-ret', [run('insertParagraph'), run('insertLineBreak')].join(), 'true,true');
	check('in-val', field.value + '@' + field.selectionStart + ',' + field.selectionEnd, 'abcd@1,2');
	check('in-ev', w.take(), '');

	['<textarea id="ro" readonly>abcd</textarea>', '<input id="ro" readonly value="abcd">'].forEach(function (html, i) {
		box.innerHTML = html;
		var ro = document.getElementById('ro');
		ro.focus();
		ro.setSelectionRange(1, 1);
		check('ro-query-' + i, q('insertParagraph'), 'false,false,"",false');
		check('ro-ret-' + i, run('insertParagraph'), false);
		check('ro-val-' + i, ro.value, 'abcd');
	});
})();

// 5. Nothing to edit, other values, other documents and the functions themselves.
(function () {
	box.innerHTML = '';
	getSelection().removeAllRanges();
	document.body.focus();
	if (document.activeElement) document.activeElement.blur();
	check('none', q('bold'), 'false,false,"false",false');
	check('none-separator', q('defaultParagraphSeparator'), 'false,false,"div",true');
	check('none-ret', run('bold'), false);
	check('separator-other-ret', [run('defaultParagraphSeparator', 'span'), run('defaultParagraphSeparator')].join(), 'true,true');
	check('separator-other-value', document.queryCommandValue('defaultParagraphSeparator'), 'div');

	box.innerHTML = '<div><b id="fixed">abc</b></div>';
	var text = document.getElementById('fixed').firstChild;
	getSelection().setBaseAndExtent(text, 0, text, 3);
	check('not-editable', q('bold'), 'false,false,"false",false');

	var ed = host('a[b]c', 'plaintext-only'), w = watch(ed);
	check('plain-enabled', document.queryCommandEnabled('bold'), false);
	check('plain-ret', run('bold'), false);
	check('plain-dom', ed.innerHTML, 'abc');
	check('plain-para-ret', run('insertParagraph'), true);
	check('plain-para-text', JSON.stringify(ed.textContent), '"a\\nc"');
	check('plain-para-ev', w.take(), 'input(insertLineBreak,null,0,0)');

	ed = host('<p>a[bc]d</p>');
	var nested = 'not-called', asked = 'not-called';
	ed.addEventListener('input', function on() {
		ed.removeEventListener('input', on);
		nested = run('italic');
		asked = q('bold');
	});
	check('nested-outer', run('bold'), true);
	check('nested-inner', nested, false);
	check('nested-query', asked, 'true,false,"true",true');

	var other = document.implementation.createHTMLDocument('');
	check('other-state', other.queryCommandState('bold'), false);
	check('other-value', other.queryCommandValue('bold'), '');
	check('other-ret', other.execCommand('bold'), false);

	check('unknown', [q('nosuch'), q('styleWithCSS')].join(' '), 'false,false,"",false false,false,"",false');
	check('unknown-supported', document.queryCommandSupported('styleWithCSS'), false);

	['queryCommandState', 'queryCommandIndeterm', 'queryCommandValue'].forEach(function (name) {
		var got = 'no error';
		try { document[name](); } catch (e) { got = (e instanceof TypeError) + ' ' + e.message; }
		check('no-argument-' + name, got, "true Failed to execute '" + name + "' on 'Document': 1 argument required, but only 0 present.");
		check('shape-' + name, Document.prototype[name].length + ' ' + Document.prototype[name].name, '1 ' + name);
	});
})();

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE|Uncaught) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
