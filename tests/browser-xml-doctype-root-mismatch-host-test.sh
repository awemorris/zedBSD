#!/bin/sh
# Checks that XML parsing allows DOCTYPE name differing from the root element
# name (non-validating XML 1.0 parser), with or without SYSTEM/PUBLIC ids,
# while still rejecting genuinely malformed XML (duplicate DOCTYPE, mismatched
# end tags, multiple root elements).
# Last line: browser-xml-doctype-root-mismatch-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-xml-doctype-root-mismatch-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-xml-doctype-root-mismatch-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-xml-doctype-root-mismatch.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>XML DOCTYPE root mismatch</title>
<body>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}
function parse(s) {
	var d = new DOMParser().parseFromString(s, 'text/xml');
	return d.documentElement.nodeName + ' ' + (d.doctype ? d.doctype.name : '-') + ' ' + d.getElementsByTagName('parsererror').length;
}

check('mismatch-simple', parse('<!DOCTYPE q><r/>'), 'r q 0');
check('same-name', parse('<!DOCTYPE r><r/>'), 'r r 0');
check('mismatch-system', parse('<!DOCTYPE q SYSTEM "x"><r/>'), 'r q 0');
check('mismatch-public', parse('<!DOCTYPE q PUBLIC "-//W3C//DTD X//EN" "x"><r><c/></r>'), 'r q 0');

/* Negative guard 1: duplicate DOCTYPE is a well-formedness error. */
var d1 = new DOMParser().parseFromString('<!DOCTYPE q><!DOCTYPE q><r/>', 'text/xml');
check('neg1-dup-doctype-error', String(d1.getElementsByTagName('parsererror').length > 0), 'true');

/* Negative guard 2: mismatched end tag is a well-formedness error. */
var d2 = new DOMParser().parseFromString('<!DOCTYPE q><r></a>', 'text/xml');
check('neg2-mismatched-endtag-error', String(d2.getElementsByTagName('parsererror').length > 0), 'true');

/* Negative guard 3: multiple root elements is a well-formedness error. */
var d3 = new DOMParser().parseFromString('<!DOCTYPE q><r/><s/>', 'text/xml');
check('neg3-two-roots-error', String(d3.getElementsByTagName('parsererror').length > 0), 'true');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
