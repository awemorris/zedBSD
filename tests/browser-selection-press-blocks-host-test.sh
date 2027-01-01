#!/bin/sh
# Checks what a second and a third press select next to a block without text
# (hr, an empty div) and next to the fields and frames that stand in a line.
# Last line: browser-selection-press-blocks-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-press-blocks-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-selection-press-blocks}
name=browser-selection-press-blocks-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0
# Where the presses are: in the HTML's first line.
place=8,10
# check LABEL PRESSES HTML EXPECTED: presses at the place.
check() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;font:16px/20px sans-serif}</style>$3
<script>
addEventListener('mouseup', function (event) {
	if (event.detail === $2)
		setTimeout(function () { console.log('GOT ' + JSON.stringify(getSelection().toString())); }, 0);
});
</script>
HTML
	set -- "$1" "$2" "$4"
	clicks=
	count=0
	while [ "$count" -lt "$2" ]; do
		clicks="$clicks --click=$place"
		count=$((count + 1))
	done
	# shellcheck disable=SC2086
	got=$(timeout 60 "$browser" --run --settle-ms=100 --width=400 --height=200 $clicks "$work/$1.html" 2>&1 | sed -n 's/^.*GOT //p')
	if [ "$got" = "$3" ]; then
		echo "PASS $1"
	else
		echo "FAIL $1: expected $3, got $got"
		failed=1
	fi
}

# The word.
check word-hr 2 '<div>foo<hr>bar baz</div>' '"foo"'
check word-empty-block 2 '<div>foo<div style="height:10px"></div>bar</div>' '"foo"'
check word-select 2 '<div>foo<select><option>o</select>bar</div>' '"foo"'
check word-textarea 2 '<div>foo<textarea cols=3 rows=1></textarea>bar</div>' '"foo"'
check word-iframe 2 '<div>foo<iframe width=9 height=9></iframe>bar</div>' '"foo"'
check word-edited-hr 2 '<div contenteditable>foo<hr>bar</div>' '"foo"'
check word-hidden-hr 2 '<div>foo<hr style="display:none">bar</div>' '"foobar"'
check word-canvas 2 '<div>foo<canvas width=9 height=9></canvas>bar</div>' '"foobar"'
check word-empty-absolute 2 '<div>foo<div style="position:absolute"></div>bar</div>' '"foobar"'
check word-inline 2 '<div>foo<b>bar</b> baz</div>' '"foobar"'

# The paragraph.
check paragraph-hr 3 '<div>foo bar<hr>baz</div>' '"foo bar"'
check paragraph-empty-block 3 '<div>foo bar<div style="height:10px"></div>baz</div>' '"foo bar"'
check paragraph-select 3 '<div>foo<select><option>o</select>bar</div>' '"foobar"'
check paragraph-inline 3 '<div>foo <a href=x>bar</a> baz</div>' '"foo bar baz"'

# From the line after the block back to it.
place=8,48
check word-after-hr 2 '<div>foo<hr>bar baz</div>' '"bar"'
check paragraph-after-hr 3 '<div>foo<hr>bar baz</div>' '"bar baz"'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
