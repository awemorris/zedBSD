#!/bin/sh
# Checks innerText and Selection.toString() behavior for inert elements and
# closed/open details elements, including direct reads, dynamic attribute
# toggling, and prototype tamper resistance.
# Last line: browser-inner-text-inert-details-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inner-text-inert-details-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-inner-text-inert-details.XXXXXX")}
name=browser-inner-text-inert-details-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>innerText inert and details</title>
<div id="d1">A<div id="in1" inert>B</div>C</div>
<div id="d2">A<details id="det1"><summary id="sum1">S</summary><span id="sp1">B</span></details>C</div>
<div id="d3">A<details id="det2" open><summary>S</summary>B</details>C</div>
<div id="ctrl">A<span aria-hidden="true">B</span>C</div>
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
function selText(el) {
	var s = getSelection();
	s.removeAllRanges();
	s.selectAllChildren(el);
	return s.toString();
}

// 1. inert: innerText still includes inert text, Selection.toString() omits it.
check('inert-parent-innerText', d1.innerText === 'A\nB\nC', JSON.stringify(d1.innerText));
check('inert-self-innerText', in1.innerText === 'B', JSON.stringify(in1.innerText));
check('inert-selection', selText(d1) === 'A\nC', JSON.stringify(selText(d1)));
check('inert-self-selection', selText(in1) === '', JSON.stringify(selText(in1)));

// 2. closed details: only first summary is rendered; non-summary child innerText is empty.
check('details-closed-parent-innerText', d2.innerText === 'A\nS\nC', JSON.stringify(d2.innerText));
check('details-closed-self-innerText', det1.innerText === 'S', JSON.stringify(det1.innerText));
check('details-closed-summary-innerText', sum1.innerText === 'S', JSON.stringify(sum1.innerText));
check('details-closed-child-innerText', sp1.innerText === '', JSON.stringify(sp1.innerText));
check('details-closed-selection', selText(d2) === 'A\nS\nC', JSON.stringify(selText(d2)));

// 3. open details: shows summary and body.
check('details-open-innerText', d3.innerText === 'A\nS\nB\nC', JSON.stringify(d3.innerText));
check('details-open-selection', selText(d3) === 'A\nS\nB\nC', JSON.stringify(selText(d3)));

// 4. Unchanged control: aria-hidden does not hide innerText or selection.
check('aria-hidden-control', ctrl.innerText === 'ABC' && selText(ctrl) === 'ABC', JSON.stringify(ctrl.innerText));

// 5. Dynamic JS mutations: toggling open on details and inert on div updates rendered text.
det1.setAttribute('open', '');
var openedText = d2.innerText;
det1.removeAttribute('open');
var reclosedText = d2.innerText;
in1.removeAttribute('inert');
var uninertSel = selText(d1);
in1.setAttribute('inert', '');
check('dynamic-toggle', openedText === 'A\nS\nB\nC' && reclosedText === 'A\nS\nC' && uninertSel === 'A\nB\nC',
	[openedText, reclosedText, uninertSel].map(JSON.stringify).join('|'));

// 6. Tampered Element.prototype.hasAttribute does not break inert/details checks.
var origHasAttr = Element.prototype.hasAttribute;
Element.prototype.hasAttribute = function () { throw new Error('tampered hasAttribute'); };
var tDet = d2.innerText;
var tInert = selText(d1);
Element.prototype.hasAttribute = origHasAttr;
check('tamper-safe', tDet === 'A\nS\nC' && tInert === 'A\nC', JSON.stringify(tDet) + '|' + JSON.stringify(tInert));

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
