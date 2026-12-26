#!/bin/sh
# Checks innerText and Selection.toString() for open and closed shadow DOM
# hosts with and without slots, preserving textContent, hiding shadow-tree
# text, handling dynamic slot insertion, and resisting prototype tampering.
# Last line: browser-inner-text-shadow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inner-text-shadow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-inner-text-shadow.XXXXXX")}
name=browser-inner-text-shadow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>innerText shadow host</title>
<div id="root"></div>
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
function runCase(mode, hasSlot) {
	root.innerHTML = '<p>before</p><div id="ho">light</div><p>after</p>';
	var ho = root.querySelector('#ho');
	var sr = ho.attachShadow({ mode: mode });
	sr.innerHTML = hasSlot ? '<b>S</b><slot></slot>' : '<b>S</b>';
	var s = getSelection();
	s.removeAllRanges();
	s.selectAllChildren(root);
	return { sel: s.toString(), it: root.innerText, hostIt: ho.innerText, tc: ho.textContent, sr: sr };
}

var r1 = runCase('open', true);
check('open-slot', r1.sel === 'before\n\nlight\nafter' && r1.it === 'before\n\nlight\n\nafter' && r1.hostIt === 'light' && r1.tc === 'light',
	JSON.stringify([r1.sel, r1.it, r1.hostIt, r1.tc]));

var r2 = runCase('closed', true);
check('closed-slot', r2.sel === 'before\n\nlight\nafter' && r2.it === 'before\n\nlight\n\nafter' && r2.hostIt === 'light' && r2.tc === 'light',
	JSON.stringify([r2.sel, r2.it, r2.hostIt, r2.tc]));

var r3 = runCase('open', false);
check('open-noslot', r3.sel === 'before\n\nafter' && r3.it === 'before\n\nafter' && r3.hostIt === '' && r3.tc === 'light',
	JSON.stringify([r3.sel, r3.it, r3.hostIt, r3.tc]));

var r4 = runCase('closed', false);
check('closed-noslot', r4.sel === 'before\n\nafter' && r4.it === 'before\n\nafter' && r4.hostIt === '' && r4.tc === 'light',
	JSON.stringify([r4.sel, r4.it, r4.hostIt, r4.tc]));

// Dynamic JS change: adding a <slot> to a closed shadow root makes light content appear.
r4.sr.appendChild(document.createElement('slot'));
var sDyn = getSelection();
sDyn.removeAllRanges();
sDyn.selectAllChildren(root);
check('dynamic-add-slot', sDyn.toString() === 'before\n\nlight\nafter' && root.querySelector('#ho').innerText === 'light',
	JSON.stringify([sDyn.toString(), root.querySelector('#ho').innerText]));

// Unchanged control: plain div without shadow root.
root.innerHTML = '<p>before</p><div id="ho">light</div><p>after</p>';
var sCtrl = getSelection();
sCtrl.removeAllRanges();
sCtrl.selectAllChildren(root);
check('plain-control', sCtrl.toString() === 'before\n\nlight\nafter' && root.innerText === 'before\n\nlight\n\nafter',
	JSON.stringify([sCtrl.toString(), root.innerText]));

// Tampered HTMLSlotElement.prototype.assignedNodes does not break innerText/selection.
var origAssigned = HTMLSlotElement.prototype.assignedNodes;
HTMLSlotElement.prototype.assignedNodes = function () { throw new Error('tampered assignedNodes'); };
var rTamper = runCase('open', true);
HTMLSlotElement.prototype.assignedNodes = origAssigned;
check('tamper-safe', rTamper.sel === 'before\n\nlight\nafter' && rTamper.hostIt === 'light',
	JSON.stringify([rTamper.sel, rTamper.hostIt]));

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
