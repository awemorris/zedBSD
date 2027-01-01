#!/bin/sh
# Checks what a press of the middle and of the secondary button does to the
# focus and the selection: both go where a press of the main button would put
# them, the selection of a field stays under the secondary one, and a canceled
# mousedown moves nothing.
# Last line: browser-press-button-focus-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-press-button-focus-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-press-button-focus}
name=browser-press-button-focus-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>* { margin: 0; font: 16px/20px monospace; } input, button, p, div { display: block; width: 300px; height: 20px; border: 0; padding: 0; }</style>
<input id="a" value="hello world"><input id="b" value="second here"><button id="c">button</button>
<p id="p">plain words here</p><div id="d" tabindex="0">focusable</div><div id="e" contenteditable>editable words</div>
<button id="n">canceled</button>
<script>
function at() {
	var element = document.activeElement, line = element.id || element.nodeName;
	if (element.type === 'text') line += ' ' + element.selectionStart + '-' + element.selectionEnd;
	return line + (element === document.body || element === e ? ' "' + getSelection() + '" ' + getSelection().focusOffset : '');
}
addEventListener('mousedown', function (event) { if (event.target.id === 'n') event.preventDefault(); });
addEventListener('mouseup', function (event) { var button = event.button; setTimeout(function () { console.log('AT ' + button + ' ' + at()); }, 0); });
a.focus();
a.setSelectionRange(0, 5);
</script>
HTML

# Each step presses and lets go of a button at a place, and has the line it leads to.
failed=0
for button in "m 1 2-2" "r 2 0-5"; do
	kept=${button##* }
	button=${button% *}
	key=${button% *}
	number=${button#* }
	steps=
	for place in 15,10 75,10 50,30 50,50 50,70 50,90 50,110 50,130 50,400; do
		steps="$steps;down:$place,$key;up:$place,$key"
	done
	cat > "$work/expected.$key" <<TEXT
AT $number a $kept
AT $number a 8-8
AT $number b 5-5
AT $number c
AT $number BODY "" 5
AT $number d
AT $number e "" 5
AT $number e "" 5
AT $number BODY "" 8
TEXT
	timeout 60 "$browser" --run --width=800 --height=600 --settle-ms=300 "--steps=${steps#;}" "$work/page.html" > "$work/out.txt" 2>&1
	grep '^AT ' "$work/out.txt" > "$work/got.$key"
	diff "$work/expected.$key" "$work/got.$key" || { echo "$name: button $key differs"; failed=1; }
done
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
