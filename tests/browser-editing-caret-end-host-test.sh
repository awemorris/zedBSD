#!/bin/sh
# Checks where an edit goes when a script puts the caret of a contenteditable
# at the end of what it holds, as editors do on focus: into the last line, where
# the caret is drawn, when that line ends with a line break (in the host or in
# its last block), a picture or a thing not edited; and after a line break with a
# block behind it, into that block.
# Last line: browser-editing-caret-end-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-caret-end-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-editing-caret-end}
name=browser-editing-caret-end-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>editing caret end</title>
<div id="h" contenteditable></div>
<script>
var h = document.getElementById('h'), sel = getSelection(), range = document.createRange();
var chip = '<span contenteditable="false">@jo</span>';
// The host's markup, and the child of the host the caret goes before (the end of the host without one).
var contents = {
	'block': ['<div>ab<br></div>'],
	'nested': ['<div><div>ab<br></div></div>'],
	'bold': ['<div><b>ab<br></b></div>'],
	'item': ['<ul><li>ab<br></li></ul>'],
	'bare': ['ab<br>'],
	'blank': ['ab<br><br>'],
	'empty': ['<div><br></div>'],
	'image': ['<div>ab<img width="9" height="9"></div>'],
	'chip': ['<div>ab ' + chip + '</div>'],
	'text': ['<div>ab</div>'],
	'chip-line': ['ab ' + chip + '<div>cd</div>', 2],
	'break-line': ['ab<br><div>cd</div>', 2]
};
var begin = contents[location.search.slice(1)];
h.innerHTML = begin[0];
h.focus();
range.selectNodeContents(h);
range.collapse(false);
sel.removeAllRanges();
sel.addRange(range);
if (begin.length > 1)
	sel.collapse(h, begin[1]);
addEventListener('keyup', function (e) { console.log(e.key + ' [' + h.innerHTML + ']'); });
</script>
HTML

# Runs the page from one begin with keys, and compares what it tells after the last one.
failed=0
check() {
	timeout 60 "$browser" --run --settle-ms=300 --width=480 --height=360 --key="$2" "$work/test.html?$1" > "$work/$1.out" 2>&1 ||
		{ echo "FAIL $1 (exit)"; failed=1; }
	got=$(tail -n 1 "$work/$1.out")
	if [ "$got" = "$3" ]; then echo "PASS $1 $2"; else echo "FAIL $1 $2: got $got, expected $3"; failed=1; fi
}
check block x 'x [<div>abx<br></div>]'
check block Backspace 'Backspace [<div>a<br></div>]'
check block ctrl+Backspace 'Backspace [<div><br></div>]'
check block Enter,x 'x [<div>ab</div><div>x</div>]'
check nested x 'x [<div><div>abx<br></div></div>]'
check bold x 'x [<div><b>abx<br></b></div>]'
check item x 'x [<ul><li>abx<br></li></ul>]'
check bare x 'x [abx<br>]'
check bare Backspace 'Backspace [a<br>]'
check blank x 'x [ab<br>x]'
check blank Backspace 'Backspace [ab<br>]'
check empty x 'x [<div>x</div>]'
check image x 'x [<div>ab<img width="9" height="9">x</div>]'
check chip x 'x [<div>ab <span contenteditable="false">@jo</span>x</div>]'
check chip Backspace 'Backspace [<div>ab&nbsp;</div>]'
check text x 'x [<div>abx</div>]'
check chip-line Backspace 'Backspace [ab&nbsp;<div>cd</div>]'
check break-line x 'x [ab<br><div>xcd</div>]'

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
