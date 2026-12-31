#!/bin/sh
# Checks that setting a Text node to identical data skips layout invalidation
# while still running CharacterData replace-data notifications (Range offset
# clamping and MutationObserver characterData record with oldValue), and still
# regenerates a <style> element's sheet (clearing insertRule rules).
# Last line: browser-text-set-identical-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-set-identical-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-text-set-identical}
name=browser-text-set-identical-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>identical text set</title>
<style id="st">#target { color: rgb(1, 2, 3); }</style>
<div id="target">abc</div>
<span id="wide">abc</span>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}

window.addEventListener('load', function () {
	var target = document.getElementById('target');
	var text = target.firstChild;

	// Case 1 & 2: Range (2, 3) -> (0, 0) and MutationObserver record with oldValue='abc'.
	var range = document.createRange();
	range.setStart(text, 2);
	range.setEnd(text, 3);

	var records = [];
	var mo = new MutationObserver(function (list) {
		for (var i = 0; i < list.length; i++)
			records.push(list[i]);
	});
	mo.observe(text, { characterData: true, characterDataOldValue: true });

	text.nodeValue = 'abc';
	check('range-collapsed-to-zero',
		range.startOffset === 0 && range.endOffset === 0,
		'got (' + range.startOffset + ',' + range.endOffset + ')');

	var pending = mo.takeRecords();
	for (var i = 0; i < pending.length; i++)
		records.push(pending[i]);
	mo.disconnect();
	check('mutation-observer-record',
		records.length === 1 && records[0].type === 'characterData' && records[0].oldValue === 'abc',
		'count=' + records.length + ' oldValue=' + (records[0] ? records[0].oldValue : 'none'));

	// Case 3: <style> sheet regeneration & insertRule cleared on identical text set.
	var st = document.getElementById('st');
	var oldSheet = st.sheet;
	oldSheet.insertRule('#target { background-color: rgb(4, 5, 6); }', oldSheet.cssRules.length);
	check('style-insertRule-applied',
		getComputedStyle(target).backgroundColor === 'rgb(4, 5, 6)',
		'got ' + getComputedStyle(target).backgroundColor);

	st.firstChild.nodeValue = st.firstChild.nodeValue;
	var newSheet = st.sheet;
	check('style-sheet-regenerated',
		newSheet !== null && newSheet !== oldSheet && newSheet.cssRules.length === 1,
		'same=' + (newSheet === oldSheet) + ' rules=' + (newSheet ? newSheet.cssRules.length : -1));
	check('style-insertRule-cleared',
		getComputedStyle(target).backgroundColor === 'rgba(0, 0, 0, 0)',
		'got ' + getComputedStyle(target).backgroundColor);

	// Case 4: Layout recalc count via BROWSER_WATCH on identical vs changed text.
	// Prime layout first.
	var w0 = target.offsetWidth;
	console.log('PHASE_SAME_BEGIN ' + w0);
	for (var k = 0; k < 5; k++) {
		text.nodeValue = 'abc';
		void target.offsetWidth;
	}
	console.log('PHASE_SAME_END');

	// The width asked for is the text's own: a block's does not depend on it, and may be known without a layout.
	var wide = document.getElementById('wide');
	var before = wide.offsetWidth;
	console.log('PHASE_DIFF_BEGIN');
	wide.firstChild.nodeValue = 'abcdef';
	var w1 = wide.offsetWidth;
	console.log('PHASE_DIFF_END ' + w1);
	check('changed-text-width', w1 > before, 'got ' + w1 + ' after ' + before);

	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
});
</script>
HTML

BROWSER_WATCH=1 timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"

same_layouts=$(awk '/^PHASE_SAME_BEGIN/{flag=1;next}/^PHASE_SAME_END/{flag=0}flag && /ZBROWSER WATCH work .* kind=page/' "$work/test.out" | wc -l | tr -d ' ')
diff_layouts=$(awk '/^PHASE_DIFF_BEGIN/{flag=1;next}/^PHASE_DIFF_END/{flag=0}flag && /ZBROWSER WATCH work .* kind=page/' "$work/test.out" | wc -l | tr -d ' ')

watch_failed=0
if [ "$same_layouts" -eq 0 ]; then
	echo "PASS watch-identical-text-zero-layout (count=$same_layouts)"
else
	echo "FAIL watch-identical-text-zero-layout: expected 0, got $same_layouts"
	watch_failed=1
fi
if [ "$diff_layouts" -ge 1 ]; then
	echo "PASS watch-changed-text-recalc-layout (count=$diff_layouts)"
else
	echo "FAIL watch-changed-text-recalc-layout: expected >=1, got $diff_layouts"
	watch_failed=1
fi

if grep -q '^DONE PASS$' "$work/test.out" && [ "$watch_failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
