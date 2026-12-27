#!/bin/sh
# Checks that the caret of a contenteditable stays in view as it moves and as
# text is typed: the document scrolls, a host that scrolls what it holds
# scrolls, and the document an iframe is in scrolls; a caret already in view
# moves nothing, and a host fixed to the viewport moves nothing of the
# document.  Under a transform that scales, what is in view is told by where
# the line is drawn.  The lines are 20 pixels in a view 360 high.
# Last line: browser-editing-reveal-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-reveal-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-editing-reveal}
name=browser-editing-reveal-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The helpers the pages share: forty lines, the caret's place in the view, and whether a scroll has left the top (a few
# pixels of leading do not count).
cat > "$work/common.js" <<'JS'
function lines(open, close) {
	var text = '', index;
	for (index = 1; index <= 40; index++)
		text += open + 'line ' + index + close;
	return text;
}
function caretBox() {
	var sel = getSelection(), range = document.createRange(), box, node = sel.focusNode;
	range.setStart(node, sel.focusOffset);
	range.collapse(true);
	box = range.getBoundingClientRect();
	/*
	 * An empty line has no rectangle of its own.  Its element's is the line box, in which the text (16 pixels in a line
	 * of 20) lies 2 pixels in from the top and the bottom.
	 */
	if (!box.height) {
		if (node.nodeType !== 1)
			node = node.parentNode;
		box = node.getBoundingClientRect();
		return { top: box.top + 2, bottom: box.bottom - 2 };
	}
	return box;
}
function moved(value) { return value < 4 ? '0' : '+'; }
function onKey(say) {
	addEventListener('keydown', function (e) {
		setTimeout(function () { console.log((e.ctrlKey ? 'ctrl+' : '') + e.key + ' ' + say()); }, 0);
	});
}
JS

# The document scrolls.
cat > "$work/document.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>reveal in the document</title>
<style>body { margin: 0; font: 16px/20px monospace }</style>
<div id="h" contenteditable></div>
<script src="common.js"></script>
<script>
var h = document.getElementById('h');
h.innerHTML = lines('<div>', '</div>');
h.focus({ preventScroll: true });
getSelection().collapse(h.firstChild.firstChild, 0);
onKey(function () {
	var box = caretBox();
	return (box.top >= 0 && box.bottom <= innerHeight) + ' ' + moved(scrollY);
});
</script>
HTML

# A host that scrolls what it holds, with its text directly in it; the document has room to scroll and must not.
cat > "$work/host.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>reveal in a scrolling host</title>
<style>body { margin: 0; font: 16px/20px monospace } #h { height: 100px; width: 300px; overflow: auto } .tall { height: 900px }</style>
<div id="h" contenteditable></div><div class="tall"></div>
<script src="common.js"></script>
<script>
var h = document.getElementById('h');
h.innerHTML = lines('', '<br>');
h.focus({ preventScroll: true });
getSelection().collapse(h.firstChild, 0);
onKey(function () {
	var box = caretBox(), port = h.getBoundingClientRect();
	return (box.top >= port.top && box.bottom <= port.bottom) + ' ' + moved(h.scrollTop) + ' ' + scrollY;
});
</script>
HTML

# The document in an iframe 200 high, 500 down the page that shows it: both scroll.
cat > "$work/inner.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>edited in a frame</title>
<style>body { margin: 0; font: 16px/20px monospace }</style>
<div id="h" contenteditable></div>
<script src="common.js"></script>
<script>
var h = document.getElementById('h');
h.innerHTML = lines('<div>', '</div>');
h.focus({ preventScroll: true });
getSelection().collapse(h.firstChild.firstChild, 0);
parent.scrollTo(0, 0);
onKey(function () {
	var box = caretBox(), frame = frameElement.getBoundingClientRect();
	var inner = box.top >= 0 && box.bottom <= innerHeight;
	var outer = frame.top + box.top >= 0 && frame.top + box.bottom <= parent.innerHeight;
	return inner + ' ' + outer + ' ' + moved(scrollY) + ' ' + moved(parent.scrollY);
});
</script>
HTML
cat > "$work/frame.html" <<'HTML'
<!DOCTYPE html><title>frame</title><body style="margin:0"><div style="height:500px"></div><iframe src="inner.html" style="width:400px;height:200px;border:0;display:block"></iframe><div style="height:900px"></div>
HTML

# A caret already in view moves neither the host's scroll nor the document's.
cat > "$work/visible.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>reveal of a caret in view</title>
<style>body { margin: 0; font: 16px/20px monospace } #h { height: 100px; width: 300px; overflow: auto } .gap { height: 100px } .tall { height: 900px }</style>
<div class="gap"></div><div id="h" contenteditable></div><div class="tall"></div>
<script src="common.js"></script>
<script>
var h = document.getElementById('h');
h.innerHTML = lines('<div>', '</div>');
h.focus({ preventScroll: true });
getSelection().collapse(h.children[2].firstChild, 0);
h.scrollTop = 30;
scrollTo(0, 50);
onKey(function () { return scrollY + ' ' + h.scrollTop; });
</script>
HTML

# A host fixed to the viewport: the document's scroll does not move it, and stays.
cat > "$work/fixed.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>reveal in a fixed host</title>
<style>body { margin: 0; font: 16px/20px monospace } #h { position: fixed; top: 0; left: 0; width: 300px } .tall { height: 900px }</style>
<div id="h" contenteditable></div><div class="tall"></div>
<script src="common.js"></script>
<script>
var h = document.getElementById('h');
h.innerHTML = lines('<div>', '</div>');
h.focus({ preventScroll: true });
getSelection().collapse(h.firstChild.firstChild, 0);
scrollTo(0, 100);
onKey(function () { return scrollY; });
</script>
HTML

# Under a scale of a half from 300 down the page, the 41st line is drawn from 700 to 710: in view with the document at
# 400, below it at 300.
cat > "$work/scaled.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>reveal under a scale</title>
<style>body { margin: 0; font: 16px/20px monospace } .gap { height: 300px } .half { transform: scale(.5); transform-origin: 0 0 } .tall { height: 3000px }</style>
<div class="gap"></div><div class="half"><div id="h" contenteditable></div></div><div class="tall"></div>
<script src="common.js"></script>
<script>
var h = document.getElementById('h');
h.innerHTML = lines('<div>', '</div>');
var line = h.children[40 - 1];
h.focus({ preventScroll: true });
getSelection().collapse(line.firstChild, 2);
var from = Number(location.search.slice(1));
scrollTo(0, from);
onKey(function () {
	var box = line.getBoundingClientRect();
	/* The text lies a pixel in from the line drawn at half size. */
	var seen = box.top >= -1 && box.bottom <= innerHeight + 1;
	return seen + ' ' + (scrollY === from ? 'stays' : scrollY > from && scrollY < from + 60 ? 'on' : 'far');
});
</script>
HTML

# A host that scrolls, itself under the scale, and one that scrolls what a scale inside it draws.
cat > "$work/scaled-host.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>reveal in a scaled host</title>
<style>body { margin: 0; font: 16px/20px monospace } .half { transform: scale(.5); transform-origin: 0 0 } #h { height: 200px; width: 300px; overflow: auto }</style>
<div class="half"><div id="h" contenteditable></div></div>
<script src="common.js"></script>
<script>
var h = document.getElementById('h');
h.innerHTML = lines('<div>', '</div>');
var line = h.children[36 - 1];
h.focus({ preventScroll: true });
getSelection().collapse(line.firstChild, 2);
onKey(function () {
	var box = line.getBoundingClientRect(), port = h.getBoundingClientRect();
	return (box.top >= port.top - 1 && box.bottom <= port.bottom + 1) + ' ' + moved(h.scrollTop) + ' ' + scrollY;
});
</script>
HTML
cat > "$work/scaled-content.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>reveal of scaled content in a scrolling box</title>
<style>body { margin: 0; font: 16px/20px monospace } #port { height: 200px; width: 300px; overflow: auto } .half { transform: scale(.5); transform-origin: 0 0 }</style>
<div id="port"><div class="half"><div id="h" contenteditable></div></div></div>
<script src="common.js"></script>
<script>
var h = document.getElementById('h'), port = document.getElementById('port');
h.innerHTML = lines('<div>', '</div>');
var line = h.children[31 - 1];
h.focus({ preventScroll: true });
getSelection().collapse(line.firstChild, 2);
onKey(function () {
	var box = line.getBoundingClientRect(), outer = port.getBoundingClientRect();
	return (box.top >= outer.top - 1 && box.bottom <= outer.bottom + 1) + ' ' + moved(port.scrollTop) + ' ' + scrollY;
});
</script>
HTML
echo 'x true stays' > "$work/scaled-seen.expected"
echo 'x true on' > "$work/scaled-below.expected"
echo 'x true + 0' > "$work/scaled-host.expected"
echo 'x true + 0' > "$work/scaled-content.expected"

# Prints a line count times (a key pressed that many times).
repeat() {
	count=$1
	while [ "$count" -gt 0 ]; do echo "$2"; count=$((count - 1)); done
}

# In the document: lines 1 to 18 fit in the view, so the first 17 moves down leave the page at its top.
{
	repeat 17 'ArrowDown true 0'
	repeat 8 'ArrowDown true +'
	echo 'ctrl+Home true 0'
	echo 'ctrl+End true +'
	echo 'x true +'
	echo 'Enter true +'
} > "$work/document.expected"
# In the host: lines 1 to 5 fit in it, so the first 4 moves down leave it at its top.
{
	repeat 4 'ArrowDown true 0 0'
	repeat 21 'ArrowDown true + 0'
	echo 'ctrl+Home true 0 0'
	echo 'ctrl+End true + 0'
	echo 'x true + 0'
	echo 'Enter true + 0'
} > "$work/host.expected"
# In the iframe: lines 1 to 10 fit in it; its page must move from the first line down to show the iframe at all.
{
	repeat 9 'ArrowDown true true 0 +'
	repeat 16 'ArrowDown true true + +'
	echo 'ctrl+Home true true 0 +'
	echo 'ctrl+End true true + +'
	echo 'x true true + +'
	echo 'Enter true true + +'
} > "$work/frame.expected"
cat > "$work/visible.expected" <<'TEXT'
ArrowRight 50 30
ArrowDown 50 30
TEXT
{
	repeat 25 'ArrowDown 100'
	echo 'ctrl+End 100'
	echo 'x 100'
} > "$work/fixed.expected"

# Runs each page with the keys its expected lines name, and compares.
failed=0
for label in document host frame visible fixed scaled-seen scaled-below scaled-host scaled-content; do
	keys=$(sed 's/ .*//' "$work/$label.expected" | paste -sd , -)
	case $label in
	scaled-seen) page="scaled.html?400" ;;
	scaled-below) page="scaled.html?300" ;;
	*) page="$label.html" ;;
	esac
	timeout 120 "$browser" --run --settle-ms=300 --width=480 --height=360 --key="$keys" "$work/$page" > "$work/$label.out" 2>&1 ||
		{ echo "FAIL $label (exit)"; failed=1; }
	if diff "$work/$label.expected" "$work/$label.out"; then echo "PASS $label"; else echo "FAIL $label"; failed=1; fi
done

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
