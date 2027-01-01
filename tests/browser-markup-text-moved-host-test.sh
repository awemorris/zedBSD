#!/bin/sh
# Checks on the Linux host that the text given to insertAdjacentHTML() and outerHTML is the one that is parsed when
# script that runs in between (the position's toString(), the pagehide listener of a frame that is replaced) makes the
# collector move the string.
# Last line: browser-markup-text-moved-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-markup-text-moved-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-markup-text-moved}
name=browser-markup-text-moved-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>markup text that moves</title>
<body><div id="near"></div><div id="around"><div id="old"><iframe id="frame" srcdoc="x"></iframe></div></div>
<script>
function check(label, got, expected) {
	console.log((got === expected ? 'PASS ' : 'FAIL ') + label + (got === expected ? '' : ': expected ' + expected + ', got ' + String(got).slice(0, 80)));
}
// Enough young objects that every string made before has moved, and its old place is used again.
function churn() { var kept = []; for (var i = 0; i < 400000; i++) kept = [i, 's' + i, { k: i }]; return kept.length; }
// Strings made while the page runs, so that they are young.
function made(word) { return '<b>' + word + (Date.now() % 7 + 10) + '</b>'; }

var near = document.getElementById('near'), text = made('near');
try { near.insertAdjacentHTML({ toString: function () { churn(); return 'beforeend'; } }, text); } catch (e) { console.log('FAIL thrown ' + e); }
check('insertAdjacentHTML', near.innerHTML, text);

addEventListener('load', function () {
	var heard = 0, whole = made('outer');
	document.getElementById('frame').contentWindow.addEventListener('pagehide', function () { heard++; churn(); });
	try { document.getElementById('old').outerHTML = whole; } catch (e) { console.log('FAIL thrown ' + e); }
	check('pagehide', heard, 1);
	check('outerHTML', document.getElementById('around').innerHTML, whole);
});
</script>
HTML

# As a page runs, and with a collection at every 4096th allocation.
for mode in "VM_GC_MOVE=0" "VM_GC_MOVE=4096"; do
	log=$work/$mode.log
	env "$mode" timeout 120 "$browser" --run --settle-ms=1500 "$work/page.html" > "$log" 2>&1 || failed=1
	passes=$(grep -c '^PASS ' "$log")
	echo "$mode: $passes of 3"
	[ "$passes" -eq 3 ] || { grep -v '^PASS ' "$log" | head -n 5; failed=1; }
done

[ "$failed" -eq 0 ] || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
