#!/bin/sh
# Checks that the arrow keys, Home and End move and extend the selection of a
# contenteditable inside a same-origin iframe (one nested in another, and one
# whose document is scrolled), at one and at two device pixels a CSS pixel,
# as they do in the page's own document, and that Selection.modify() and the
# rectangles of a Range measure the iframe's text at its own scroll.
# Last line: browser-iframe-editing-keys-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-editing-keys-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-iframe-editing-keys}
name=browser-iframe-editing-keys-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The document edited: two lines and a text in an inline element, after a space that scrolls when the page's address asks for it.
cat > "$work/inner.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>edited</title>
<style>body { margin: 0; font: 16px/20px sans-serif } #ed { width: 200px }</style>
<div id="above"></div>
<div id="ed" contenteditable>hello <b id="b">brave</b><br>new world</div>
<div id="below"></div>
<script>
var ed = document.getElementById('ed'), first = ed.firstChild, bold = document.getElementById('b').firstChild, last = ed.lastChild;
var names = new Map([[first, 'first'], [bold, 'bold'], [last, 'last']]), sel = getSelection();
function place(node, offset) { return (names.get(node) || (node ? node.nodeName : 'none')) + ':' + offset; }
function say(what) { console.log(what + ' ' + place(sel.anchorNode, sel.anchorOffset) + ' ' + place(sel.focusNode, sel.focusOffset) + ' [' + sel + ']'); }
function rects(what) {
	var box = ed.getBoundingClientRect(), range = document.createRange(), part, caret;
	range.setStart(last, 2);
	range.setEnd(last, 5);
	part = range.getBoundingClientRect();
	range.collapse(true);
	caret = range.getBoundingClientRect();
	console.log(what + ' line ' + (part.top >= box.top + 20 && part.bottom <= box.top + 40) + ' part ' +
	    (part.left > box.left && part.width > 0 && part.width < 60) + ' caret ' + (caret.width === 0 && caret.left === part.left && caret.top === part.top));
}
if (location.search === '?scrolled') {
	document.getElementById('above').style.height = '500px';
	document.getElementById('below').style.height = '900px';
	scrollTo(0, 450);
	console.log('scrolled ' + scrollY + ' ' + ed.getBoundingClientRect().top);
}
rects('rects');
sel.collapse(first, 1);
sel.modify('move', 'forward', 'word');
say('word');
sel.modify('extend', 'forward', 'lineboundary');
say('line');
sel.modify('move', 'forward', 'character');
sel.modify('move', 'forward', 'character');
say('next');
ed.focus();
sel.collapse(first, 2);
say('start');
addEventListener('keydown', function (e) {
	setTimeout(function () { say((e.shiftKey ? 'shift+' : '') + e.key); }, 0);
});
</script>
HTML
cat > "$work/frame.html" <<'HTML'
<!DOCTYPE html><title>frame</title><body style="margin:0"><div style="height:60px"></div><iframe src="inner.html" style="width:300px;height:200px"></iframe>
HTML
cat > "$work/scrolled.html" <<'HTML'
<!DOCTYPE html><title>scrolled frame</title><body style="margin:0"><div style="height:60px"></div><iframe src="inner.html?scrolled" style="width:300px;height:200px"></iframe>
HTML
cat > "$work/nested.html" <<'HTML'
<!DOCTYPE html><title>nested frame</title><body style="margin:0"><iframe src="frame.html" style="width:400px;height:300px"></iframe>
HTML

cat > "$work/expected" <<'TEXT'
rects line true part true caret true
word first:5 first:5 []
line first:5 bold:5 [ brave]
next last:0 last:0 []
start first:2 first:2 []
ArrowRight first:3 first:3 []
shift+ArrowRight first:3 first:4 [l]
shift+ArrowRight first:3 first:5 [lo]
End bold:5 bold:5 []
ArrowRight last:0 last:0 []
shift+End last:0 last:9 [new world]
ArrowLeft last:0 last:0 []
ArrowLeft bold:5 bold:5 []
shift+ArrowLeft bold:5 bold:4 [e]
Home first:0 first:0 []
TEXT
keys=ArrowRight,shift+ArrowRight,shift+ArrowRight,End,ArrowRight,shift+End,ArrowLeft,ArrowLeft,shift+ArrowLeft,Home

# Runs a page at a scale and compares what it says (a line before the rest for the scrolled one) with what is expected.
failed=0
check() {
	label=$1-$2
	timeout 60 "$browser" --run --settle-ms=300 --width=480 --height=360 --device-scale="$2" --key="$keys" "$work/$1.html" > "$work/$label.out" 2>&1 ||
		{ echo "FAIL $label (exit)"; failed=1; }
	{ [ "$1" != scrolled ] || echo 'scrolled 450 50'; cat "$work/expected"; } > "$work/$label.expected"
	if diff "$work/$label.expected" "$work/$label.out"; then echo "PASS $label"; else echo "FAIL $label"; failed=1; fi
}
for page in inner frame scrolled nested; do
	check "$page" 1
	check "$page" 2
done

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
