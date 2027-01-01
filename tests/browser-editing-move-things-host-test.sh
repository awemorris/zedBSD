#!/bin/sh
# Checks the keys that move the caret of a contenteditable beside what stands in
# a line as one thing (a picture, a field, an element not edited): the arrows,
# Home, End and Control with Home and End stop before and after it, also where
# it is alone in its line, and Shift selects it; a tall one is on the line of the
# text beside it, and one that draws nothing is passed over.
# Last line: browser-editing-move-things-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-move-things-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-editing-move-things}
name=browser-editing-move-things-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# I, K and F in the markup and in what is told stand for a picture, an element not edited and a field; "|" in the markup
# is the caret, and in what is told the caret, or "{" and "}" the ends of the selection.
cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>editing move things</title>
<style>body { margin: 0; font: 16px/20px monospace } img { width: 20px; height: 20px } .tall { height: 100px } .none { display: none }</style>
<div id="h" contenteditable></div>
<script>
var h = document.getElementById('h'), sel = getSelection();
var things = { 'I': '<img>', 'T': '<img class="tall">', 'N': '<img class="none">', 'K': '<span contenteditable="false">@jo</span>', 'F': '<input size="3">' };
var contents = {
	'alone': '<p>ab|</p><p>I</p><p>cd</p>',
	'column': '<p>|ab</p><p>I</p><p>cd</p>',
	'last': '<p>ab|</p><p>I</p>',
	'first': '<p>I</p><p>ab|</p>',
	'front': '<p>Iab|</p>',
	'back': '<p>|abI</p><p>cd</p>',
	'middle': '<p>ab|Icd</p>',
	'two': '<p>II|</p>',
	'break': '<p>ab|</p><p>I<br></p><p>cd</p>',
	'tall': '<p>|abTcd</p><p>ef</p>',
	'none': '<p>a|bNcd</p>',
	'chip': '<p>z</p><p>K hi|</p>',
	'chip-back': '<p>|hi K</p><p>cd</p>',
	'field': '<p>ab|Fcd</p>',
	'bare': '|abI<p>cd</p>',
	'word': '<p>I ab|</p>'
};
// Puts the markup in the host, and the caret at its mark.
function begin(markup) {
	var walker, text;
	h.innerHTML = markup.replace(/[ITNKF]/g, function (c) { return things[c]; });
	h.focus();
	walker = document.createTreeWalker(h, NodeFilter.SHOW_TEXT);
	while ((text = walker.nextNode()) && text.data.indexOf('|') < 0);
	var at = text.data.indexOf('|'), parent = text.parentNode, before = Array.prototype.indexOf.call(parent.childNodes, text);
	text.deleteData(at, 1);
	if (text.length) { sel.collapse(text, at); return; }
	text.remove();
	sel.collapse(parent, before);
}
// The host's content in short, with the ends of the selection in it.
function told(node) {
	var out = '', i, name;
	function mark(n, o) {
		if (sel.isCollapsed) return sel.focusNode === n && sel.focusOffset === o ? '|' : '';
		return (sel.anchorNode === n && sel.anchorOffset === o ? '{' : '') + (sel.focusNode === n && sel.focusOffset === o ? '}' : '');
	}
	if (node.nodeType === 3) {
		for (i = 0; i <= node.length; i++) out += mark(node, i) + (node.data[i] || '');
		return out;
	}
	name = node.nodeName.toLowerCase();
	if (name === 'img') return node.className === 'tall' ? 'T' : node.className === 'none' ? 'N' : 'I';
	if (name === 'input') return 'F';
	if (name === 'span') return 'K';
	if (name === 'br') return '<br>';
	for (i = 0; i <= node.childNodes.length; i++) out += mark(node, i) + (i < node.childNodes.length ? told(node.childNodes[i]) : '');
	return node === h ? out : '<' + name + '>' + out + '</' + name + '>';
}
begin(contents[location.search.slice(1)]);
addEventListener('keydown', function (e) {
	setTimeout(function () {
		console.log((e.ctrlKey ? 'ctrl+' : '') + (e.shiftKey ? 'shift+' : '') + e.key + ' ' + told(h));
	}, 0);
});
</script>
HTML

cat > "$work/alone.expected" <<'TEXT'
ArrowRight <p>ab</p><p>|I</p><p>cd</p>
ArrowRight <p>ab</p><p>I|</p><p>cd</p>
ArrowRight <p>ab</p><p>I</p><p>|cd</p>
ArrowLeft <p>ab</p><p>I|</p><p>cd</p>
Home <p>ab</p><p>|I</p><p>cd</p>
End <p>ab</p><p>I|</p><p>cd</p>
x <p>ab</p><p>Ix|</p><p>cd</p>
TEXT
cat > "$work/column.expected" <<'TEXT'
ArrowDown <p>ab</p><p>|I</p><p>cd</p>
ArrowDown <p>ab</p><p>I</p><p>|cd</p>
ArrowUp <p>ab</p><p>|I</p><p>cd</p>
ArrowUp <p>|ab</p><p>I</p><p>cd</p>
TEXT
cat > "$work/last.expected" <<'TEXT'
ctrl+End <p>ab</p><p>I|</p>
Enter <p>ab</p><p>I</p><p>|<br></p>
x <p>ab</p><p>I</p><p>x|</p>
TEXT
cat > "$work/first.expected" <<'TEXT'
ctrl+Home <p>|I</p><p>ab</p>
Enter <p><br></p><p>|I</p><p>ab</p>
TEXT
cat > "$work/front.expected" <<'TEXT'
Home <p>|Iab</p>
x <p>x|Iab</p>
TEXT
cat > "$work/back.expected" <<'TEXT'
End <p>abI|</p><p>cd</p>
Enter <p>abI</p><p>|<br></p><p>cd</p>
TEXT
cat > "$work/middle.expected" <<'TEXT'
shift+ArrowRight <p>ab{I}cd</p>
Backspace <p>ab|cd</p>
TEXT
cat > "$work/two.expected" <<'TEXT'
ArrowLeft <p>I|I</p>
ArrowLeft <p>|II</p>
ArrowRight <p>I|I</p>
x <p>Ix|I</p>
TEXT
cat > "$work/break.expected" <<'TEXT'
ArrowRight <p>ab</p><p>|I<br></p><p>cd</p>
ArrowRight <p>ab</p><p>I|<br></p><p>cd</p>
ArrowRight <p>ab</p><p>I<br></p><p>|cd</p>
TEXT
cat > "$work/tall.expected" <<'TEXT'
End <p>abTcd|</p><p>ef</p>
Home <p>|abTcd</p><p>ef</p>
ArrowDown <p>abTcd</p><p>|ef</p>
ArrowUp <p>|abTcd</p><p>ef</p>
TEXT
cat > "$work/none.expected" <<'TEXT'
ArrowRight <p>ab|Ncd</p>
ArrowRight <p>abNc|d</p>
TEXT
cat > "$work/chip.expected" <<'TEXT'
Home <p>z</p><p>|K hi</p>
ArrowRight <p>z</p><p>K| hi</p>
ArrowLeft <p>z</p><p>|K hi</p>
ArrowLeft <p>z|</p><p>K hi</p>
TEXT
cat > "$work/chip-back.expected" <<'TEXT'
End <p>hi K|</p><p>cd</p>
x <p>hi Kx|</p><p>cd</p>
TEXT
cat > "$work/field.expected" <<'TEXT'
ArrowRight <p>abF|cd</p>
ArrowRight <p>abFc|d</p>
TEXT
cat > "$work/bare.expected" <<'TEXT'
End abI|<p>cd</p>
ArrowRight abI<p>|cd</p>
ArrowLeft abI|<p>cd</p>
x abIx|<p>cd</p>
TEXT
cat > "$work/word.expected" <<'TEXT'
ctrl+ArrowLeft <p>I |ab</p>
ctrl+ArrowLeft <p>|I ab</p>
TEXT

# Runs the page from each of its begins with the keys its expected lines name, and compares.
failed=0
for label in alone column last first front back middle two break tall none chip chip-back field bare word; do
	keys=$(sed 's/ .*//' "$work/$label.expected" | paste -sd , -)
	timeout 60 "$browser" --run --settle-ms=300 --width=480 --height=360 --key="$keys" "$work/test.html?$label" > "$work/$label.out" 2>&1 ||
		{ echo "FAIL $label (exit)"; failed=1; }
	if diff "$work/$label.expected" "$work/$label.out"; then echo "PASS $label"; else echo "FAIL $label"; failed=1; fi
done

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
