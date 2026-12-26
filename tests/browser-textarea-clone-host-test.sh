#!/bin/sh
# Checks that cloning a dirty <textarea> copies its raw value and dirty value
# flag with selection reset to (0, 0) across cloneNode(false), cloneNode(true),
# importNode, and ancestor cloneNode(true), and that cloning a dirty <input>
# resets selection to (0, 0) (HTML Standard sections 4.10.5 and 4.10.10).
# Last line: browser-textarea-clone-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-textarea-clone-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-textarea-clone-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-textarea-clone.XXXXXX")} || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>textarea cloneNode</title>
<body>
<div id="wrap">
	<textarea id="ta">initial</textarea>
	<textarea id="clean">clean-init</textarea>
	<input id="inp" type="text" value="orig">
</div>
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

var ta = document.getElementById('ta');
ta.value = 'edited';
ta.setSelectionRange(1, 4);

var taShallow = ta.cloneNode(false);
check('ta-shallow-value', taShallow.value === 'edited', 'got ' + JSON.stringify(taShallow.value));
check('ta-shallow-textContent', taShallow.textContent === '', 'got ' + JSON.stringify(taShallow.textContent));
check('ta-shallow-selection', taShallow.selectionStart === 0 && taShallow.selectionEnd === 0,
	'got ' + taShallow.selectionStart + ',' + taShallow.selectionEnd);

var taDeep = ta.cloneNode(true);
check('ta-deep-value', taDeep.value === 'edited', 'got ' + JSON.stringify(taDeep.value));
check('ta-deep-defaultValue', taDeep.defaultValue === 'initial', 'got ' + JSON.stringify(taDeep.defaultValue));
check('ta-deep-selection', taDeep.selectionStart === 0 && taDeep.selectionEnd === 0,
	'got ' + taDeep.selectionStart + ',' + taDeep.selectionEnd);
taDeep.textContent = 'after-text';
check('ta-deep-dirty-flag', taDeep.value === 'edited', 'got ' + JSON.stringify(taDeep.value));

// Mutating clone must not affect source and vice versa.
taDeep.value = 'clone-only';
check('ta-independent-source', ta.value === 'edited', 'got ' + JSON.stringify(ta.value));

var taImport = document.importNode(ta, true);
check('ta-import-value', taImport.value === 'edited', 'got ' + JSON.stringify(taImport.value));
check('ta-import-selection', taImport.selectionStart === 0 && taImport.selectionEnd === 0,
	'got ' + taImport.selectionStart + ',' + taImport.selectionEnd);

var otherDoc = document.implementation.createHTMLDocument('other');
var taOther = otherDoc.importNode(ta, true);
check('ta-other-doc-import', taOther.value === 'edited', 'got ' + JSON.stringify(taOther.value));

var wrapClone = document.getElementById('wrap').cloneNode(true);
var taNested = wrapClone.querySelector('#ta');
check('ta-ancestor-clone', taNested.value === 'edited', 'got ' + JSON.stringify(taNested.value));

var clean = document.getElementById('clean');
var cleanDeep = clean.cloneNode(true);
check('clean-deep-value', cleanDeep.value === 'clean-init', 'got ' + JSON.stringify(cleanDeep.value));
cleanDeep.textContent = 'clean-changed';
check('clean-deep-stays-clean', cleanDeep.value === 'clean-changed', 'got ' + JSON.stringify(cleanDeep.value));

var inp = document.getElementById('inp');
inp.value = 'edited-text';
inp.setSelectionRange(2, 5);
var inpClone = inp.cloneNode(false);
check('input-clone-value', inpClone.value === 'edited-text', 'got ' + JSON.stringify(inpClone.value));
check('input-clone-selection', inpClone.selectionStart === 0 && inpClone.selectionEnd === 0,
	'got ' + inpClone.selectionStart + ',' + inpClone.selectionEnd);
inpClone.setAttribute('value', 'attr-after');
check('input-clone-dirty-flag', inpClone.value === 'edited-text', 'got ' + JSON.stringify(inpClone.value));

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
