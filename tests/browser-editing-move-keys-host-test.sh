#!/bin/sh
# Checks the keys that move the caret of a contenteditable and, with Shift, its
# selection: the arrows up and down (keeping the column over a short line, and
# past the first and the last line to the host's ends), Control and the arrows
# to the sides (by words), and Control with Home and End (the host's ends), in
# text left to right and right to left, within the host alone and without
# scrolling the page; Page Up and Page Down (most of the height of the box
# that scrolls, else of the window, to the host's ends past the last page, and
# from the caret's own column, not one kept over a short line) and Control with
# the arrows up and down (by paragraphs).
# Last line: browser-editing-move-keys-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-move-keys-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-editing-move-keys}
name=browser-editing-move-keys-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>editing move keys</title>
<style>body { margin: 0; font: 16px/20px monospace } div { width: 300px } .tall { height: 900px }</style>
<p>before</p>
<div id="ltr" contenteditable><p id="a">alpha beta</p><p id="b">xy</p><p id="c">gamma delta</p></div>
<div id="rtl" contenteditable dir="rtl">&#x5D0;&#x5D1;&#x5D2; &#x5D3;&#x5D4;&#x5D5;</div>
<p>after</p><div class="tall"></div>
<script>
var sel = getSelection(), names = new Map();
['a', 'b', 'c', 'rtl'].forEach(function (id) { names.set(document.getElementById(id).firstChild, id); });
function place(node, offset) { return (names.get(node) || (node ? node.nodeName : 'none')) + ':' + offset; }
function begin(id, offset, host) {
	document.getElementById(host).focus();
	sel.collapse(document.getElementById(id).firstChild, offset);
}
var begins = { 'ltr': ['a', 5, 'ltr'], 'edge': ['c', 3, 'ltr'], 'rtl': ['rtl', 0, 'rtl'] };
begin.apply(null, begins[location.search.slice(1)]);
addEventListener('keydown', function (e) {
	setTimeout(function () {
		console.log((e.ctrlKey ? 'ctrl+' : '') + (e.shiftKey ? 'shift+' : '') + e.key + ' ' +
		    place(sel.anchorNode, sel.anchorOffset) + ' ' + place(sel.focusNode, sel.focusOffset) + ' ' + scrollY);
	}, 0);
});
</script>
HTML

cat > "$work/ltr.expected" <<'TEXT'
ArrowDown b:2 b:2 0
ArrowDown c:5 c:5 0
ArrowUp b:2 b:2 0
shift+ArrowUp b:2 a:5 0
shift+ArrowUp b:2 a:0 0
ctrl+shift+ArrowRight b:2 a:5 0
ctrl+ArrowRight a:10 a:10 0
ctrl+ArrowRight b:0 b:0 0
ctrl+ArrowLeft a:10 a:10 0
ctrl+ArrowLeft a:6 a:6 0
ctrl+shift+ArrowLeft a:6 a:0 0
ctrl+End c:11 c:11 0
ctrl+shift+Home c:11 a:0 0
ctrl+shift+End c:11 c:11 0
ctrl+Home a:0 a:0 0
TEXT
cat > "$work/edge.expected" <<'TEXT'
ArrowDown c:11 c:11 0
ArrowDown c:11 c:11 0
ctrl+ArrowRight c:11 c:11 0
ctrl+End c:11 c:11 0
ctrl+Home a:0 a:0 0
ArrowUp a:0 a:0 0
ctrl+ArrowLeft a:0 a:0 0
shift+ArrowDown a:0 b:0 0
TEXT
cat > "$work/rtl.expected" <<'TEXT'
ctrl+ArrowLeft rtl:3 rtl:3 0
ctrl+shift+ArrowLeft rtl:3 rtl:7 0
ctrl+ArrowRight rtl:4 rtl:4 0
ctrl+Home rtl:0 rtl:0 0
ctrl+End rtl:7 rtl:7 0
TEXT

# The pages and the paragraphs: a box of thirty lines 100 pixels high (four lines of 20 pixels a page), a host of forty
# lines in the window (360 pixels high, fifteen lines a page), long and short lines in a box of 30 pixels (a line a
# page), and paragraphs with an empty one and a line break.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>editing page keys</title>
<style>body { margin: 0; font: 16px/20px monospace } .box { height: 100px; overflow: auto } .low { height: 30px; overflow: auto } .tall { height: 900px }</style>
<div id="host" contenteditable></div>
<script>
var host = document.getElementById('host'), sel = getSelection(), names = new Map();
function text(name, value) { var t = document.createTextNode(value); names.set(t, name); return t; }
function line(name, value) { var d = document.createElement('div'); d.appendChild(value ? text(name, value) : document.createElement('br')); return d; }
function lines(prefix, count) {
	var i, name, all = [];
	for (i = 0; i < count; i++) { name = prefix + (i < 10 ? '0' : '') + i; all.push(host.appendChild(line(name, name)).firstChild); }
	return all;
}
function place(node, offset) { return (names.get(node) || (node ? node.nodeName : 'none')) + ':' + offset; }
var label = location.search.slice(1), from, offset = 1, all, tail;
if (label === 'box') { host.className = 'box'; from = lines('l', 30)[3]; }
if (label === 'win') from = lines('w', 40)[0];
if (label === 'short' || label === 'mix') {
	host.className = 'low';
	all = ['aaaaaa', 'b', 'cccccc', 'd', 'eeeeee', 'ffffff', 'gggggg'].map(function (value, i) { return host.appendChild(line('s' + i, value)).firstChild; });
	from = all[0];
	offset = 4;
}
if (label === 'blank') { from = host.appendChild(line('a', 'ab')).firstChild; host.appendChild(line('b', '')); host.appendChild(line('c', 'cd')); }
if (label === 'select') { from = host.appendChild(line('a', 'one two')).firstChild; host.appendChild(line('b', 'three four')); host.appendChild(line('c', 'five six')); }
if (label === 'broken') { from = host.appendChild(text('ab', 'ab')); host.appendChild(document.createElement('br')); host.appendChild(text('cd', 'cd')); host.appendChild(line('ef', 'ef')); }
if (label === 'box') { tail = document.createElement('div'); tail.className = 'tall'; document.body.appendChild(tail); }
host.focus();
sel.collapse(from, offset);
addEventListener('keydown', function (e) {
	setTimeout(function () {
		console.log((e.ctrlKey ? 'ctrl+' : '') + (e.shiftKey ? 'shift+' : '') + e.key + ' ' +
		    place(sel.anchorNode, sel.anchorOffset) + ' ' + place(sel.focusNode, sel.focusOffset) + (label === 'box' ? ' ' + scrollY : ''));
	}, 0);
});
</script>
HTML

cat > "$work/box.expected" <<'TEXT'
PageDown l07:1 l07:1 0
PageDown l11:1 l11:1 0
PageUp l07:1 l07:1 0
shift+PageDown l07:1 l11:1 0
PageUp l03:1 l03:1 0
PageUp l00:0 l00:0 0
TEXT
cat > "$work/win.expected" <<'TEXT'
PageDown w15:1 w15:1
PageDown w30:1 w30:1
PageUp w15:1 w15:1
PageDown w30:1 w30:1
PageDown w39:3 w39:3
TEXT
cat > "$work/short.expected" <<'TEXT'
PageDown s1:1 s1:1
PageDown s2:1 s2:1
PageDown s3:1 s3:1
PageDown s4:1 s4:1
PageUp s3:1 s3:1
ArrowUp s2:1 s2:1
PageDown s3:1 s3:1
ArrowDown s4:1 s4:1
TEXT
cat > "$work/mix.expected" <<'TEXT'
ArrowDown s1:1 s1:1
PageDown s2:1 s2:1
ArrowDown s3:1 s3:1
TEXT
cat > "$work/blank.expected" <<'TEXT'
ctrl+ArrowDown DIV:0 DIV:0
ctrl+ArrowDown c:1 c:1
ctrl+ArrowDown c:2 c:2
ctrl+ArrowUp DIV:0 DIV:0
ctrl+ArrowUp a:1 a:1
ctrl+ArrowUp a:0 a:0
TEXT
cat > "$work/select.expected" <<'TEXT'
ctrl+shift+ArrowDown a:1 b:1
ctrl+shift+ArrowDown a:1 c:1
ctrl+shift+ArrowUp a:1 b:1
ctrl+ArrowDown c:1 c:1
TEXT
cat > "$work/broken.expected" <<'TEXT'
ctrl+ArrowDown cd:1 cd:1
ctrl+ArrowDown ef:1 ef:1
ctrl+ArrowUp cd:1 cd:1
ctrl+ArrowUp ab:1 ab:1
TEXT

# Runs a page from one of its begins with the keys its expected lines name, and compares.
failed=0
for label in ltr edge rtl box win short mix blank select broken; do
	case $label in
	ltr | edge | rtl) page=test.html ;;
	*) page=page.html ;;
	esac
	keys=$(sed 's/ .*//' "$work/$label.expected" | paste -sd , -)
	timeout 60 "$browser" --run --settle-ms=300 --width=480 --height=360 --key="$keys" "$work/$page?$label" > "$work/$label.out" 2>&1 ||
		{ echo "FAIL $label (exit)"; failed=1; }
	if diff "$work/$label.expected" "$work/$label.out"; then echo "PASS $label"; else echo "FAIL $label"; failed=1; fi
done

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
