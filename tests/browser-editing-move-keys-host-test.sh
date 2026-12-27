#!/bin/sh
# Checks the keys that move the caret of a contenteditable and, with Shift, its
# selection: the arrows up and down (keeping the column over a short line, and
# past the first and the last line to the host's ends), Control and the arrows
# to the sides (by words), and Control with Home and End (the host's ends), in
# text left to right and right to left, within the host alone and without
# scrolling the page.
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

# Runs the page from one of its begins with the keys its expected lines name, and compares.
failed=0
for label in ltr edge rtl; do
	keys=$(sed 's/ .*//' "$work/$label.expected" | paste -sd , -)
	timeout 60 "$browser" --run --settle-ms=300 --width=480 --height=360 --key="$keys" "$work/test.html?$label" > "$work/$label.out" 2>&1 ||
		{ echo "FAIL $label (exit)"; failed=1; }
	if diff "$work/$label.expected" "$work/$label.out"; then echo "PASS $label"; else echo "FAIL $label"; failed=1; fi
done

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
