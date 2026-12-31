#!/bin/sh
# Checks what Ctrl+A selects by what has the focus: every option a person can
# choose of a multiple list box (with input and change once, and the keys after
# it going on from its end), nothing for a single list box, the text of a
# field, a textarea and an editing host, and the page's text for a closed
# select, a button and no focus.  A keydown the page cancels selects nothing,
# and document.execCommand selects a list box's options too.
# Last line: browser-listbox-select-all-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-listbox-select-all-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-listbox-select-all}
name=browser-listbox-select-all-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# Presses the keys at an element (after a script on it), and compares the options and text selected and the events.
check() {
	cat > "$work/page.html" <<HTML
<!DOCTYPE html><meta charset=utf-8><p>page
<select id=many size=4 multiple><option>a<option disabled>b<option selected>c<option>d<option hidden>e</select>
<select id=one size=4><option>a<option selected>b</select>
<select id=closed><option>a<option>b</select>
<select id=empty size=4 multiple></select>
<select id=group size=4 multiple><optgroup label=x disabled><option>1</optgroup><option>2<option>3</select>
<input id=field value=hello><textarea id=area>area</textarea><div id=host contenteditable>edit me</div><button id=push>b</button>
<script>
var said = [], target = document.getElementById('$2');
if (target) target.focus();
$4
['input', 'change'].forEach(function (type) { addEventListener(type, function () { said.push(type); }); });
addEventListener('keyup', function () {
	var text = getSelection().toString(), node = document.activeElement;
	if (node.selectionEnd > node.selectionStart) text = 'field ' + node.value.slice(node.selectionStart, node.selectionEnd);
	else if (text.indexOf('page') === 0) text = 'page';
	console.log('AT ' + (target && target.options ? [].map.call(target.options, function (o) { return +o.selected; }).join('') : '') + '|' + said + '|' + text);
});
</script>
HTML
	got=$(timeout 60 "$browser" --run --settle-ms=100 --width=480 --height=360 --key="$3" "$work/page.html" 2>&1 | sed -n 's/.*AT //p' | tail -1)
	if [ "$got" = "$5" ]; then
		echo "PASS $1"
	else
		echo "FAIL $1: $got, not $5"
		failed=1
	fi
}
check many many ctrl+a '' '10110|input,change|'
check twice many ctrl+a,ctrl+a '' '10110|input,change|'
check after many ctrl+a,ArrowUp '' '00100|input,change,input,change|'
check canceled many ctrl+a 'target.onkeydown = function (e) { e.preventDefault(); };' '00100||'
check command many Shift 'document.execCommand("selectAll");' '10110||'
check one one ctrl+a '' '01||'
check closed closed ctrl+a '' '10||page'
check empty empty ctrl+a '' '||'
check group group ctrl+a '' '011|input,change|'
check field field ctrl+a '' '||field hello'
check area area ctrl+a '' '||field area'
check host host ctrl+a '' '||edit me'
check button push ctrl+a '' '||page'
check none none ctrl+a '' '||page'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
