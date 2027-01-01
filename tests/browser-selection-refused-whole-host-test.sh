#!/bin/sh
# Checks that a page can refuse Ctrl+A and execCommand('selectAll') by
# canceling selectstart, and that a drag which reaches into an element of
# user-select: all takes all of it.
# Last line: browser-selection-refused-whole-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-refused-whole-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-selection-refused-whole}
name=browser-selection-refused-whole-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0
# check LABEL STEPS HTML SCRIPT EXPECTED: after the steps, the key q writes where selectstart fired and the text selected.
check() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>
body{margin:0;font:16px/20px sans-serif}.part{display:inline-block;width:100px}.all{user-select:all}</style>$3
<script>
var fired = [], refuse = false;
document.addEventListener('selectstart', function (event) {
	fired.push(event.target.id || event.target.nodeName);
	if (refuse)
		event.preventDefault();
});
addEventListener('keydown', function (event) {
	if (event.key === 'q')
		console.log('GOT ' + fired.join() + '|' + getSelection().toString());
});
$4
</script>
HTML
	got=$(timeout 60 "$browser" --run --settle-ms=100 --width=400 --height=200 "--steps=$2;key:q" "$work/$1.html" 2>&1 | sed -n 's/^.*GOT //p')
	if [ "$got" = "$5" ]; then
		echo "PASS $1"
	else
		echo "FAIL $1: expected $5, got $got"
		failed=1
	fi
}

# The page's three parts, the middle one taken whole; the last is 200 pixels and two spaces from the left.
parts='<div id="line"><span class="part">before</span> <span class="part all">whole token</span> <span class="part">after</span></div>'

# A drag into the element, from before it, from after it, by words, and to its very start.
check drag-into 'down:1,10;move:50,10;move:140,10;up:140,10' "$parts" '' '#text|before whole token'
check drag-into-back 'down:390,10;move:250,10;move:140,10;up:140,10' "$parts" '' 'line|whole token after'
check drag-words 'click:10,10;down:10,10;move:50,10;move:140,10;up:140,10' "$parts" '' '#text,#text|before whole token'
check drag-past 'down:1,10;move:140,10;move:390,10;up:390,10' "$parts" '' '#text|before whole token after'
check drag-back-out 'down:1,10;move:140,10;move:95,10;up:95,10' "$parts" '' '#text|before'
check press-whole 'click:140,10' "$parts" '' '#text|whole token'

# An element edited is taken in part, whatever its property says.
check drag-edited 'down:1,10;move:50,10;move:120,10;up:120,10' "<div id=\"line\" contenteditable><span class=\"part\">before</span><span class=\"part all\">wwwwwwwwwwwwwwwww</span></div>" \
	'addEventListener("keydown", function (event) { event.stopImmediatePropagation(); console.log("GOT " + (getSelection().toString().length < 23 ? "part" : "whole")); }, true);' 'part'

# Ctrl+A in the document, in an editing host and in a shadow tree, and execCommand.
check all 'key:ctrl+a' '<p>some text</p>' '' 'BODY|some text'
check all-refused 'key:ctrl+a' '<p>some text</p>' 'refuse = true;' 'BODY|'
check all-refused-keeps 'key:ctrl+a' '<p id="p">some text</p>' 'refuse = true; getSelection().setBaseAndExtent(p.firstChild, 0, p.firstChild, 4);' 'BODY|some'
check all-edited 'key:ctrl+a' '<p>text</p><div id="edited" contenteditable>in it</div>' 'edited.focus();' 'edited|in it'
check all-edited-refused 'key:ctrl+a' '<p>text</p><div id="edited" contenteditable>in it</div>' 'edited.focus(); refuse = true;' 'edited|'
check all-shadow 'key:ctrl+a' '<p>text</p><div id="host"></div>' \
	'var tree = host.attachShadow({ mode: "open" }); tree.innerHTML = "<b>inner</b> words"; getSelection().collapse(tree.firstChild.firstChild, 1);' 'host|inner words'
check all-removed 'key:ctrl+a' '<p>text</p><div id="edited" contenteditable>in it</div>' \
	'edited.focus(); addEventListener("selectstart", function () { edited.remove(); });' 'edited|'
check command 'click:1,190' '<p>some text</p>' 'fired = []; document.execCommand("selectAll"); var kept = fired.join() + "/" + getSelection(); addEventListener("keydown", function () { fired = [kept]; }, true);' 'BODY/some text|'
check command-refused 'click:1,190' '<p>some text</p>' 'refuse = true; document.execCommand("selectAll"); var kept = fired.join() + "/" + getSelection(); addEventListener("keydown", function () { fired = [kept]; }, true);' 'BODY/|'

[ "$failed" -eq 0 ] && { echo "$name: PASS"; exit 0; }
echo "$name: FAIL"
exit 1
