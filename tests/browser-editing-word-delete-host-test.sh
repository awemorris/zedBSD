#!/bin/sh
# Checks Control+Backspace and Control+Delete in a contenteditable: a word
# goes, at the same word bounds as in a text control (the white space first,
# an apostrophe and a decimal point inside a word, each script of Japanese a
# word of its own), a line's join alone at a line's edge, the selection when
# there is one, and nothing with Shift or past the host's ends.  The page hears
# input with its inputType.
# Last line: browser-editing-word-delete-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-word-delete-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-editing-word-delete}
name=browser-editing-word-delete-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The host's lines, joined by "|" and with a no-break space read as a space, then the inputType the key made.
cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>editing word delete</title>
<div id="h" contenteditable></div>
<script>
var h = document.getElementById('h'), sel = getSelection(), type = 'none';
var contents = {
	'end': ['<div>alpha beta, gamma.</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'lines': ['<div>one two</div><div>three four</div>', function () { sel.collapse(h.lastChild.firstChild, 0); }],
	'joined': ['<div>one two</div><div>three four</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'inline': ['<div>al<b>pha</b> beta</div>', function () { var t = h.firstChild.lastChild; sel.collapse(t, t.length); }],
	'japanese': ['<div>&#x65E5;&#x672C;&#x8A9E;&#x306E;&#x30C6;&#x30AD;&#x30B9;&#x30C8;&#x3067;&#x3059;</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'number': ['<div>x 3.14 don\'t</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'selection': ['<div>alpha beta</div>', function () { var t = h.firstChild.firstChild; sel.setBaseAndExtent(t, 1, t, 4); }],
	'start': ['<div>alpha</div>', function () { sel.collapse(h.firstChild.firstChild, 0); }],
	'finish': ['<div>alpha</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'shift': ['<div>alpha beta</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }]
};
var begin = contents[location.search.slice(1)];
h.innerHTML = begin[0];
h.focus();
begin[1]();
function text() {
	return Array.prototype.map.call(h.childNodes, function (n) { return n.textContent; }).join('|').replace(/\u00a0/g, ' ');
}
h.addEventListener('input', function (e) { type = e.inputType; });
addEventListener('keydown', function (e) {
	type = 'none';
	setTimeout(function () {
		console.log((e.ctrlKey ? 'ctrl+' : '') + (e.shiftKey ? 'shift+' : '') + e.key + ' [' + text() + '] ' + type);
	}, 0);
});
</script>
HTML

cat > "$work/end.expected" <<'TEXT'
ctrl+Backspace [alpha beta, gamma] deleteWordBackward
ctrl+Backspace [alpha beta, ] deleteWordBackward
ctrl+Backspace [alpha beta] deleteWordBackward
ctrl+Home [alpha beta] none
ctrl+Delete [ beta] deleteWordForward
ctrl+Delete [] deleteWordForward
TEXT
cat > "$work/lines.expected" <<'TEXT'
ctrl+Backspace [one twothree four] deleteWordBackward
ctrl+Backspace [one three four] deleteWordBackward
TEXT
cat > "$work/joined.expected" <<'TEXT'
ctrl+Delete [one twothree four] deleteWordForward
ctrl+Delete [one two four] deleteWordForward
TEXT
cat > "$work/inline.expected" <<'TEXT'
ctrl+Backspace [alpha ] deleteWordBackward
ctrl+Backspace [] deleteWordBackward
TEXT
cat > "$work/japanese.expected" <<'TEXT'
ctrl+Backspace [日本語のテキスト] deleteWordBackward
ctrl+Backspace [日本語の] deleteWordBackward
ctrl+Backspace [日本語] deleteWordBackward
ctrl+Backspace [] deleteWordBackward
TEXT
cat > "$work/number.expected" <<'TEXT'
ctrl+Backspace [x 3.14 ] deleteWordBackward
ctrl+Backspace [x ] deleteWordBackward
TEXT
cat > "$work/selection.expected" <<'TEXT'
ctrl+Backspace [aa beta] deleteWordBackward
TEXT
cat > "$work/start.expected" <<'TEXT'
ctrl+Backspace [alpha] none
TEXT
cat > "$work/finish.expected" <<'TEXT'
ctrl+Delete [alpha] none
TEXT
cat > "$work/shift.expected" <<'TEXT'
ctrl+shift+Backspace [alpha beta] none
ctrl+shift+Delete [alpha beta] none
TEXT

# Runs the page from each of its begins with the keys its expected lines name, and compares.
failed=0
for label in end lines joined inline japanese number selection start finish shift; do
	keys=$(sed 's/ .*//' "$work/$label.expected" | paste -sd , -)
	timeout 60 "$browser" --run --settle-ms=300 --width=480 --height=360 --key="$keys" "$work/test.html?$label" > "$work/$label.out" 2>&1 ||
		{ echo "FAIL $label (exit)"; failed=1; }
	if diff "$work/$label.expected" "$work/$label.out"; then echo "PASS $label"; else echo "FAIL $label"; failed=1; fi
done

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
